// The save folder with the console's promise: what the game wrote counts from its commit on, all of it or nothing.
//
// The game works on a copy, SAVE.work. A commit copies the changed files into SAVE.new, writes a journal that lists
// them, and then moves them into the save folder. A crash before the journal is complete leaves the last commit's
// save; after it, the next start finishes the moves. The working copy is made anew at every start, so changes that
// were never committed are gone, as on the console.
#include <stdlib.h>
#include <string.h>

#include "services32.h"

#define MAX_CHANGED 1024
static char save_dir[PLAT_PATH_MAX - 64], work_dir[PLAT_PATH_MAX - 56], new_dir[PLAT_PATH_MAX - 56], journal[PLAT_PATH_MAX - 48];
static char changed[MAX_CHANGED][128];
static int nchanged;
static PlatMutex L = PLAT_MUTEX_INIT;              // the list of changes
static PlatMutex commit_lock = PLAT_MUTEX_INIT;

static int join(char *out, const char *dir, const char *name) {
    return snprintf(out, PLAT_PATH_MAX, "%s/%s", dir, name) < PLAT_PATH_MAX;
}

static int copy_file(const char *from, const char *to) {
    if (plat_file_size(from) == 0) return plat_file_write_atomic(to, "", 0);
    uint64_t size;
    uint8_t *data = plat_file_read(from, &size);
    int ok = data && plat_file_write_atomic(to, data, size);
    free(data);
    return ok;
}

// ---- the journal: a line "write N NAME" or "delete N NAME" for each change; file N of SAVE.new is the content
static int apply_journal(void) {
    uint64_t size;
    char *text = (char *)plat_file_read(journal, &size);
    if (!text) return 0;
    int ok = 1, n;
    char verb[8], name[128], from[PLAT_PATH_MAX], to[PLAT_PATH_MAX], number[16];
    for (char *line = text; ok && *line; line += strcspn(line, "\n"), line += *line == '\n') {
        if (sscanf(line, "%7s %d %127[^\n]", verb, &n, name) != 3) { ok = 0; break; }
        snprintf(number, sizeof number, "%d", n);
        if (!join(from, new_dir, number) || !join(to, save_dir, name)) { ok = 0; break; }
        if (!strcmp(verb, "delete")) {
            int e = plat_fs_unlink(to);
            ok = e == PLAT_FS_OK || e == PLAT_FS_NOT_FOUND;
        } else if (plat_file_exists(from)) {               // else an earlier attempt has moved it
            ok = plat_file_replace(from, to);
            // A virus scanner or a backup program may hold the file for a moment.
            for (int i = 0; !ok && i < 20; i++) { plat_sleep_ns(50000000); ok = plat_file_replace(from, to); }
        }
        if (!ok) rt32_log("save: cannot %s %s", verb, to);
    }
    free(text);
    if (!ok) return 0;
    plat_fs_sync_dir(save_dir);
    return plat_fs_unlink(journal) == PLAT_FS_OK;
}

static int remove_entry(const char *name, int kind, uint64_t size, void *dir) {
    char path[PLAT_PATH_MAX];
    (void)size;
    if (kind == PLAT_FS_FILE && join(path, dir, name)) plat_fs_unlink(path);
    return 1;
}

static int copy_entry(const char *name, int kind, uint64_t size, void *ctx) {
    char from[PLAT_PATH_MAX], to[PLAT_PATH_MAX];
    (void)size;
    if (kind != PLAT_FS_FILE) return 1;
    if (!join(from, save_dir, name) || !join(to, work_dir, name)) rt32_fatal("save: the path of %s is too long", name);
    uint64_t n = 0;
    uint8_t *data = plat_file_read(from, &n);
    if ((!data && plat_file_size(from) != 0) || !plat_file_write(to, data ? data : (const uint8_t *)"", n))
        rt32_fatal("save: cannot copy %s to %s", from, to);
    free(data);
    ++*(int *)ctx;
    return 1;
}

const char *save32_open(const char *dir) {
    if (strlen(dir) >= sizeof save_dir) rt32_fatal("the path of the save folder is too long");
    snprintf(save_dir, sizeof save_dir, "%s", dir);
    snprintf(work_dir, sizeof work_dir, "%s.work", dir);
    snprintf(new_dir, sizeof new_dir, "%s.new", dir);
    snprintf(journal, sizeof journal, "%s/journal", new_dir);
    plat_file_mkdir_p(save_dir);
    plat_file_mkdir_p(work_dir);
    plat_file_mkdir_p(new_dir);
    if (plat_file_exists(journal)) {
        if (!apply_journal()) rt32_fatal("save: cannot finish the last save, described in %s", journal);
        rt32_log("save: finished a save that was cut short");
    }
    plat_fs_list(new_dir, remove_entry, new_dir);
    plat_fs_list(work_dir, remove_entry, work_dir);
    int files = 0;
    plat_fs_list(save_dir, copy_entry, &files);
    rt32_log("save: %d files in %s", files, save_dir);
    return work_dir;
}

void save32_changed(const char *path) {                    // a host path in the working copy
    size_t n = strlen(work_dir);
    if (strncmp(path, work_dir, n) || path[n] != '/') return;
    const char *name = path + n + 1;
    if (strchr(name, '/') || strlen(name) >= sizeof changed[0]) rt32_fatal("save: %s is not a file of the save folder", name);
    plat_mutex_lock(&L);
    int i = 0;
    while (i < nchanged && strcmp(changed[i], name)) i++;
    if (i == nchanged) {
        if (nchanged == MAX_CHANGED) rt32_fatal("save: more than %d changed files", MAX_CHANGED);
        strcpy(changed[nchanged++], name);
    }
    plat_mutex_unlock(&L);
}

static int commit(void) {
    static char list[MAX_CHANGED][128];                    // what this commit takes; commit_lock guards it
    static char text[MAX_CHANGED * 160];
    if (plat_file_exists(journal) && !apply_journal()) return 0;
    plat_mutex_lock(&L);
    int n = nchanged, ok = 1;
    memcpy(list, changed, sizeof list[0] * (size_t)n);
    nchanged = 0;
    plat_mutex_unlock(&L);
    if (!n) return 1;
    size_t at = 0;
    for (int i = 0; ok && i < n; i++) {
        char from[PLAT_PATH_MAX], to[PLAT_PATH_MAX], number[16];
        snprintf(number, sizeof number, "%d", i);
        ok = join(from, work_dir, list[i]) && join(to, new_dir, number);
        int there = ok && plat_file_exists(from);
        if (there) ok = copy_file(from, to);
        at += (size_t)snprintf(text + at, sizeof text - at, "%s %d %s\n", there ? "write" : "delete", i, list[i]);
    }
    const char *stop = getenv("ALPH_SAVE_CRASH");          // for tests: end the process before or after the journal
    if (stop && *stop == 'b') rt32_fatal("save: stopped before the journal");
    ok = ok && plat_file_write_atomic(journal, text, at);
    if (stop && *stop == 'a') rt32_fatal("save: stopped after the journal");
    if (ok) ok = apply_journal();
    else
        for (int i = 0; i < n; i++) {                      // still to be saved by the next commit
            char path[PLAT_PATH_MAX];
            if (join(path, work_dir, list[i])) save32_changed(path);
        }
    rt32_log("save: commit of %d files: %s", n, ok ? "done" : "failed");
    return ok;
}

int save32_commit(void) {
    plat_mutex_lock(&commit_lock);
    int ok = commit();
    plat_mutex_unlock(&commit_lock);
    return ok;
}

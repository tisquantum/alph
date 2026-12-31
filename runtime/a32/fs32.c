// nn::fs on the host: the game's extracted romfs folder, read-only, and the save folder (save32.c).
//
// A guest path is "mount:/path". Handles are small numbers from a table; the SDK passes FileHandle and DirectoryHandle
// by value in one register. Names are looked up through the OS, so on Windows they ignore case, unlike the console.
#include <stdlib.h>
#include <string.h>

#include "services32.h"
#include "undo32.h"

enum { E_NOT_FOUND = RESULT(2, 1), E_EXISTS = RESULT(2, 2), E_BUSY = RESULT(2, 7), E_NOT_EMPTY = RESULT(2, 8),
       E_NO_TARGET = RESULT(2, 1002), E_IO = RESULT(2, 4000), E_BAD_PATH = RESULT(2, 6060), E_READ_ONLY = RESULT(2, 6203) };
enum { MODE_READ = 1, MODE_WRITE = 2, MODE_APPEND = 4 };
#define ENTRY_SIZE 0x310u             // DirectoryEntry: name[0x301], int8 type at 0x304, int64 size at 0x308
#define MAX_MOUNT 16
#define MAX_FILE 512

typedef struct { char name[17]; char root[PLAT_PATH_MAX]; int writable; } Mount;
typedef struct { char name[0x301]; int is_file; uint64_t size; } Entry;
typedef struct { int kind, mode; PlatFile *file; char path[PLAT_PATH_MAX]; Entry *entry; int count, at, fleeting, was_at; } Open;
// In a frame that is undone (undo32.c) files are only read: a change is not made and reported as done. What such a frame
// opens is `fleeting` and closed at its end, and what was open before stays so.
enum { K_FREE, K_FILE, K_DIR };

static PlatMutex L = PLAT_MUTEX_INIT;
static Mount mounts[MAX_MOUNT];
static Open opened[MAX_FILE];
static const char *rom_dir, *save_dir;
static int trace;

// ---- mounts and paths
static uint32_t mount(const char *name, const char *root, int writable) {
    uint32_t result = E_EXISTS;
    plat_mutex_lock(&L);
    Mount *free_one = NULL;
    for (int i = 0; i < MAX_MOUNT; i++) {
        if (!mounts[i].name[0]) { if (!free_one) free_one = &mounts[i]; }
        else if (!strcmp(mounts[i].name, name)) goto out;
    }
    if (!free_one) rt32_fatal("more than %d mounts", MAX_MOUNT);
    snprintf(free_one->name, sizeof free_one->name, "%s", name);
    snprintf(free_one->root, sizeof free_one->root, "%s", root);
    free_one->writable = writable;
    result = 0;
out:
    plat_mutex_unlock(&L);
    rt32_log("fs: mount \"%s\" on %s: %#x", name, root, result);
    return result;
}

// The host path of a guest path. ".." is refused, so nothing outside the mount's folder is reached.
static uint32_t resolve(const char *guest, char *out, int *writable) {
    const char *colon = strchr(guest, ':');
    if (!colon) return E_BAD_PATH;
    for (const char *p = colon + 1; *p; p++) {
        if (*p == '\\' || *p == ':') return E_BAD_PATH;
        if (p[0] == '.' && p[1] == '.' && (p[-1] == '/' || p[-1] == ':') && (!p[2] || p[2] == '/')) return E_BAD_PATH;
    }
    uint32_t result = E_NOT_FOUND;
    plat_mutex_lock(&L);
    for (int i = 0; i < MAX_MOUNT; i++)
        if (strlen(mounts[i].name) == (size_t)(colon - guest) && !memcmp(mounts[i].name, guest, (size_t)(colon - guest))
            && mounts[i].name[0]) {
            const char *rest = colon + 1;
            while (*rest == '/') rest++;
            int n = snprintf(out, PLAT_PATH_MAX, "%s/%s", mounts[i].root, rest);
            while (n > 1 && n < PLAT_PATH_MAX && out[n - 1] == '/') out[--n] = 0;
            result = n < PLAT_PATH_MAX ? 0 : E_BAD_PATH;
            if (writable) *writable = mounts[i].writable;
            break;
        }
    plat_mutex_unlock(&L);
    return result;
}

static uint32_t resolve_write(const char *guest, char *out) {
    int writable = 0;
    uint32_t e = resolve(guest, out, &writable);
    return e ? e : writable ? 0 : E_READ_ONLY;
}

static uint32_t result_of(int plat) {
    switch (plat) {
    case PLAT_FS_OK: return 0;
    case PLAT_FS_NOT_FOUND: return E_NOT_FOUND;
    case PLAT_FS_EXISTS: return E_EXISTS;
    case PLAT_FS_NOT_EMPTY: return E_NOT_EMPTY;
    case PLAT_FS_BUSY: return E_BUSY;
    default: return E_IO;
    }
}

// ---- handles
static uint32_t open_new(int kind, Open **out) {
    plat_mutex_lock(&L);
    int i = 0;
    while (i < MAX_FILE && opened[i].kind) i++;
    if (i == MAX_FILE) rt32_fatal("more than %d open files", MAX_FILE);
    memset(&opened[i], 0, sizeof opened[i]);
    opened[i].kind = kind;
    opened[i].fleeting = undo32_now();
    plat_mutex_unlock(&L);
    *out = &opened[i];
    return (uint32_t)i + 1;
}

static Open *open_get(uint32_t h, int kind) {
    if (h - 1 >= MAX_FILE || opened[h - 1].kind != kind) rt32_fatal("nn::fs: bad handle %#x", h);
    return &opened[h - 1];
}

// ---- files
static void open_file(Cpu32 *c) {                          // (FileHandle *out, const char *path, int mode)
    char path[PLAT_PATH_MAX];
    int mode = (int)c->r[2], err = 0;
    uint32_t out = c->r[0];
    const char *guest = guest_str(c->r[1]);
    uint32_t e = mode & (MODE_WRITE | MODE_APPEND) ? resolve_write(guest, path) : resolve(guest, path, NULL);
    PlatFile *f = NULL;
    if (!e) {
        kern32_away();
        f = plat_file_exists(path) ? plat_fs_open(path, (mode & (MODE_WRITE | MODE_APPEND)) != 0, &err) : NULL;
        kern32_back();
        if (!f) e = err ? result_of(err) : E_NOT_FOUND;
        if (!f && undo32_now() && mode & (MODE_WRITE | MODE_APPEND)) e = 0;   // one that would have been created: no file
    }
    if (trace || e) rt32_log("fs: open %s (mode %d): %#x", guest, mode, e);
    if (!e) {
        Open *o;
        uint32_t h = open_new(K_FILE, &o);
        o->file = f;
        o->mode = mode;
        snprintf(o->path, sizeof o->path, "%s", path);
        st_u32(out, h);
    }
    c->r[0] = e;
}

static void shut(Open *o) {
    if (o->file) plat_file_close(o->file);
    free(o->entry);
    o->file = NULL, o->entry = NULL;
    __atomic_store_n(&o->kind, K_FREE, __ATOMIC_RELEASE);
}
static void close_file(Cpu32 *c) {
    Open *o = open_get(c->r[0], K_FILE);
    if (!undo32_now() || o->fleeting) shut(o);
}
void fs32_undo(int end) {                                  // at the start and the end of a frame that is undone
    for (Open *o = opened; o < opened + MAX_FILE; o++)
        if (!end) o->was_at = o->at;
        else if (o->kind && o->fleeting) shut(o);
        else o->at = o->was_at;
}

static int64_t read_at(uint32_t handle, int64_t off, uint32_t buf, uint32_t size) {
    Open *o = open_get(handle, K_FILE);
    if (off < 0) return -1;
    if (!o->file) return 0;
    kern32_away();
    uint32_t done = 0;
    int64_t n = 0;
    while (done < size && (n = plat_file_pread(o->file, undo32_at((uint32_t)(buf + done), (uint32_t)(size - done)), size - done, (uint64_t)off + done)) > 0)
        done += (uint32_t)n;
    kern32_back();
    if (trace) rt32_log("fs: read %s at %#llx: %#x of %#x", o->path, (long long)off, done, size);
    return n < 0 ? -1 : done;
}

static void read_file_n(Cpu32 *c) {                        // (size_t *read, FileHandle, int64 offset, void *buf, size_t)
    int64_t n = read_at(c->r[1], (int64_t)arg_pair(c, 2), arg_stack(c, 0), arg_stack(c, 1));
    if (n >= 0) st_u32(c->r[0], (uint32_t)n);
    c->r[0] = n < 0 ? E_IO : 0;
}

static void read_file(Cpu32 *c) {                          // (FileHandle, int64 offset, void *buf, size_t): all or an error
    uint32_t size = arg_stack(c, 1);
    c->r[0] = read_at(c->r[0], (int64_t)arg_pair(c, 2), arg_stack(c, 0), size) == size ? 0 : RESULT(2, 3005);
}

static void write_file(Cpu32 *c) {                         // (FileHandle, int64 offset, const void *, size_t, option &)
    Open *o = open_get(c->r[0], K_FILE);
    uint64_t off = arg_pair(c, 2);
    uint32_t buf = arg_stack(c, 0), size = arg_stack(c, 1), option = arg_stack(c, 2);
    if (!(o->mode & MODE_WRITE)) { c->r[0] = E_READ_ONLY; return; }
    if (undo32_now()) { c->r[0] = 0; return; }
    kern32_away();
    save32_changed(o->path);
    int ok = !size || plat_file_pwrite(o->file, (const void *)(uintptr_t)buf, size, off) == size;
    if (ok && option && ld_u32(option) & 1) ok = plat_file_fsync(o->file);
    kern32_back();
    c->r[0] = ok ? 0 : E_IO;
}

static void flush_file(Cpu32 *c) { c->r[0] = undo32_now() ? 0 : plat_file_fsync(open_get(c->r[0], K_FILE)->file) ? 0 : E_IO; }

static void set_file_size(Cpu32 *c) {
    Open *o = open_get(c->r[0], K_FILE);
    if (undo32_now()) { c->r[0] = 0; return; }
    save32_changed(o->path);
    c->r[0] = result_of(plat_file_set_size(o->file, arg_pair(c, 2)));
}

static void get_file_size(Cpu32 *c) {                      // (int64 *out, FileHandle)
    PlatFileId id = {0};
    PlatFile *f = open_get(c->r[1], K_FILE)->file;
    int ok = !f || plat_file_id(f, &id);
    if (ok) st_u64(c->r[0], id.size);
    c->r[0] = ok ? 0 : E_IO;
}

static void create_file(Cpu32 *c) {                        // (path, int64 size)
    char path[PLAT_PATH_MAX];
    uint64_t size = arg_pair(c, 2);
    uint32_t e = resolve_write(guest_str(c->r[0]), path);
    if (undo32_now()) { c->r[0] = e; return; }
    if (!e) {
        int err = 0;
        PlatFile *f = plat_fs_create(path, &err);
        e = f ? result_of(plat_file_set_size(f, size)) : result_of(err);
        if (f) plat_file_close(f);
        if (!e) save32_changed(path);
    }
    rt32_log("fs: create %s, %llu bytes: %#x", guest_str(c->r[0]), (unsigned long long)size, e);
    c->r[0] = e;
}

static void on_path(Cpu32 *c, int (*fn)(const char *path)) {
    char path[PLAT_PATH_MAX];
    uint32_t e = resolve_write(guest_str(c->r[0]), path);
    c->r[0] = e || undo32_now() ? e : result_of(fn(path));
}
static int delete_changed(const char *path) {
    int e = plat_fs_unlink(path);
    if (e == PLAT_FS_OK) save32_changed(path);
    return e;
}
static void delete_file(Cpu32 *c) { on_path(c, delete_changed); }
static void create_directory(Cpu32 *c) { on_path(c, plat_fs_mkdir); }
static void delete_directory(Cpu32 *c) { on_path(c, plat_fs_rmdir); }

static void rename_entry(Cpu32 *c) {
    char from[PLAT_PATH_MAX], to[PLAT_PATH_MAX];
    uint32_t e = resolve_write(guest_str(c->r[0]), from);
    if (!e) e = resolve_write(guest_str(c->r[1]), to);
    if (undo32_now()) { c->r[0] = e; return; }
    if (!e) e = result_of(plat_fs_rename(from, to, 1));
    if (!e) { save32_changed(from); save32_changed(to); }
    c->r[0] = e;
}

static void get_entry_type(Cpu32 *c) {                     // (DirectoryEntryType *out, path): 0 directory, 1 file
    char path[PLAT_PATH_MAX];
    uint32_t e = resolve(guest_str(c->r[1]), path, NULL);
    if (!e) {
        int kind = plat_fs_kind(path);
        if (kind == PLAT_FS_MISSING) e = E_NOT_FOUND;
        else st_u32(c->r[0], kind == PLAT_FS_FILE);
    }
    if (trace) rt32_log("fs: type of %s: %#x", guest_str(c->r[1]), e);
    c->r[0] = e;
}

// ---- directories: listed when opened
typedef struct { Open *o; int mode, cap; } Listing;

static int add_entry(const char *name, int kind, uint64_t size, void *ctx) {
    Listing *l = ctx;
    int is_file = kind == PLAT_FS_FILE;
    if (!(l->mode & (is_file ? 2 : 1)) || strlen(name) > 0x300) return 1;
    if (l->o->count == l->cap) {
        l->cap = l->cap ? 2 * l->cap : 64;
        l->o->entry = realloc(l->o->entry, (size_t)l->cap * sizeof(Entry));
        if (!l->o->entry) rt32_fatal("out of memory listing a folder");
    }
    Entry *e = &l->o->entry[l->o->count++];
    snprintf(e->name, sizeof e->name, "%s", name);
    e->is_file = is_file;
    e->size = is_file ? size : 0;
    return 1;
}

static int by_name(const void *a, const void *b) { return strcmp(((const Entry *)a)->name, ((const Entry *)b)->name); }

static void open_directory(Cpu32 *c) {                     // (DirectoryHandle *out, path, mode: 1 directories, 2 files)
    char path[PLAT_PATH_MAX];
    uint32_t e = resolve(guest_str(c->r[1]), path, NULL);
    if (!e && !plat_dir_exists(path)) e = E_NOT_FOUND;
    if (!e) {
        Open *o;
        uint32_t h = open_new(K_DIR, &o);
        Listing l = {o, (int)c->r[2], 0};
        kern32_away();
        e = result_of(plat_fs_list(path, add_entry, &l));
        kern32_back();
        if (o->count) qsort(o->entry, (size_t)o->count, sizeof(Entry), by_name);   // the same order on every machine
        st_u32(c->r[0], h);
    }
    if (trace || e) rt32_log("fs: open folder %s: %#x", guest_str(c->r[1]), e);
    c->r[0] = e;
}

static void read_directory(Cpu32 *c) {                     // (int64 *read, DirectoryEntry *, DirectoryHandle, int64 max)
    Open *o = open_get(c->r[2], K_DIR);
    uint32_t out = c->r[1];
    int64_t max = (int64_t)((uint64_t)arg_stack(c, 1) << 32 | arg_stack(c, 0)), n = 0;
    for (; n < max && o->at < o->count; n++, o->at++, out += ENTRY_SIZE) {
        memset(undo32_at(out, ENTRY_SIZE), 0, ENTRY_SIZE);
        strcpy((char *)(uintptr_t)out, o->entry[o->at].name);
        st_u8(out + 0x304, (uint8_t)o->entry[o->at].is_file);
        st_u64(out + 0x308, o->entry[o->at].size);
    }
    st_u64(c->r[0], (uint64_t)n);
    c->r[0] = 0;
}

static void entry_count(Cpu32 *c) {                        // (int64 *out, DirectoryHandle)
    st_u64(c->r[0], (uint64_t)open_get(c->r[1], K_DIR)->count);
    c->r[0] = 0;
}

static void close_directory(Cpu32 *c) {
    Open *o = open_get(c->r[0], K_DIR);
    if (!undo32_now() || o->fleeting) shut(o);
}

// ---- mounting
static void rom_cache_size(Cpu32 *c) { st_u32(c->r[0], 0x1000); c->r[0] = 0; }   // the host keeps the file table
static void mount_rom(Cpu32 *c) { c->r[0] = mount(guest_str(c->r[0]), rom_dir, 0); }
static void mount_save(Cpu32 *c) { c->r[0] = mount(guest_str(c->r[0]), save_dir, 1); }
// Another title's save: the game looks for the demo's, to carry its progress over. There is none.
static void mount_other_save(Cpu32 *c) { c->r[0] = E_NO_TARGET; }

static void commit(Cpu32 *c) {
    if (undo32_now()) { c->r[0] = 0; return; }
    kern32_away();
    int ok = save32_commit();
    kern32_back();
    c->r[0] = ok ? 0 : E_IO;
}

static void unmount(Cpu32 *c) {
    plat_mutex_lock(&L);
    for (int i = 0; i < MAX_MOUNT; i++)
        if (mounts[i].name[0] && !strcmp(mounts[i].name, guest_str(c->r[0]))) mounts[i].name[0] = 0;
    plat_mutex_unlock(&L);
}

void fs32_bind(const char *romfs, const char *save) {
    rom_dir = romfs;
    save_dir = save32_open(save);
    trace = getenv("ALPH_TRACE_FS") != NULL;
    if (!plat_dir_exists(romfs)) rt32_fatal("no romfs folder at %s", romfs);
    static const struct { const char *symbol; Fn32 fn; } table[] = {
        {"_ZN2nn2fs24InitializeForApplicationEv", host32_return_0},
        {"_ZN2nn2fs28SetLocalApplicationAccessLogEb", host32_return_0},
        {"_ZN2nn2fs29SetResultHandledByApplicationEb", host32_return_0},
        {"_ZN2nn2fs26SetPriorityOnCurrentThreadENS0_8PriorityE", host32_return_0},
        {"_ZN2nn2fs22QueryMountRomCacheSizeEPj", rom_cache_size},
        {"_ZN2nn2fs8MountRomEPKcPvj", mount_rom},
        {"_ZN2nn2fs7UnmountEPKc", unmount},
        {"_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE", mount_save},
        {"_ZN2nn2fs21MountSaveDataReadOnlyEPKcNS_13ApplicationIdERKNS_7account3UidE", mount_other_save},
        {"_ZN2nn2fs18IsSaveDataExistingENS_13ApplicationIdERKNS_7account3UidE", host32_return_0},
        {"_ZN2nn2fs14EnsureSaveDataERKNS_7account3UidE", host32_return_0},
        {"_ZN2nn2fs6CommitEPKc", commit},
        {"_ZN2nn2fs14CommitSaveDataEPKc", commit},
        {"_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", open_file},
        {"_ZN2nn2fs9CloseFileENS0_10FileHandleE", close_file},
        {"_ZN2nn2fs8ReadFileEPjNS0_10FileHandleExPvj", read_file_n},
        {"_ZN2nn2fs8ReadFileEPjNS0_10FileHandleExPvjRKNS0_10ReadOptionE", read_file_n},
        {"_ZN2nn2fs8ReadFileENS0_10FileHandleExPvj", read_file},
        {"_ZN2nn2fs8ReadFileENS0_10FileHandleExPvjRKNS0_10ReadOptionE", read_file},
        {"_ZN2nn2fs9WriteFileENS0_10FileHandleExPKvjRKNS0_11WriteOptionE", write_file},
        {"_ZN2nn2fs9FlushFileENS0_10FileHandleE", flush_file},
        {"_ZN2nn2fs11SetFileSizeENS0_10FileHandleEx", set_file_size},
        {"_ZN2nn2fs11GetFileSizeEPxNS0_10FileHandleE", get_file_size},
        {"_ZN2nn2fs10CreateFileEPKcx", create_file},
        {"_ZN2nn2fs10DeleteFileEPKc", delete_file},
        {"_ZN2nn2fs15CreateDirectoryEPKc", create_directory},
        {"_ZN2nn2fs15DeleteDirectoryEPKc", delete_directory},
        {"_ZN2nn2fs10RenameFileEPKcS2_", rename_entry},
        {"_ZN2nn2fs15RenameDirectoryEPKcS2_", rename_entry},
        {"_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", get_entry_type},
        {"_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci", open_directory},
        {"_ZN2nn2fs13ReadDirectoryEPxPNS0_14DirectoryEntryENS0_15DirectoryHandleEx", read_directory},
        {"_ZN2nn2fs22GetDirectoryEntryCountEPxNS0_15DirectoryHandleE", entry_count},
        {"_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE", close_directory},
    };
    for (size_t i = 0; i < sizeof table / sizeof *table; i++) rt32_override(table[i].symbol, table[i].fn);
}

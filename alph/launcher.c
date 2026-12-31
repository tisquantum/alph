// Alph.exe, the program of a release: sets the game up from the player's copy when that is needed, and starts it.
//
//   Alph.exe [options of the game]     the first time a window to choose the copy and watch the build; then the game
//   Alph.exe --prepare --game=FILE     the build alone, without a window, for RecompLauncher (alph/prepare.py)
//   Alph.exe --play [options]          the start alone (alph/play.py)
//
// Before the first of these it asks for a newer release (alph/update.py) and offers it, and puts it in place.
//
// The work is done by `python -m alph` with the Python in app\python. Its processes are in a job, so ending this program,
// or Cancel, ends them too. tools/release_alph.py compiles it. Its window looks as the game's start
// screen does (runtime/a32/draw32.c); files are chosen in Explorer's own dialogs, or dropped on it.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "draw32.h"

enum { LONG_PATH = 32768, TAIL = 6, LINE = 1024 };
#define TITLE L"Alph"

static wchar_t root[LONG_PATH], python[LONG_PATH];
static HANDLE job;

static const wchar_t *after_name(const wchar_t *s) {       // the command line without the program, as it was typed
    if (*s == '"') {
        for (s++; *s && *s != '"'; s++) {}
        if (*s) s++;
    } else {
        while (*s && *s != ' ' && *s != '\t') s++;
    }
    while (*s == ' ' || *s == '\t') s++;
    return s;
}
static const wchar_t *flag(const wchar_t *args, const wchar_t *name) {   // what follows a first argument `name`, or NULL
    size_t n = wcslen(name);
    if (wcsncmp(args, name, n) || (args[n] && args[n] != ' ' && args[n] != '\t')) return NULL;
    for (args += n; *args == ' ' || *args == '\t'; args++) {}
    return args;
}

static HANDLE start(const wchar_t *mode, const wchar_t *args, HANDLE output) {
    size_t n = wcslen(python) + wcslen(args) + 64;
    wchar_t *line = malloc(n * sizeof *line);
    if (!line) return NULL;
    swprintf(line, n, L"\"%ls\" -m alph %ls %ls", python, mode, args);
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = GetStdHandle(STD_INPUT_HANDLE),
                       .hStdOutput = output ? output : GetStdHandle(STD_OUTPUT_HANDLE),
                       .hStdError = output ? output : GetStdHandle(STD_ERROR_HANDLE)};
    PROCESS_INFORMATION pi;
    BOOL ok = CreateProcessW(python, line, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, root, &si, &pi);
    free(line);
    if (!ok) return NULL;
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    return pi.hProcess;
}
static int finish(HANDLE process) {
    DWORD code = 1;
    if (!process) return 1;
    WaitForSingleObject(process, INFINITE);
    GetExitCodeProcess(process, &code);
    CloseHandle(process);
    return (int)code;
}

// ---- the build: alph/prepare.py, whose lines a thread reads
static struct {
    HANDLE process, pipe, reader;
    CRITICAL_SECTION lock;
    double share;
    char text[LINE], tail[TAIL][LINE], wrong[LINE], which[16];   // what runs, the last other lines, and a wrong-input's reason and file
    char own[24], newer[24];                               // versions, once there is a newer one
    int lines, cancelled;
    ULONGLONG began;
} work;

static void take(char *s) {
    EnterCriticalSection(&work.lock);
    if (!strncmp(s, "progress ", 9)) {
        char *end;
        work.share = strtod(s + 9, &end);
        strcpy(work.text, *end == ' ' ? end + 1 : end);
    } else if (!strncmp(s, "wrong-input ", 12)) {
        char *end = strchr(s + 12, ' ');
        strcpy(work.wrong, end ? end + 1 : s + 12);
        snprintf(work.which, sizeof work.which, "%.*s", end ? (int)(end - s - 12) : 0, s + 12);
    } else if (!strncmp(s, "update ", 7)) {
        if (sscanf(s + 7, "%23s %23s", work.own, work.newer) != 2) *work.newer = 0;
    } else if (*s) {
        strcpy(work.tail[work.lines++ % TAIL], s);
    }
    LeaveCriticalSection(&work.lock);
}
static DWORD WINAPI reader(void *arg) {
    (void)arg;
    char buffer[LINE], line[LINE];
    size_t n = 0;
    DWORD got;
    while (ReadFile(work.pipe, buffer, sizeof buffer, &got, NULL) && got)
        for (DWORD i = 0; i < got; i++) {
            if (buffer[i] == '\n') line[n] = 0, take(line), n = 0;
            else if (buffer[i] != '\r' && n < sizeof line - 1) line[n++] = buffer[i];
        }
    return 0;
}
static int build(const wchar_t *mode, const wchar_t *args) {
    work.share = 0, work.lines = work.cancelled = 0, *work.text = *work.wrong = *work.which = 0;
    work.began = GetTickCount64();
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    HANDLE write;
    if (!CreatePipe(&work.pipe, &write, &inherit, 0)) return 0;
    SetHandleInformation(work.pipe, HANDLE_FLAG_INHERIT, 0);
    work.process = start(mode, args, write);
    CloseHandle(write);
    if (work.process) work.reader = CreateThread(NULL, 0, reader, NULL, 0, NULL);
    else CloseHandle(work.pipe);
    return work.process != NULL;
}
static int built(void) {                                   // after its end. 1: the game is there
    int code = finish(work.process);
    work.process = NULL;
    WaitForSingleObject(work.reader, 5000);
    CloseHandle(work.reader);
    CloseHandle(work.pipe);
    return !code;
}

// ---- a newer version, which update.py has left in update\new: each part of it changes places with the one before
static int move(const wchar_t *from, const wchar_t *to) {   // a virus scanner may still look at what is new
    for (int i = 0; i < 40; i++, Sleep(250)) {
        if (MoveFileExW(from, to, 0)) return 1;
        DWORD e = GetLastError();
        if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION) return 0;
    }
    return 0;
}
static void part_path(wchar_t *path, const wchar_t *folder, const wchar_t *name) {
    swprintf(path, LONG_PATH + 300, L"%ls\\%ls%ls", root, folder, name);
}
static int install(void) {                                 // 1: all of it is in place; 0: nothing has changed
    enum { PARTS = 32 };
    static wchar_t names[PARTS][260], here[LONG_PATH + 300], old[LONG_PATH + 300], new[LONG_PATH + 300];
    int n = 0, i, ok = 1;
    WIN32_FIND_DATAW f;
    part_path(new, L"update\\new\\", L"*");
    HANDLE h = FindFirstFileW(new, &f);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(f.cFileName, L".") || !wcscmp(f.cFileName, L"..") || !_wcsicmp(f.cFileName, L"data") || !_wcsicmp(f.cFileName, L"update")) continue;
        if (n == PARTS) ok = 0;
        else wcscpy(names[n++], f.cFileName);
    } while (FindNextFileW(h, &f));
    FindClose(h);
    part_path(old, L"update\\old", L"");
    if (!ok || !n || (!CreateDirectoryW(old, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)) return 0;
    for (i = 0; i < n && ok; i++) {
        part_path(here, L"", names[i]), part_path(old, L"update\\old\\", names[i]), part_path(new, L"update\\new\\", names[i]);
        int was = GetFileAttributesW(here) != INVALID_FILE_ATTRIBUTES;
        if (was && !move(here, old)) ok = 0;
        else if (!move(new, here)) ok = 0, was && move(old, here);
    }
    if (ok) return 1;
    for (i -= 2; i >= 0; i--) {                            // the one that failed is back already
        part_path(here, L"", names[i]), part_path(old, L"update\\old\\", names[i]), part_path(new, L"update\\new\\", names[i]);
        if (move(here, new) && GetFileAttributesW(old) != INVALID_FILE_ATTRIBUTES) move(old, here);
    }
    return 0;
}
static int again(const wchar_t *given) {                   // Alph.exe as it is now, instead of this one
    static wchar_t exe[LONG_PATH + 300], line[2 * LONG_PATH];
    part_path(exe, L"", L"Alph.exe");
    if (swprintf(line, 2 * LONG_PATH, L"\"%ls\" %ls", exe, given) < 0) return 0;
    STARTUPINFOW si = {.cb = sizeof si};
    PROCESS_INFORMATION pi;
    AllowSetForegroundWindow(ASFW_ANY);
    if (!CreateProcessW(exe, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return 0;
    CloseHandle(pi.hThread), CloseHandle(pi.hProcess);
    return 1;
}

// ---- the window
enum { CHECK, SETUP, BUILD, STOPPED, FAILED, SORRY, OFFER, FETCH, NOT_FETCHED };      // pages. SORRY: nothing to try again
enum { NONE, GAME_FILE, GAME_FOLDER, UPDATE, KEYS, GO, CANCEL, OPEN_LOG, AGAIN, LEAVE, TAKE, LATER };
static HWND win;
static int page, done, focus, hover, pressed;              // done: 1 the game is built or this version stays, 2 there is a new one, -1 the player leaves
static struct { float x, y, w, h; int id; } spots[8];      // the buttons on show, in the order Tab takes
static int spot_n;
static wchar_t game[LONG_PATH], update[LONG_PATH], keys[LONG_PATH], args[4 * LONG_PATH];
static int whole;                                          // the game's file or folder needs no other
static const char *title;                                  // of FAILED and SORRY
static const wchar_t *log_name;
static ITaskbarList3 *taskbar;

static void data_path(wchar_t *path, const wchar_t *name) {
    static wchar_t data[LONG_PATH];
    if (!GetEnvironmentVariableW(L"RECOMPLAUNCHER_DATA", data, LONG_PATH)) swprintf(data, LONG_PATH, L"%ls\\data", root);
    swprintf(path, LONG_PATH + 64, L"%ls\\%ls", data, name);
}
static int free_space(void) {                              // GB, on the drive the game goes to
    static wchar_t path[LONG_PATH + 64];
    ULARGE_INTEGER left;
    data_path(path, L"");
    for (;;) {                                             // the folder may not be there yet
        if (GetDiskFreeSpaceExW(path, &left, NULL, NULL)) return (int)(left.QuadPart >> 30);
        wchar_t *cut = wcsrchr(path, '\\');
        if (!cut) return -1;
        *cut = 0;
    }
}

static void button(int id, float x, float y, float w, float h, const char *s, int on, int main) {
    int lit = hover == id && !pressed;
    uint32_t color = !on ? PANEL : main ? lit ? GRASS_LIT : GRASS : lit ? CHOSEN : UNDER;
    if (on && focus == id) draw32_box(x - 2, y - 2, w + 4, h + 4, 10, LEAF);
    draw32_box(x, y, w, h, 8, color);
    draw32_words(x + w / 2, y + h / 2 + 6, 17, on ? WHITE : FAINT, 1, s);
    if (on && spot_n < 8) spots[spot_n].x = x, spots[spot_n].y = y, spots[spot_n].w = w, spots[spot_n].h = h, spots[spot_n++].id = id;
}
static void fit(char *s, float size, float wide, int end) {   // cut with dots to that width; end: keep the end, as of a path
    size_t n = strlen(s);
    while (n > 8 && draw32_wide(s, size) > wide) {
        if (end) {
            size_t cut = 4;                                // never through a character of several bytes
            while (cut < n && (s[cut] & 0xc0) == 0x80) cut++;
            memmove(s + 3, s + cut, n - cut + 1), memcpy(s, "...", 3), n -= cut - 3;
        } else {
            size_t cut = n - 4;
            while (cut && (s[cut] & 0xc0) == 0x80) cut--;
            strcpy(s + cut, "..."), n = cut + 3;
        }
    }
}
static void row(float y, const char *name, const wchar_t *path, const char *none, const char *id, int on, float wide) {
    static char s[3 * LONG_PATH];
    int wrong = *work.wrong && !strcmp(work.which, id);
    draw32_box(60, y, 840, 74, 10, PANEL);
    if (wrong) draw32_box(60, y + 8, 4, 58, 2, WARN);
    draw32_words(84, y + 30, 19, on ? WHITE : FAINT, 0, name);
    if (wrong) snprintf(s, sizeof s, "%s", work.wrong);
    else if (*path && on) WideCharToMultiByte(CP_UTF8, 0, path, -1, s, sizeof s, NULL, NULL);
    else snprintf(s, sizeof s, "%s", none);
    fit(s, 15, wide, !wrong && *path && on);
    draw32_words(84, y + 55, 15, wrong ? WARN : *path && on ? LEAF : on ? GREY : FAINT, 0, s);
}
static int ready(void) { return *game && (whole || *keys); }

static void draw(void) {
    char s[LINE + 64];
    spot_n = 0;
    if (page == CHECK) {
        draw32_words(480, 280, 24, GREY, 1, "Alph is getting ready...");
    } else if (page == SETUP) {
        int space = free_space();
        draw32_head("Set up Alph");
        draw32_words(60, 128, 16, GREY, 0, "Alph builds Pikmin 3 Deluxe for this PC from your own copy: the game with its update 1.1.3. This is done once.");
        row(148, "The game", game, "A .nup, .nsp, .xci, .nsz or .xcz file, or a folder with exefs and romfs", "game", 1, 565);
        button(GAME_FILE, 666, 166, 104, 38, "File...", 1, 0);
        button(GAME_FOLDER, 780, 166, 104, 38, "Folder...", 1, 0);
        row(230, "Update 1.1.3", update, whole ? "Not needed: your copy has it" : "An .nsp or .nsz file. Leave it out if the game's file holds the update too",
            "update", !whole, 680);
        button(UPDATE, 780, 248, 104, 38, "File...", !whole, 0);
        row(312, "prod.keys", keys, whole ? "Not needed for this copy" : "The keys of your own console, for all files but .nup", "keys", !whole, 680);
        button(KEYS, 780, 330, 104, 38, "File...", !whole, 0);
        button(GO, 380, 410, 200, 50, "Build the game", ready(), 1);
        if (space < 0) snprintf(s, sizeof s, "Needs 18 GB of free space. You can also drop the files here.");
        else snprintf(s, sizeof s, "Needs 18 GB of free space; this drive has %d GB. You can also drop the files here.", space);
        draw32_words(60, 508, 15, space >= 0 && space < 18 ? WARN : GREY, 0, s);
    } else if (page == BUILD) {
        static const struct { double until; const char *what; } steps[] = {   // prepare.py, SHARES
            {.30, "Unpack your copy"}, {.42, "Translate the code"}, {.80, "Compile the game"}, {1, "Prepare the shaders"}};
        EnterCriticalSection(&work.lock);
        double share = work.share < 0 ? 0 : work.share > 1 ? 1 : work.share;
        snprintf(s, sizeof s, "%s", *work.text ? work.text : "Checking");
        LeaveCriticalSection(&work.lock);
        draw32_head("Building the game");
        fit(s, 20, 700, 0);
        draw32_words(60, 158, 20, WHITE, 0, s);
        snprintf(s, sizeof s, "%d %%", (int)(share * 100));
        draw32_words(900, 158, 20, WHITE, 2, s);
        draw32_box(60, 176, 840, 18, 9, PANEL);
        if (share > 0) draw32_box(60, 176, share * 840 < 18 ? 18 : (float)share * 840, 18, 9, LEAF);
        for (int i = 0; i < 4; i++) {
            int over = share >= steps[i].until, now = !over && (!i || share >= steps[i - 1].until);
            float y = 246 + 34 * (float)i;
            draw32_box(62, y - 13, 14, 14, 7, over ? LEAF : now ? WHITE : PANEL);
            draw32_words(92, y, 18, over ? GREY : now ? WHITE : FAINT, 0, steps[i].what);
        }
        int minutes = (int)((GetTickCount64() - work.began) / 60000);
        if (minutes) snprintf(s, sizeof s, "This takes several minutes the first time: %d min so far. Alph goes on by itself when it is done.", minutes);
        else snprintf(s, sizeof s, "This takes several minutes the first time. Alph goes on by itself when it is done.");
        draw32_words(60, 400, 16, GREY, 0, s);
        button(CANCEL, 400, 430, 160, 46, "Cancel", 1, 0);
    } else if (page == OFFER) {
        snprintf(s, sizeof s, "Alph v%s is out", work.newer);
        draw32_head(s);
        snprintf(s, sizeof s, "You have v%s. The update keeps your save and settings.", work.own);
        draw32_words(60, 150, 18, GREY, 0, s);
        draw32_words(60, 180, 18, GREY, 0, "The game is then built again, which takes several minutes. Online, both players need the same version.");
        button(TAKE, 290, 300, 180, 50, "Update now", 1, 1);
        button(LATER, 490, 300, 180, 50, "Not now", 1, 0);
        draw32_words(60, 508, 15, FAINT, 0, "\"Look for updates\" in the settings turns this question off.");
    } else if (page == FETCH) {
        EnterCriticalSection(&work.lock);
        double share = work.share < 0 ? 0 : work.share > 1 ? 1 : work.share;
        snprintf(s, sizeof s, "%s", *work.text ? work.text : "Starting");
        LeaveCriticalSection(&work.lock);
        draw32_head("Updating Alph");
        draw32_words(60, 158, 20, WHITE, 0, s);
        draw32_box(60, 176, 840, 18, 9, PANEL);
        if (share > 0) draw32_box(60, 176, share * 840 < 18 ? 18 : (float)share * 840, 18, 9, LEAF);
        draw32_words(60, 240, 16, GREY, 0, "Alph starts again by itself when the new version is in place.");
        button(CANCEL, 400, 430, 160, 46, "Cancel", 1, 0);
    } else if (page == STOPPED) {
        draw32_head("The build was stopped");
        draw32_words(60, 150, 18, GREY, 0, "The steps that were finished are kept. Going on starts with the one that was not.");
        button(AGAIN, 290, 300, 180, 50, "Go on", 1, 1);
        button(LEAVE, 490, 300, 180, 50, "Close", 1, 0);
    } else {
        draw32_head(title);
        for (int i = work.lines > TAIL ? work.lines - TAIL : 0, y = 146; i < work.lines; i++, y += 28) {
            snprintf(s, sizeof s, "%s", work.tail[i % TAIL]);
            fit(s, 16, 840, 0);
            draw32_words(60, (float)y, 16, GREY, 0, s);
        }
        float x = page == FAILED ? 190 : log_name ? 290 : 390;
        if (page == FAILED) button(AGAIN, x, 380, 180, 50, "Try again", 1, 1), x += 200;
        if (log_name) button(OPEN_LOG, x, 380, 180, 50, "Open the log", 1, 0), x += 200;
        if (page == NOT_FETCHED) button(LATER, 380, 380, 200, 50, "Go on without it", 1, 1);
        else button(LEAVE, x, 380, 180, 50, "Close", 1, 0);
    }
}

static void go(int to) {
    page = to, hover = pressed = NONE;
    focus = to == SETUP ? !*game ? GAME_FILE : ready() ? GO : KEYS : to == BUILD || to == FETCH ? CANCEL : to == OFFER ? TAKE : to == NOT_FETCHED ? LATER : to == CHECK ? NONE : to == SORRY ? LEAVE : AGAIN;
    if (taskbar) ITaskbarList3_SetProgressState(taskbar, win, to == BUILD || to == FETCH ? TBPF_NORMAL : TBPF_NOPROGRESS);
    if (to != BUILD && to != FETCH) SetWindowTextW(win, TITLE);
    InvalidateRect(win, NULL, FALSE);
}
static void sorry(int to, const char *what, const char *const *lines, const wchar_t *log) {   // lines NULL: the build's last ones
    title = what, log_name = log;
    if (lines)
        for (work.lines = 0; *lines; lines++) snprintf(work.tail[work.lines++ % TAIL], LINE, "%s", *lines);
    go(to);
}
static void begin(int to) {
    static const char *const lines[] = {"The Python in Alph's app folder does not start. Unpack the whole zip again, and see whether",
                                        "a virus scanner has taken a file away.", NULL};
    if (build(L"--prepare", args)) go(to);
    else sorry(SORRY, "The build does not start", lines, NULL);
}
static void ended(void) {                                  // the build's process has
    static const char *const stays[] = {"A file of this version is in use, or the folder cannot be written to.",
                                        "Close Alph's other windows and try again at the next start. This version still works.", NULL};
    if (page == FETCH) {
        int there = built();
        if (work.cancelled) done = 1;
        else if (!there) sorry(NOT_FETCHED, "The update did not work", NULL, NULL);
        else if (install()) done = 2;
        else sorry(NOT_FETCHED, "The update could not be put in place", stays, NULL);
    } else if (built()) {
        done = 1;
    } else if (work.cancelled) {
        go(STOPPED);
    } else if (*work.wrong) {
        if (!*args) *work.wrong = 0;                       // nothing was chosen yet
        go(SETUP);
    } else {
        sorry(FAILED, "The game could not be built", NULL, L"build.log");
    }
}

static int pick(const wchar_t *what, const COMDLG_FILTERSPEC *types, int count, wchar_t *path) {   // no types: a folder
    IFileOpenDialog *d;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_ALL, &IID_IFileOpenDialog, (void **)&d))) return 0;
    IFileOpenDialog_SetTitle(d, what);
    FILEOPENDIALOGOPTIONS options = 0;
    IFileOpenDialog_GetOptions(d, &options);
    IFileOpenDialog_SetOptions(d, options | FOS_FORCEFILESYSTEM | (types ? 0 : FOS_PICKFOLDERS));
    if (types) IFileOpenDialog_SetFileTypes(d, (UINT)count, types);
    IShellItem *item = NULL;
    wchar_t *name = NULL;
    int ok = SUCCEEDED(IFileOpenDialog_Show(d, win)) && SUCCEEDED(IFileOpenDialog_GetResult(d, &item)) &&
             SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &name)) && wcslen(name) < LONG_PATH;
    if (ok) wcscpy(path, name);
    CoTaskMemFree(name);
    if (item) IShellItem_Release(item);
    IFileOpenDialog_Release(d);
    return ok;
}
static int ends(const wchar_t *path, const wchar_t *with) {
    size_t n = wcslen(path), m = wcslen(with);
    return n >= m && !_wcsicmp(path + n - m, with);
}
static void chose(const char *id) {
    if (!strcmp(id, "game")) {
        DWORD a = GetFileAttributesW(game);
        whole = ends(game, L".nup") || (a != INVALID_FILE_ATTRIBUTES && a & FILE_ATTRIBUTE_DIRECTORY);
    }
    if (!strcmp(work.which, id)) *work.wrong = 0;
    go(SETUP);
}
static void dropped(HDROP files) {
    static wchar_t path[LONG_PATH];
    UINT n = DragQueryFileW(files, 0xffffffff, NULL, 0);
    for (UINT i = 0; i < n && page == SETUP; i++) {
        if (!DragQueryFileW(files, i, path, LONG_PATH)) continue;
        int package = ends(path, L".nsp") || ends(path, L".nsz");
        if (ends(path, L".keys")) wcscpy(keys, path), chose("keys");
        else if (package && *game && !whole) wcscpy(update, path), chose("update");
        else wcscpy(game, path), chose("game");
    }
    DragFinish(files);
}
static void add(const wchar_t *name, const wchar_t *path) {   // a path has no quotes; a last backslash would escape one
    size_t n = wcslen(args), l = wcslen(path);
    if (l) swprintf(args + n, 4 * LONG_PATH - n, L" \"%ls%ls%ls\"", name, path, path[l - 1] == '\\' ? L"\\" : L"");
}
static void act(int id) {
    static const COMDLG_FILTERSPEC games[] = {{L"Switch games", L"*.nup;*.nsp;*.xci;*.nsz;*.xcz"}},
                                   updates[] = {{L"Switch updates", L"*.nsp;*.nsz"}}, key[] = {{L"Keys", L"*.keys"}, {L"All files", L"*.*"}};
    static wchar_t path[LONG_PATH + 64], name[64];
    if (id == GAME_FILE && pick(L"Choose the game", games, 1, game)) chose("game");
    if (id == GAME_FOLDER && pick(L"Choose the folder with exefs and romfs", NULL, 0, game)) chose("game");
    if (id == UPDATE && pick(L"Choose update 1.1.3", updates, 1, update)) chose("update");
    if (id == KEYS && pick(L"Choose your console's prod.keys", key, 2, keys)) chose("keys");
    if (id == GO && ready()) {
        *args = 0;
        add(L"--game=", game);
        if (!whole) add(L"--update=", update), add(L"--keys=", keys);
        begin(BUILD);
    }
    if (id == CANCEL && work.process) work.cancelled = 1, TerminateJobObject(job, 1);
    if (id == TAKE) {
        if (build(L"--fetch-update", L"")) go(FETCH);
        else done = 1;
    }
    if (id == LATER) done = 1;
    if (id == AGAIN) begin(BUILD);
    if (id == LEAVE) done = -1;
    if (id == OPEN_LOG) {
        swprintf(name, 64, L"logs\\%ls", log_name);
        data_path(path, name);
        ShellExecuteW(win, L"open", path, NULL, NULL, SW_SHOWNORMAL);
    }
}

static int spot_at(LPARAM where) {
    float x, y;
    draw32_point((float)GET_X_LPARAM(where), (float)GET_Y_LPARAM(where), &x, &y);
    for (int i = 0; i < spot_n; i++)
        if (x >= spots[i].x && y >= spots[i].y && x < spots[i].x + spots[i].w && y < spots[i].y + spots[i].h) return spots[i].id;
    return NONE;
}
static void move_focus(int by) {
    int at = by > 0 ? -1 : 0;
    for (int i = 0; i < spot_n; i++)
        if (spots[i].id == focus) at = i;
    if (spot_n) focus = spots[(at + by + spot_n) % spot_n].id;
    InvalidateRect(win, NULL, FALSE);
}
static void paint(HWND h) {
    static uint32_t *pixels;
    static int pw, ph;
    PAINTSTRUCT p;
    RECT r;
    HDC dc = BeginPaint(h, &p);
    GetClientRect(h, &r);
    if (r.right > 0 && r.bottom > 0) {
        if (r.right != pw || r.bottom != ph) free(pixels), pixels = malloc((size_t)r.right * (size_t)r.bottom * 4), pw = r.right, ph = r.bottom;
        if (pixels) {
            draw32_to(pixels, pw, ph, pw * 4);
            draw();
            BITMAPINFO b = {.bmiHeader = {.biSize = sizeof b.bmiHeader, .biWidth = pw, .biHeight = -ph, .biPlanes = 1, .biBitCount = 32}};
            SetDIBitsToDevice(dc, 0, 0, (DWORD)pw, (DWORD)ph, 0, 0, 0, (UINT)ph, pixels, &b, DIB_RGB_COLORS);
        } else {
            pw = 0;
        }
    }
    EndPaint(h, &p);
}
static LRESULT CALLBACK proc(HWND h, UINT what, WPARAM a, LPARAM b) {
    switch (what) {
    case WM_PAINT: paint(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: InvalidateRect(h, NULL, FALSE); return 0;
    case WM_CLOSE: done = -1; return 0;
    case WM_DROPFILES: dropped((HDROP)a); return 0;
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)b;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO: ((MINMAXINFO *)b)->ptMinTrackSize = (POINT){W * 2 / 3, H * 2 / 3}; return 0;
    case WM_MOUSEMOVE: {
        int now = spot_at(b);
        TRACKMOUSEEVENT t = {sizeof t, TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
        if (now != hover) hover = now, InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_MOUSELEAVE: hover = NONE, InvalidateRect(h, NULL, FALSE); return 0;
    case WM_SETCURSOR:
        if (LOWORD(b) != HTCLIENT) break;
        SetCursor(LoadCursorW(NULL, (LPCWSTR)(hover ? IDC_HAND : IDC_ARROW)));
        return TRUE;
    case WM_LBUTTONDOWN: hover = pressed = spot_at(b), SetCapture(h), InvalidateRect(h, NULL, FALSE); return 0;
    case WM_LBUTTONUP: {
        int was = pressed;
        ReleaseCapture();
        pressed = NONE, InvalidateRect(h, NULL, FALSE);
        if (was && was == spot_at(b)) act(was);
        return 0;
    }
    case WM_KEYDOWN:
        if (a == VK_TAB) move_focus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1);
        if (a == VK_DOWN || a == VK_RIGHT) move_focus(1);
        if (a == VK_UP || a == VK_LEFT) move_focus(-1);
        if ((a == VK_RETURN || a == VK_SPACE) && !(b & 1 << 30))
            for (int i = 0; i < spot_n; i++)
                if (spots[i].id == focus) { act(focus); break; }
        return 0;
    }
    return DefWindowProcW(h, what, a, b);
}
static void open_window(HINSTANCE self) {
    if (win) return;
    WNDCLASSEXW c = {.cbSize = sizeof c, .lpfnWndProc = proc, .hInstance = self, .hIcon = LoadIconW(self, MAKEINTRESOURCEW(1)),
                     .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW), .lpszClassName = L"AlphSetup"};
    RegisterClassExW(&c);
    int dpi = (int)GetDpiForSystem();
    RECT r = {0, 0, MulDiv(W, dpi, 96), MulDiv(H, dpi, 96)}, screen;
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, (UINT)dpi);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &screen, 0);
    int w = r.right - r.left, h = r.bottom - r.top;
    win = CreateWindowExW(WS_EX_ACCEPTFILES, c.lpszClassName, TITLE, WS_OVERLAPPEDWINDOW, screen.left + (screen.right - screen.left - w) / 2,
                          screen.top + (screen.bottom - screen.top - h) / 2, w, h, NULL, NULL, self, NULL);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(win, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    if (!taskbar && FAILED(CoCreateInstance(&CLSID_TaskbarList, NULL, CLSCTX_ALL, &IID_ITaskbarList3, (void **)&taskbar))) taskbar = NULL;
    ShowWindow(win, SW_SHOWNORMAL);
    SetForegroundWindow(win);
}
static int run(void) {                                     // until the game is built (1) or the player leaves (-1)
    MSG m;
    int said = -1;
    ULONGLONG drawn = 0;
    for (done = 0; !done;) {
        DWORD n = work.process ? 1 : 0;
        MsgWaitForMultipleObjects(n, &work.process, FALSE, n ? 100 : INFINITE, QS_ALLINPUT);
        if (n && WaitForSingleObject(work.process, 0) == WAIT_OBJECT_0) ended();   // asked for by itself: messages can hide it
        while (!done && PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) TranslateMessage(&m), DispatchMessageW(&m);
        if (page == CHECK && work.share > .011) go(BUILD);
        if ((page != BUILD && page != FETCH) || done || GetTickCount64() - drawn < 100) continue;
        drawn = GetTickCount64();
        int now = (int)(work.share * 100);
        if (now != said) {
            wchar_t s[64];
            swprintf(s, 64, L"%d %% - " TITLE, now);
            SetWindowTextW(win, s);
            said = now;
        }
        if (taskbar) ITaskbarList3_SetProgressValue(taskbar, win, (ULONGLONG)now, 100);
        InvalidateRect(win, NULL, FALSE);
    }
    return done;
}

int WINAPI wWinMain(HINSTANCE self, HINSTANCE before, wchar_t *unused, int show) {
    (void)before, (void)unused, (void)show;
    static wchar_t mark[LONG_PATH + 64];
    DWORD n = GetModuleFileNameW(NULL, root, LONG_PATH);
    while (n && root[n - 1] != '\\') n--;
    if (n) root[n - 1] = 0;
    swprintf(python, LONG_PATH, L"%ls\\app\\python\\python.exe", root);
    InitializeCriticalSection(&work.lock);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    const wchar_t *given = after_name(GetCommandLineW()), *rest;
    if (GetFileAttributesW(python) == INVALID_FILE_ATTRIBUTES) {   // was an update cut off between two moves?
        static wchar_t old[LONG_PATH + 300], app[LONG_PATH + 300];
        part_path(old, L"update\\old\\", L"app"), part_path(app, L"", L"app");
        MoveFileExW(old, app, 0);
    }
    if (GetFileAttributesW(python) == INVALID_FILE_ATTRIBUTES) {
        static const char *const lines[] = {"The app folder next to Alph.exe is missing.", "Unpack the whole zip into a folder and start Alph.exe there.", NULL};
        if (flag(given, L"--prepare") || flag(given, L"--play")) return 1;
        open_window(self);
        sorry(SORRY, "Alph is not complete", lines, NULL);
        run();
        return 1;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit = {.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE};
    job = CreateJobObjectW(NULL, NULL);
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof limit);
    if ((rest = flag(given, L"--prepare"))) return finish(start(L"--prepare", rest, NULL));
    if ((rest = flag(given, L"--play"))) return finish(start(L"--play", rest, NULL));

    data_path(mark, L"alph\\build.json");                  // once the game is built, a start shows this window only if there is something to do
    int first = GetFileAttributesW(mark) == INVALID_FILE_ATTRIBUTES, ok = 0;
    if (first) open_window(self), go(CHECK), UpdateWindow(win);
    if (build(L"--check-update", L"")) {                   // an answer that takes longer is for another time
        if (WaitForSingleObject(work.process, 4000) == WAIT_TIMEOUT) TerminateJobObject(job, 1);
        built();
        if (*work.newer) {
            open_window(self);
            go(OFFER);
            int chosen = run();
            if (chosen < 0) return 1;
            if (chosen == 2 && again(given)) return 0;
            go(CHECK), UpdateWindow(win);
        }
    }
    if (first) {
        begin(CHECK);
    } else if (build(L"--prepare", args) && WaitForSingleObject(work.process, 3000) == WAIT_TIMEOUT) {
        open_window(self);
        go(CHECK);
    } else if (!(ok = work.process && built())) {
        open_window(self);
        if (*work.wrong) *work.wrong = 0, go(SETUP);
        else sorry(FAILED, "The game could not be built", NULL, L"build.log");
    }
    if (!ok && run() < 0) return 1;                        // the job ends a build that still runs
    AllowSetForegroundWindow(ASFW_ANY);
    HANDLE play = start(L"--play", given, NULL);
    if (win) DestroyWindow(win), win = NULL;
    ULONGLONG began = GetTickCount64();
    int code = finish(play);
    if (code && GetTickCount64() - began < 60000) {
        static const char *const lines[] = {"It ended with an error soon after its start. The log says why.",
                                            "It needs a graphics card with Vulkan 1.3 and a current driver.", NULL};
        open_window(self);
        sorry(SORRY, "The game stopped", lines, L"alph.log");
        run();
    }
    return code;
}

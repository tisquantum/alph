// Alph.exe, the program of a release: sets the game up from the player's copy when that is needed, and starts it.
//
//   Alph.exe [options of the game]     asks for the copy the first time, builds with a progress window, starts the game
//   Alph.exe --prepare --game=FILE     the build alone, without a window, for RecompLauncher (alph/prepare.py)
//   Alph.exe --play [options]          the start alone (alph/play.py)
//
// The work is done by `python -m alph` with the Python in app\python. Its processes are in a job, so ending this program,
// or Cancel, ends them too. tools/release_alph.py compiles it. The windows are the system's own task dialogs.
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

enum { LONG_PATH = 32768, TAIL = 6, LINE = 1024 };
enum { PICK_FILE = 100, PICK_FOLDER, TRY_AGAIN, OPEN_LOG };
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

// ---- asking for the copy
static int pick(const wchar_t *title, const COMDLG_FILTERSPEC *types, int count, wchar_t *path) {   // no types: a folder
    IFileOpenDialog *d;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_ALL, &IID_IFileOpenDialog, (void **)&d))) return 0;
    IFileOpenDialog_SetTitle(d, title);
    FILEOPENDIALOGOPTIONS options = 0;
    IFileOpenDialog_GetOptions(d, &options);
    IFileOpenDialog_SetOptions(d, options | FOS_FORCEFILESYSTEM | (types ? 0 : FOS_PICKFOLDERS));
    if (types) IFileOpenDialog_SetFileTypes(d, (UINT)count, types);
    IShellItem *item = NULL;
    wchar_t *name = NULL;
    int ok = SUCCEEDED(IFileOpenDialog_Show(d, NULL)) && SUCCEEDED(IFileOpenDialog_GetResult(d, &item)) &&
             SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &name)) && wcslen(name) < LONG_PATH;
    if (ok) wcscpy(path, name);
    CoTaskMemFree(name);
    if (item) IShellItem_Release(item);
    IFileOpenDialog_Release(d);
    return ok;
}
static void add(wchar_t *args, const wchar_t *name, const wchar_t *path) {   // a path has no quotes; a last backslash would escape one
    size_t n = wcslen(args), l = wcslen(path);
    swprintf(args + n, 4 * LONG_PATH - n, L" \"%ls%ls%ls\"", name, path, l && path[l - 1] == '\\' ? L"\\" : L"");
}
static int ask(const wchar_t *problem, wchar_t *args) {
    static const TASKDIALOG_BUTTON buttons[] = {
        {PICK_FILE, L"Choose a file\n.nup, or .nsp, .xci, .nsz or .xcz with your prod.keys"},
        {PICK_FOLDER, L"Choose a folder\nwith exefs and romfs, the update included"}};
    static wchar_t text[2048];
    swprintf(text, 2048, L"%ls%lsAlph builds Pikmin 3 Deluxe for this PC from your own copy: the game with its update 1.1.3. "
             L"This is done once. It needs 18 GB of free space.", problem ? problem : L"", problem ? L"\n\n" : L"");
    TASKDIALOGCONFIG c = {.cbSize = sizeof c, .dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION,
                          .dwCommonButtons = TDCBF_CANCEL_BUTTON, .pszWindowTitle = TITLE, .pszMainInstruction = L"Choose your copy of the game",
                          .pszContent = text, .cButtons = 2, .pButtons = buttons,
                          .pszMainIcon = problem ? TD_WARNING_ICON : NULL};
    static wchar_t path[LONG_PATH];
    for (;;) {
        int button = 0;
        if (FAILED(TaskDialogIndirect(&c, &button, NULL, NULL)) || (button != PICK_FILE && button != PICK_FOLDER)) return 0;
        args[0] = 0;
        if (button == PICK_FOLDER) {
            if (!pick(L"The folder with exefs and romfs", NULL, 0, path)) continue;
            add(args, L"--game=", path);
            return 1;
        }
        static const COMDLG_FILTERSPEC game[] = {{L"Switch games", L"*.nup;*.nsp;*.xci;*.nsz;*.xcz"}},
                                       update[] = {{L"Switch updates", L"*.nsp;*.nsz"}}, keys[] = {{L"Keys", L"*.keys"}};
        if (!pick(L"The game", game, 1, path)) continue;
        add(args, L"--game=", path);
        const wchar_t *dot = wcsrchr(path, '.');
        if (dot && !_wcsicmp(dot, L".nup")) return 1;
        int which = 0;
        TaskDialog(NULL, NULL, TITLE, L"Now the update and your keys",
                   L"Next choose the file of update 1.1.3, then the prod.keys of your console. If the game's file holds the update "
                   L"too, cancel the first of the two.", TDCBF_OK_BUTTON | TDCBF_CANCEL_BUTTON, NULL, &which);
        if (which != IDOK) continue;
        if (pick(L"Update 1.1.3", update, 1, path)) add(args, L"--update=", path);
        if (!pick(L"Your console's prod.keys", keys, 1, path)) continue;
        add(args, L"--keys=", path);
        return 1;
    }
}

// ---- the build with a progress window
typedef struct {
    HANDLE process, pipe, reader;
    CRITICAL_SECTION lock;
    double share;
    wchar_t text[LINE], tail[TAIL][LINE], wrong[LINE];     // what runs, the last other lines, and the reason of a wrong-input
    int lines, game_missing, cancelled;
} Work;

static void take(Work *w, char *s) {                       // a line of alph/prepare.py
    wchar_t line[LINE];
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, line, LINE)) return;
    EnterCriticalSection(&w->lock);
    wchar_t *end;
    if (!wcsncmp(line, L"progress ", 9)) {
        w->share = wcstod(line + 9, &end);
        wcscpy(w->text, *end == ' ' ? end + 1 : end);
    } else if (!wcsncmp(line, L"wrong-input ", 12)) {
        end = wcschr(line + 12, ' ');
        wcscpy(w->wrong, end ? end + 1 : line + 12);
    } else if (*line) {
        wcscpy(w->tail[w->lines++ % TAIL], line);
    }
    LeaveCriticalSection(&w->lock);
}
static DWORD WINAPI reader(void *arg) {
    Work *w = arg;
    char buffer[LINE], line[LINE];
    size_t n = 0;
    DWORD got;
    while (ReadFile(w->pipe, buffer, sizeof buffer, &got, NULL) && got)
        for (DWORD i = 0; i < got; i++) {
            if (buffer[i] == '\n') line[n] = 0, take(w, line), n = 0;
            else if (buffer[i] != '\r' && n < sizeof line - 1) line[n++] = buffer[i];
        }
    return 0;
}
static HRESULT CALLBACK shown(HWND h, UINT what, WPARAM a, LPARAM b, LONG_PTR data) {
    (void)b;
    Work *w = (Work *)data;
    if (what == TDN_DIALOG_CONSTRUCTED) SendMessageW(h, TDM_SET_PROGRESS_BAR_RANGE, 0, MAKELPARAM(0, 1000));
    if (what == TDN_BUTTON_CLICKED && a == IDCANCEL && WaitForSingleObject(w->process, 0) == WAIT_TIMEOUT) {
        w->cancelled = 1;
        TerminateJobObject(job, 1);
    }
    if (what == TDN_TIMER) {
        static wchar_t text[LINE + 64];
        EnterCriticalSection(&w->lock);
        swprintf(text, LINE + 64, L"%ls (%d %%)", w->text, (int)(w->share * 100));
        SendMessageW(h, TDM_SET_PROGRESS_BAR_POS, (WPARAM)(w->share * 1000), 0);
        LeaveCriticalSection(&w->lock);
        SendMessageW(h, TDM_SET_ELEMENT_TEXT, TDE_CONTENT, (LPARAM)text);
        if (WaitForSingleObject(w->process, 0) == WAIT_OBJECT_0) SendMessageW(h, TDM_CLICK_BUTTON, IDCANCEL, 0);
    }
    return S_OK;
}
static int build(const wchar_t *args, Work *w) {           // 1: the game is there
    *w = (Work){0};
    InitializeCriticalSection(&w->lock);
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    HANDLE write;
    if (!CreatePipe(&w->pipe, &write, &inherit, 0)) return 0;
    SetHandleInformation(w->pipe, HANDLE_FLAG_INHERIT, 0);
    w->process = start(L"--prepare", args, write);
    CloseHandle(write);
    if (!w->process) return 0;
    w->reader = CreateThread(NULL, 0, reader, w, 0, NULL);
    if (WaitForSingleObject(w->process, 3000) == WAIT_TIMEOUT) {   // only a check is over by now
        TASKDIALOGCONFIG c = {.cbSize = sizeof c, .dwFlags = TDF_SHOW_PROGRESS_BAR | TDF_CALLBACK_TIMER | TDF_ALLOW_DIALOG_CANCELLATION | TDF_CAN_BE_MINIMIZED,
                              .dwCommonButtons = TDCBF_CANCEL_BUTTON, .pszWindowTitle = TITLE, .pszMainInstruction = L"Building the game",
                              .pszContent = L" ", .pszFooter = L"This takes several minutes the first time. The game starts when it is done.",
                              .pfCallback = shown, .lpCallbackData = (LONG_PTR)w};
        int button;
        TaskDialogIndirect(&c, &button, NULL, NULL);
    }
    int code = finish(w->process);
    WaitForSingleObject(w->reader, 5000);
    CloseHandle(w->reader);
    CloseHandle(w->pipe);
    return !code;
}
static void open_log(const wchar_t *name) {
    static wchar_t data[LONG_PATH], path[LONG_PATH + 64];
    if (!GetEnvironmentVariableW(L"RECOMPLAUNCHER_DATA", data, LONG_PATH)) swprintf(data, LONG_PATH, L"%ls\\data", root);
    swprintf(path, LONG_PATH + 64, L"%ls\\logs\\%ls", data, name);
    ShellExecuteW(NULL, L"open", path, NULL, NULL, SW_SHOWNORMAL);
}
static int failed(const wchar_t *what, const wchar_t *text, const wchar_t *log, int again) {   // 1: try again
    const TASKDIALOG_BUTTON buttons[] = {{OPEN_LOG, L"Open the log"}, {TRY_AGAIN, L"Try again"}};
    TASKDIALOGCONFIG c = {.cbSize = sizeof c, .dwFlags = TDF_ALLOW_DIALOG_CANCELLATION, .dwCommonButtons = TDCBF_CLOSE_BUTTON,
                          .pszWindowTitle = TITLE, .pszMainIcon = TD_ERROR_ICON, .pszMainInstruction = what, .pszContent = text,
                          .cButtons = again ? 2 : 1, .pButtons = buttons};
    int button = 0;
    TaskDialogIndirect(&c, &button, NULL, NULL);
    if (button == OPEN_LOG) open_log(log);
    return button == TRY_AGAIN;
}

int WINAPI wWinMain(HINSTANCE self, HINSTANCE before, wchar_t *unused, int show) {
    (void)self, (void)before, (void)unused, (void)show;
    static wchar_t args[4 * LONG_PATH], text[TAIL * LINE + 64];
    DWORD n = GetModuleFileNameW(NULL, root, LONG_PATH);
    while (n && root[n - 1] != '\\') n--;
    if (n) root[n - 1] = 0;
    swprintf(python, LONG_PATH, L"%ls\\app\\python\\python.exe", root);
    if (GetFileAttributesW(python) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(NULL, L"The app folder next to Alph.exe is missing. Unpack the whole zip into a folder and start Alph.exe there.",
                    TITLE, MB_ICONERROR);
        return 1;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit = {.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE};
    job = CreateJobObjectW(NULL, NULL);
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof limit);

    const wchar_t *given = after_name(GetCommandLineW()), *rest;
    if ((rest = flag(given, L"--prepare"))) return finish(start(L"--prepare", rest, NULL));
    if ((rest = flag(given, L"--play"))) return finish(start(L"--play", rest, NULL));

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    static Work w;
    while (!build(args, &w)) {
        if (w.cancelled) return 1;
        if (*w.wrong) {                                     // also when nothing was chosen yet: then without a warning
            if (!ask(*args ? w.wrong : NULL, args)) return 1;
            continue;
        }
        *text = 0;
        for (int i = w.lines > TAIL ? w.lines - TAIL : 0; i < w.lines; i++) wcscat(wcscat(text, w.tail[i % TAIL]), L"\n");
        if (!failed(L"The game could not be built", text, L"build.log", 1)) return 1;
    }
    ULONGLONG began = GetTickCount64();
    int code = finish(start(L"--play", given, NULL));
    if (code && GetTickCount64() - began < 60000)
        failed(L"The game stopped", L"It ended with an error soon after its start. The log says why. It needs a graphics card with "
               L"Vulkan 1.3 and a current driver.", L"alph.log", 0);
    return code;
}

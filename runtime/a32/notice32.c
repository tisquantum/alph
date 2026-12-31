// A line of text in a small window above the game's. Online play needs it when the game itself stands still and draws
// nothing: before the other player is there, and while nothing is heard from them. It has a thread of its own.
#ifdef _WIN32                                              // elsewhere notice_sdl.c
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "platform/platform.h"
#include "runtime32.h"
#include "services32.h"

static HWND win;
static char text[256];
static SRWLOCK lock = SRWLOCK_INIT;
static uint64_t until;                                     // 0: until the next call
static int started;

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m != WM_PAINT) return DefWindowProcA(h, m, w, l);
    PAINTSTRUCT ps;
    RECT r;
    char s[sizeof text];
    AcquireSRWLockShared(&lock);
    memcpy(s, text, sizeof s);
    ReleaseSRWLockShared(&lock);
    HDC dc = BeginPaint(h, &ps);
    GetClientRect(h, &r);
    FillRect(dc, &r, GetStockObject(BLACK_BRUSH));
    HFONT font = CreateFontA(-r.bottom * 2 / 5, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    HGDIOBJ was = SelectObject(dc, font);
    SetTextColor(dc, RGB(255, 255, 255)), SetBkMode(dc, TRANSPARENT);
    DrawTextA(dc, s, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, was), DeleteObject(font);
    EndPaint(h, &ps);
    return 0;
}

// At the top of the display the game is on. The window neither takes clicks nor the keyboard.
static void place(void) {
    char s[sizeof text];
    AcquireSRWLockShared(&lock);
    memcpy(s, text, sizeof s);
    int over = until && GetTickCount64() > until;
    ReleaseSRWLockShared(&lock);
    if (!s[0] || over) { ShowWindow(win, SW_HIDE); return; }
    DWORD process = 0;
    HWND front = GetForegroundWindow();
    GetWindowThreadProcessId(front, &process);
    MONITORINFO mi = {sizeof mi};
    GetMonitorInfoA(MonitorFromWindow(process == GetCurrentProcessId() ? front : NULL, MONITOR_DEFAULTTOPRIMARY), &mi);
    int h = (mi.rcMonitor.bottom - mi.rcMonitor.top) / 20;
    int w = min(h * (int)(strlen(s) + 6) / 4, (int)(mi.rcMonitor.right - mi.rcMonitor.left));
    SetWindowPos(win, HWND_TOPMOST, (mi.rcMonitor.left + mi.rcMonitor.right - w) / 2, mi.rcMonitor.top + h, w, h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(win, NULL, FALSE);
}

static DWORD WINAPI run(void *arg) {
    (void)arg;
    WNDCLASSA k = {.lpfnWndProc = proc, .hInstance = GetModuleHandleA(NULL), .lpszClassName = "AlphNotice"};
    RegisterClassA(&k);
    win = CreateWindowExA(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT, "AlphNotice", "Alph",
                          WS_POPUP, 0, 0, 1, 1, NULL, NULL, k.hInstance, NULL);
    if (!win) return 0;
    SetLayeredWindowAttributes(win, 0, 225, LWA_ALPHA);
    SetTimer(win, 1, 200, NULL);
    for (MSG m; GetMessageA(&m, NULL, 0, 0) > 0;) {
        if (m.message == WM_TIMER) place();
        DispatchMessageA(&m);
    }
    return 0;
}

void notice32(const char *s, double seconds) {
    AcquireSRWLockExclusive(&lock);
    snprintf(text, sizeof text, "%s", s ? s : "");
    until = s && seconds > 0 ? GetTickCount64() + (uint64_t)(seconds * 1000) : 0;
    int start = s && !started;
    if (start) started = 1;
    ReleaseSRWLockExclusive(&lock);
    if (start) CloseHandle(CreateThread(NULL, 0, run, NULL, 0, NULL));
}
void notice32_fatal(const char *s) {
    notice32(s, 0);
    Sleep(6000);
    rt32_fatal("%s", s);
}
#endif

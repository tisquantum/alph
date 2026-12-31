// --profile FILE: a sampling profiler, on Windows only (perf does it on Linux). Every millisecond it stops each thread of the program for a moment and notes
// where it is in this program: its own instruction, or for a thread inside a DLL the return address into the program its
// stack unwinds to, and the DLL. One line per place: thread, samples, offset in the exe, the DLL or -.
// tools/alph_profile.py turns the offsets into names.
#ifdef _WIN32
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include <tlhelp32.h>

#include "services32.h"

#define SLOTS (1u << 20)
typedef struct { uint32_t tid, at, dll, n; } Slot;                          // dll: 0 none, else 1 + index
static struct { uint64_t base, end; char name[32]; } dlls[256];
static int ndlls;
static Slot *slots;
static struct { DWORD id; HANDLE h; } threads[256];
static int nthreads;
static uint64_t code, code_end, image, rounds;
static const char *path;
static uint64_t from_ms;

static void list_threads(void) {
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 e = {.dwSize = sizeof e};
    for (BOOL ok = Thread32First(s, &e); ok; ok = Thread32Next(s, &e)) {
        if (e.th32OwnerProcessID != GetCurrentProcessId() || e.th32ThreadID == GetCurrentThreadId()) continue;
        int i = 0;
        while (i < nthreads && threads[i].id != e.th32ThreadID) i++;
        if (i < nthreads || nthreads == 256) continue;
        threads[nthreads].id = e.th32ThreadID;
        threads[nthreads].h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                                         e.th32ThreadID);
        if (threads[nthreads].h) nthreads++;
    }
    CloseHandle(s);
}

static void list_dlls(void) {
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0);
    MODULEENTRY32W e = {.dwSize = sizeof e};
    for (BOOL ok = Module32FirstW(s, &e); ok; ok = Module32NextW(s, &e)) {
        uint64_t b = (uint64_t)(uintptr_t)e.modBaseAddr;
        int i = 0;
        while (i < ndlls && dlls[i].base != b) i++;
        if (i < ndlls || ndlls == 256) continue;
        dlls[ndlls].base = b;
        dlls[ndlls].end = b + e.modBaseSize;
        snprintf(dlls[ndlls].name, sizeof dlls->name, "%ls", e.szModule);
        ndlls++;
    }
    CloseHandle(s);
}
static uint32_t dll_of(uint64_t a) {
    for (int i = 0; i < ndlls; i++)
        if (a >= dlls[i].base && a < dlls[i].end) return (uint32_t)i + 1;
    return 0;
}

static void note(uint32_t tid, uint32_t at, uint32_t dll) {
    for (uint32_t i = (tid * 31 + at + dll * 7919) * 2654435761u >> 12;; i = (i + 1) % SLOTS) {
        Slot *s = &slots[i];
        if (!s->tid) s->tid = tid, s->at = at, s->dll = dll;
        if (s->tid != tid || s->at != at || s->dll != dll) continue;
        s->n++;
        return;
    }
}

static DWORD WINAPI sampler(void *arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    uint64_t start = GetTickCount64();
    for (;; rounds++) {
        Sleep(1);
        if (GetTickCount64() - start < from_ms) { rounds = 0; continue; }
        if (rounds % 500 == 0) list_threads(), list_dlls();
        for (int i = 0; i < nthreads; i++) {
            if (SuspendThread(threads[i].h) == (DWORD)-1) continue;
            CONTEXT c = {.ContextFlags = CONTEXT_FULL};
            uint64_t at = 0;
            uint32_t dll = 0;
            if (GetThreadContext(threads[i].h, &c)) {
                dll = c.Rip >= code && c.Rip < code_end ? 0 : dll_of(c.Rip);
                for (int n = 0; n < 64 && c.Rip; n++) {
                    if (c.Rip >= code && c.Rip < code_end) { at = c.Rip; break; }
                    DWORD64 base, establisher;
                    void *data;
                    RUNTIME_FUNCTION *f = RtlLookupFunctionEntry(c.Rip, &base, NULL);
                    if (f) {
                        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &data, &establisher, NULL);
                    } else {
                        if (!dll_of(c.Rip) || c.Rsp & 7) break;
                        c.Rip = *(uint64_t *)(uintptr_t)c.Rsp;               // a leaf function
                        c.Rsp += 8;
                    }
                }
            }
            ResumeThread(threads[i].h);
            note(threads[i].id, at ? (uint32_t)(at - image) : 0, dll);
        }
    }
}

void prof32_start(const char *file, uint64_t after_ms) {
    path = file;
    from_ms = after_ms;
    slots = VirtualAlloc(NULL, SLOTS * sizeof *slots, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    image = (uint64_t)(uintptr_t)GetModuleHandleW(NULL);
    const IMAGE_NT_HEADERS64 *nt = (void *)(uintptr_t)(image + ((IMAGE_DOS_HEADER *)(uintptr_t)image)->e_lfanew);
    code = image + nt->OptionalHeader.BaseOfCode;
    code_end = code + nt->OptionalHeader.SizeOfCode;
    CreateThread(NULL, 0, sampler, NULL, 0, NULL);
}

void prof32_write(void) {
    FILE *f = path ? fopen(path, "w") : NULL;
    if (!f) return;
    fprintf(f, "rounds %llu\n", (unsigned long long)rounds);
    for (int i = 0; i < nthreads; i++) {
        PWSTR name = NULL;
        FILETIME a, b, k, u;
        GetThreadTimes(threads[i].h, &a, &b, &k, &u);
        if (FAILED(GetThreadDescription(threads[i].h, &name))) name = NULL;
        fprintf(f, "thread %lu cpu_ms %llu %ls\n", threads[i].id,
                (unsigned long long)(((ULARGE_INTEGER){.LowPart = k.dwLowDateTime, .HighPart = k.dwHighDateTime}).QuadPart +
                 ((ULARGE_INTEGER){.LowPart = u.dwLowDateTime, .HighPart = u.dwHighDateTime}).QuadPart) / 10000,
                name && *name ? name : L"-");
    }
    for (uint32_t i = 0; i < SLOTS; i++)
        if (slots[i].tid) fprintf(f, "%u %u %x %s\n", slots[i].tid, slots[i].n, slots[i].at, slots[i].dll ? dlls[slots[i].dll - 1].name : "-");
    fclose(f);
}
#else
#include "services32.h"
void prof32_start(const char *file, uint64_t after_ms) {
    (void)file, (void)after_ms;
    rt32_log("--profile is for Windows: use perf");
}
void prof32_write(void) {}
#endif

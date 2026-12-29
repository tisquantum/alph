// Boot harness for the 32-bit modules: maps the linked images at their guest addresses, builds the main thread and runs
// the game's own nn::init::Start natively. One guest thread; the SVCs below are the ones start-up needs, and the first
// other one ends the run with a report. It shows how far lifted code gets without the host half of the runtime.
//
// 32-bit SVC registers are the ones the SDK's own wrappers use: results from R0 up, 64-bit values in pairs.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "layout.h"
#include "runtime32.h"

#define EXPORT_TABLE(name, ...) extern const Rt32Fn name##_fns[]; extern const uint32_t name##_fn_count;
MODULES(EXPORT_TABLE)
#define ROW(name, base, size, text, ro, data, init, fini) \
    {#name, base, size, text, ro, data, init, fini, name##_fns, &name##_fn_count},
const Rt32Module rt32_modules[] = {MODULES(ROW)};
const int rt32_module_count = sizeof rt32_modules / sizeof *rt32_modules;

// Guest address space of this harness. All of it is below 4 GiB, above what Windows places there.
#define TLS_ADDR 0x01800000u
#define STACK_ADDR 0x01C00000u
#define STACK_SIZE 0x00200000u        // main.npdm asks for 1 MiB
#define STACK_REGION 0x40000000u      // where the SDK maps thread stacks
#define STACK_REGION_SIZE 0x20000000u
#define HEAP_ADDR 0x80000000u
#define HEAP_MAX 0x60000000u
#define MAIN_THREAD_HANDLE 0x8001u

static uint32_t *fn_index[8];         // per module: 1 + row of the function starting at text word i
static uint64_t svc_count, heap_size;
static int trace;

// ---- logging
void rt32_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static Cpu32 *crash_cpu;
static const char *dump_dir;          // --dump DIR: module memory at the end of the run, for tests/a32/boot.py

static void report(Cpu32 *c) {
    char b[256];
    if (!c) return;
    for (int i = 0; i < 16; i += 4)
        rt32_log("  r%-2d %08x %08x %08x %08x", i, c->r[i], c->r[i + 1], c->r[i + 2], c->r[i + 3]);
    rt32_log("  lr  %s", rt32_describe(c->r[14], b, sizeof b));
    // No frame pointers to follow in general: list the stack words that are return addresses.
    int shown = 0;
    for (uint32_t a = c->r[13] & ~3u; a < STACK_ADDR + STACK_SIZE && a >= STACK_ADDR && shown < 14; a += 4) {
        uint32_t v = ld_u32(a);
        for (int m = 0; m < rt32_module_count; m++) {
            const Rt32Module *M = &rt32_modules[m];
            if (v % 4 || v - M->base >= M->text_size || v == M->base) continue;
            uint32_t call = ld_u32(v - 4);
            if ((call >> 24 & 15) == 11 || (call & 0x0FFFFFF0) == 0x012FFF30) {
                rt32_log("  sp+%-4x %s", a - c->r[13], rt32_describe(v, b, sizeof b));
                shown++;
            }
        }
    }
    rt32_log("%llu SVCs", (unsigned long long)svc_count);
}

void rt32_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("STOP: ", stderr);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    report(crash_cpu);
    fflush(stderr);
    for (int m = 0; dump_dir && m < rt32_module_count; m++) {
        char path[600];
        snprintf(path, sizeof path, "%s/%s.mem", dump_dir, rt32_modules[m].name);
        FILE *f = fopen(path, "wb");
        if (!f) break;
        fwrite((void *)(uintptr_t)rt32_modules[m].base, 1, rt32_modules[m].size, f);
        fclose(f);
    }
    ExitProcess(3);
}

typedef struct { uint32_t addr; char name[180]; } Sym;
static Sym *syms;
static int nsyms;

static void load_symbols(const char *dir) {
    char path[600], line[1200];
    snprintf(path, sizeof path, "%s/symbols.txt", dir);
    FILE *f = fopen(path, "r");
    if (!f) return;
    syms = malloc(60000 * sizeof *syms);
    while (nsyms < 60000 && fgets(line, sizeof line, f))
        if (sscanf(line, "%x %179s", &syms[nsyms].addr, syms[nsyms].name) == 2) nsyms++;
    fclose(f);
}

const char *rt32_describe(uint32_t addr, char *buf, size_t n) {
    for (int m = 0; m < rt32_module_count; m++) {
        const Rt32Module *M = &rt32_modules[m];
        if (addr - M->base >= M->size) continue;
        int lo = 0, hi = nsyms;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (syms[mid].addr <= addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo && syms[lo - 1].addr >= M->base && addr - syms[lo - 1].addr < 0x4000)
            snprintf(buf, n, "%s+%#x (%s+%#x)", M->name, addr - M->base, syms[lo - 1].name, addr - syms[lo - 1].addr);
        else
            snprintf(buf, n, "%s+%#x", M->name, addr - M->base);
        return buf;
    }
    snprintf(buf, n, "%#x", addr);
    return buf;
}

// ---- dispatch
#define MAX_HOST 1024
static struct { const char *name; Fn32 fn; } host[MAX_HOST];
static uint32_t nhost;

uint32_t rt32_host_function(const char *name, Fn32 fn) {
    if (nhost == MAX_HOST) rt32_fatal("more than %d host functions", MAX_HOST);
    host[nhost].name = name;
    host[nhost].fn = fn;
    return HOST_WINDOW + 4 * nhost++;
}

__attribute__((noinline, cold, noreturn)) static void bad_dispatch(Cpu32 *c) {
    char b[256];
    crash_cpu = c;
    rt32_fatal("jump to %s, which is no known function", rt32_describe(c->r[15], b, sizeof b));
}

void rt32_dispatch(Cpu32 *c) {
    uint32_t pc = c->r[15];
    for (int m = 0; m < rt32_module_count; m++) {
        uint32_t off = pc - rt32_modules[m].base;
        if (off >= rt32_modules[m].text_size) continue;
        uint32_t row = off & 3 ? 0 : fn_index[m][off >> 2];
        if (!row) bad_dispatch(c);
        A32_TAIL rt32_modules[m].fns[row - 1].fn(c);
    }
    uint32_t h = (pc - HOST_WINDOW) >> 2;
    if (h >= nhost || pc & 3) bad_dispatch(c);
    A32_TAIL host[h].fn(c);
}

uint32_t rt32_call(Cpu32 *c, uint32_t addr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    uint32_t lr = c->r[14], sp = c->r[13];
    c->r[0] = a0; c->r[1] = a1; c->r[2] = a2; c->r[3] = a3;
    c->r[14] = HOST_WINDOW - 4;       // never jumped to: a lifted return is a C return
    c->r[15] = addr;
    rt32_dispatch(c);
    if (c->r[13] != sp) rt32_fatal("guest function %#x returned with SP moved by %d", addr, (int)(c->r[13] - sp));
    c->r[14] = lr;
    return c->r[0];
}

// ---- what lifted code calls
void rt32_trap(Cpu32 *c, uint32_t pc, uint32_t word) {
    char b[256];
    crash_cpu = c;
    rt32_fatal("trap at %s: instruction %08x", rt32_describe(pc, b, sizeof b), word);
}

uint64_t rt32_counter(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (uint64_t)((unsigned __int128)t.QuadPart * 19200000 / f.QuadPart);
}

void rt32_fpscr_write(Cpu32 *c, uint32_t v) {
    c->FN = v >> 31; c->FZ = v >> 30 & 1; c->FC = v >> 29 & 1; c->FV = v >> 28 & 1;
    c->fpscr = v & 0x07FFFFFF;
    static const uint32_t rmode[] = {0x0000, 0x4000, 0x2000, 0x6000};   // nearest, up, down, zero
    __builtin_ia32_ldmxcsr(0x1F80 | rmode[v >> 22 & 3] | (v >> 24 & 1 ? 0x8040 : 0));
}

// ---- SVCs
enum { ERR_INVALID_ENUM = 0xF001, ERR_NOT_FOUND = 0xF201 };

static void commit(uint32_t addr, uint64_t size) {
    if (size && !VirtualAlloc((void *)(uintptr_t)addr, size, MEM_COMMIT, PAGE_READWRITE))
        rt32_fatal("cannot commit %#llx bytes at %#x (%lu)", (unsigned long long)size, addr, GetLastError());
}

typedef struct { uint32_t start, end, state, perm; } Region;

static int regions(Region *r) {
    int n = 0;
    for (int m = 0; m < rt32_module_count; m++) {
        const Rt32Module *M = &rt32_modules[m];
        uint32_t text_end = (M->text_size + 0xFFF) & ~0xFFFu;
        r[n++] = (Region){M->base, M->base + text_end, 3, 5};                       // code, r-x
        r[n++] = (Region){M->base + M->rodata, M->base + M->data, 3, 1};            // code, r--
        r[n++] = (Region){M->base + M->data, M->base + M->size, 4, 3};              // module data, rw-
    }
    r[n++] = (Region){TLS_ADDR, TLS_ADDR + 0x1000, 12, 3};
    r[n++] = (Region){STACK_ADDR, STACK_ADDR + STACK_SIZE, 11, 3};
    if (heap_size) r[n++] = (Region){HEAP_ADDR, (uint32_t)(HEAP_ADDR + heap_size), 5, 3};
    return n;
}

static void query_memory(Cpu32 *c) {
    uint32_t out = c->r[0], a = c->r[2];
    Region r[40], hit = {0, 0, 0, 0};
    int n = regions(r);
    uint64_t lo = 0, hi = 1ull << 32;
    for (int i = 0; i < n; i++) {
        if (a >= r[i].start && a < r[i].end) { hit = r[i]; lo = r[i].start; hi = r[i].end; break; }
        if (r[i].end <= a && r[i].end > lo) lo = r[i].end;
        if (r[i].start > a && r[i].start < hi) hi = r[i].start;
    }
    st_u64(out, lo);                  // MemoryInfo: 64-bit base and size, then five words
    st_u64(out + 8, hi - lo);
    st_u32(out + 16, hit.state);
    st_u32(out + 20, 0);
    st_u32(out + 24, hit.perm);
    st_u32(out + 28, 0);
    st_u32(out + 32, 0);
    st_u32(out + 36, 0);
    c->r[0] = 0;
    c->r[1] = 0;
}

static void get_info(Cpu32 *c) {
    uint32_t type = c->r[1];
    uint64_t sub = (uint64_t)c->r[3] << 32 | c->r[0], v = 0;
    switch (type) {
    case 0: v = 7; break;                                  // core mask
    case 1: v = 0xFFFFFFF000000000ull; break;              // priority mask
    case 2: case 3: v = 0; break;                          // this address space has no alias region
    case 4: v = HEAP_ADDR; break;
    case 5: v = HEAP_MAX; break;
    case 6: case 21: v = 0x9C000000ull; break;             // memory of an application
    case 7: case 22: v = 0x06000000ull + heap_size; break;
    case 8: v = 0; break;                                  // no debugger
    case 11: v = 0x9E3779B97F4A7C15ull * (sub + 1); break; // entropy: fixed, so that runs repeat
    case 12: v = 0x00200000; break;
    case 13: v = 0xFFE00000ull; break;
    case 14: v = STACK_REGION; break;
    case 15: v = STACK_REGION_SIZE; break;
    case 16: case 17: v = 0; break;                        // system resource
    case 18: v = 0x0100F4C009322000ull; break;             // program id
    default: c->r[0] = ERR_INVALID_ENUM; c->r[1] = c->r[2] = 0; return;
    }
    c->r[0] = 0;
    c->r[1] = (uint32_t)v;
    c->r[2] = (uint32_t)(v >> 32);
}

void rt32_svc(Cpu32 *c, uint32_t n) {
    char b[256];
    svc_count++;
    if (trace) rt32_log("svc %#x (%x %x %x %x) from %s", n, c->r[0], c->r[1], c->r[2], c->r[3],
                        rt32_describe(c->r[14], b, sizeof b));
    crash_cpu = c;
    switch (n) {
    case 0x01: {                                           // SetHeapSize(r1) -> r1
        uint32_t size = c->r[1];
        if (size > HEAP_MAX) rt32_fatal("SetHeapSize(%#x)", size);
        commit(HEAP_ADDR, size);
        heap_size = size;
        c->r[0] = 0;
        c->r[1] = HEAP_ADDR;
        return;
    }
    case 0x02: case 0x03: c->r[0] = 0; return;             // SetMemoryPermission, SetMemoryAttribute
    case 0x06: query_memory(c); return;
    case 0x0B: c->r[0] = 0; SwitchToThread(); return;      // SleepThread: nobody else to run
    case 0x0C: c->r[0] = 0; c->r[1] = 44; return;          // GetThreadPriority
    case 0x0D: case 0x0F: c->r[0] = 0; return;             // SetThreadPriority, SetThreadCoreMask
    case 0x0E: c->r[0] = 0; c->r[1] = 0; c->r[2] = 7; c->r[3] = 0; return;   // GetThreadCoreMask
    case 0x10: c->r[0] = 0; return;                        // GetCurrentProcessorNumber
    case 0x16: c->r[0] = 0; return;                        // CloseHandle
    case 0x1A:                                             // ArbitrateLock(owner, address, tag)
        if ((ld_u32(c->r[1]) & ~0x40000000u) == c->r[0])
            rt32_fatal("ArbitrateLock: the only thread waits for a mutex that %#x holds", c->r[0]);
        c->r[0] = 0;
        return;
    case 0x1B: st_u32(c->r[0], 0); c->r[0] = 0; return;    // ArbitrateUnlock: no waiter to hand the mutex to
    case 0x1C: rt32_fatal("WaitProcessWideKeyAtomic: the only thread waits for a signal");
    case 0x1D: st_u32(c->r[0], 0); return;                 // SignalProcessWideKey: no waiter, the key reads 0
    case 0x11: case 0x12: c->r[0] = 0; return;             // SignalEvent, ClearEvent
    case 0x45: {                                           // CreateEvent -> r1 writable, r2 readable
        static uint32_t next = 0x9001;
        c->r[0] = 0;
        c->r[1] = next++;
        c->r[2] = next++;
        return;
    }
    case 0x08: {                                           // CreateThread(prio, entry, arg, stack top, core) -> r1
        static uint32_t next = 0xA001;
        rt32_log("boot: CreateThread entry %s, priority %d, core %d", rt32_describe(c->r[1], b, sizeof b), (int)c->r[0],
                 (int)c->r[4]);
        c->r[0] = 0;
        c->r[1] = next++;
        return;
    }
    case 0x09: rt32_fatal("StartThread(%#x): this harness runs one guest thread", c->r[0]);
    case 0x25: c->r[0] = 0; c->r[1] = 1; c->r[2] = 0; return;                // GetThreadId
    case 0x26:                                             // Break(reason, info, size)
        if (c->r[0] >> 31) { c->r[0] = 0; return; }        // a notification
        rt32_fatal("guest called svcBreak(%#x, %#x, %#x)", c->r[0], c->r[1], c->r[2]);
    case 0x27:                                             // OutputDebugString
        rt32_log("guest: %.*s", (int)c->r[1], (const char *)(uintptr_t)c->r[0]);
        c->r[0] = 0;
        return;
    case 0x29: get_info(c); return;
    case 0x1F:
        rt32_fatal("ConnectToNamedPort(\"%.12s\"): the guest reached its first OS service", (const char *)(uintptr_t)c->r[1]);
    default: rt32_fatal("SVC %#x (%x %x %x %x) is not implemented", n, c->r[0], c->r[1], c->r[2], c->r[3]);
    }
}

// ---- start
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *e) {
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW)
        return EXCEPTION_CONTINUE_SEARCH;
    if (code == EXCEPTION_ACCESS_VIOLATION)
        rt32_fatal("access violation, %s %#llx", e->ExceptionRecord->ExceptionInformation[0] ? "write to" : "read of",
                   (unsigned long long)e->ExceptionRecord->ExceptionInformation[1]);
    rt32_fatal("host exception %#lx", code);
}

static void run_inits(Cpu32 *c) {      // rtld's job: DT_INIT of every module runs its static constructors
    for (int m = 0; m < rt32_module_count; m++) {
        uint64_t before = svc_count, t = rt32_counter();
        rt32_call(c, rt32_modules[m].init, 0, 0, 0, 0);
        rt32_log("boot: %s DT_INIT done: %llu SVCs, %.1f ms", rt32_modules[m].name,
                 (unsigned long long)(svc_count - before), (rt32_counter() - t) / 19200.0);
    }
}

static void run_finis(Cpu32 *c) {
    crash_cpu = c;
    rt32_log("boot: finalizers requested");
}

static void map(uint32_t addr, uint64_t size, DWORD type) {
    if (VirtualAlloc((void *)(uintptr_t)addr, size, type, PAGE_READWRITE) != (void *)(uintptr_t)addr)
        rt32_fatal("cannot map %#llx bytes at guest address %#x (error %lu)", (unsigned long long)size, addr, GetLastError());
}

static void load_images(const char *dir) {
    for (int m = 0; m < rt32_module_count; m++) {
        const Rt32Module *M = &rt32_modules[m];
        char path[600];
        snprintf(path, sizeof path, "%s/%s.img", dir, M->name);
        map(M->base, M->size, MEM_RESERVE | MEM_COMMIT);
        FILE *f = fopen(path, "rb");
        if (!f || fread((void *)(uintptr_t)M->base, 1, M->size, f) != M->size) rt32_fatal("cannot read %s", path);
        fclose(f);
        fn_index[m] = calloc(M->text_size / 4 + 1, 4);
        for (uint32_t i = 0; i < *M->fn_count; i++) fn_index[m][(M->fns[i].addr - M->base) >> 2] = i + 1;
        rt32_log("boot: %-8s at %#x, %u functions", M->name, M->base, *M->fn_count);
    }
}

static DWORD WINAPI guest_main(void *arg) {
    static Cpu32 cpu;
    Cpu32 *c = crash_cpu = &cpu;
    (void)arg;
    rt32_fpscr_write(c, 0);
    c->tls_ro = TLS_ADDR;
    c->r[13] = STACK_ADDR + STACK_SIZE;
    uint32_t inits = rt32_host_function("run_inits", run_inits), finis = rt32_host_function("run_finis", run_finis);
    rt32_call(c, SYM_START, MAIN_THREAD_HANDLE, 0, inits, finis);
    rt32_log("boot: nn::init::Start returned");
    return 0;
}

int main(int argc, char **argv) {
    const char *dir = "generated/pikmin3";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--trace")) trace = 1;
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump_dir = argv[++i];
        else dir = argv[i];
    }
    load_symbols(dir);
    load_images(dir);
    map(TLS_ADDR, 0x1000, MEM_RESERVE | MEM_COMMIT);
    map(STACK_ADDR, STACK_SIZE, MEM_RESERVE | MEM_COMMIT);
    map(HEAP_ADDR, HEAP_MAX, MEM_RESERVE);
    AddVectoredExceptionHandler(1, on_fault);
    HANDLE t = CreateThread(NULL, 64u << 20, guest_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    WaitForSingleObject(t, INFINITE);
    return 0;
}

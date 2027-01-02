// Program entry and the glue of the 32-bit runtime: maps the linked images at their guest addresses, binds the host's
// services, runs the game's own nn::init::Start on the main guest thread, dispatches indirect calls and reports how a run
// ended. The kernel is kernel32.c, the services are services32.c and fs32.c.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "cfg.h"
#include "gfx32.h"
#include "layout.h"
#include "services32.h"
#include "start32.h"
#include "undo32.h"
#include "net32.h"
#include "platform/platform.h"
#include "sha256.h"

#define EXPORT_TABLE(name, ...) extern const Rt32Fn name##_fns[]; extern const uint32_t name##_fn_count;
MODULES(EXPORT_TABLE)
#define ROW(name, base, size, text, ro, data, init, fini) \
    {#name, base, size, text, ro, data, init, fini, name##_fns, &name##_fn_count},
const Rt32Module rt32_modules[] = {MODULES(ROW)};
const int rt32_module_count = sizeof rt32_modules / sizeof *rt32_modules;

static Fn32 *fn_at[8];                // per module: the function starting at text word i, NULL for none

// ---- logging
void rt32_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static const char *dump_dir;          // --dump DIR: module memory at the end of the run, for tests/a32/boot.py

// Guest code keeps no frame pointers in general, so this lists the stack words that are return addresses.
void rt32_backtrace(const Cpu32 *c, int max) {
    char b[256];
    uint32_t a = c->r[13] & ~3u;
    for (int n = 0; n < 4096 && max > 0; n++, a += 4) {
        if (!plat_mem_readable(a, 4)) return;
        uint32_t v = ld_u32(a);
        for (int m = 0; m < rt32_module_count; m++) {
            const Rt32Module *M = &rt32_modules[m];
            if (v % 4 || v - M->base >= M->text_size || v == M->base) continue;
            uint32_t call = ld_u32(v - 4);
            if ((call >> 24 & 15) == 11 || (call & 0x0FFFFFF0) == 0x012FFF30) {
                rt32_log("    sp+%-4x %s", a - c->r[13], rt32_describe(v, b, sizeof b));
                max--;
            }
        }
    }
}

static void finish(void) {
    net32_stop();
    fflush(stderr);
    for (int m = 0; dump_dir && m < rt32_module_count; m++) {
        char path[600];
        snprintf(path, sizeof path, "%s/%s.mem", dump_dir, rt32_modules[m].name);
        FILE *f = fopen(path, "wb");
        if (!f) break;
        fwrite((void *)(uintptr_t)rt32_modules[m].base, 1, rt32_modules[m].size, f);
        fclose(f);
    }
    plat_exit(3);
}

void rt32_fatal(const char *fmt, ...) {
    static volatile int32_t ending;
    static char why[1024];
    va_list ap;
    while (plat_xchg32(&ending, 1)) plat_sleep_ms(1000);   // another thread is reporting already
    va_start(ap, fmt);
    vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    rt32_log("STOP: %s", why);
    Cpu32 *c = kern32_cpu();
    if (c) {
        char b[256];
        for (int i = 0; i < 16; i += 4)
            rt32_log("  r%-2d %08x %08x %08x %08x", i, c->r[i], c->r[i + 1], c->r[i + 2], c->r[i + 3]);
        rt32_log("  lr  %s", rt32_describe(c->r[14], b, sizeof b));
        rt32_backtrace(c, 14);
    }
    prof32_write();
    kern32_report();
    nvn32_report();
    rt32_log("%llu frames shown", (unsigned long long)nvn32_presents());
    rt32_log("%llu SVCs", (unsigned long long)kern32_svc_count());
    rt32_log("STOP: %s", why);                  // again: a launcher's crash report has only the end of the log
    finish();
    __builtin_unreachable();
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

uint32_t rt32_symbol(const char *name) {
    for (int i = 0; i < nsyms; i++)
        if (!strcmp(syms[i].name, name)) return syms[i].addr;
    return 0;
}

void rt32_override(const char *symbol, Fn32 fn) {
    uint32_t a = rt32_symbol(symbol);
    for (int m = 0; a && m < rt32_module_count; m++) {
        uint32_t off = a - rt32_modules[m].base;
        if (off >= rt32_modules[m].text_size || !fn_at[m][off >> 2]) continue;
        fn_at[m][off >> 2] = fn;
        return;
    }
    rt32_fatal("no function %s to replace", symbol);
}

__attribute__((noinline, cold, noreturn)) static void bad_dispatch(Cpu32 *c) {
    char b[256];
    rt32_fatal("jump to %s, which is no known function", rt32_describe(c->r[15], b, sizeof b));
}

void rt32_dispatch(Cpu32 *c) {
    if (UNLIKELY(c->preempt)) rt32_preempt(c);
    if (UNLIKELY(--c->turns < 0)) rt32_turn(c);
    uint32_t pc = c->r[15];
    for (int m = 0; m < rt32_module_count; m++) {
        uint32_t off = pc - rt32_modules[m].base;
        if (off >= rt32_modules[m].text_size) continue;
        Fn32 fn = off & 3 ? NULL : fn_at[m][off >> 2];
        if (!fn) bad_dispatch(c);
        A32_TAIL fn(c);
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

// Lockstep: the same for a call that only one of the two machines makes, as the one that shows more frames does. Threads
// take turns after so many calls, so this one must neither count nor be where another thread gets the core: the turn would
// end elsewhere than on the other machine, and where a level loads, with threads at work side by side, the games part.
uint32_t rt32_call_aside(Cpu32 *c, uint32_t addr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    int turns = c->turns, preempt = c->preempt;
    c->turns = INT32_MAX, c->preempt = 0;
    uint32_t r = rt32_call(c, addr, a0, a1, a2, a3);
    c->turns = turns;
    if (preempt) c->preempt = preempt;
    return r;
}

// ---- what lifted code calls
void rt32_trap(Cpu32 *c, uint32_t pc, uint32_t word) {
    char b[256];
    rt32_fatal("trap at %s: instruction %08x", rt32_describe(pc, b, sizeof b), word);
}

uint64_t rt32_counter(void) {
    if (kern32_lockstep && kern32_cpu()) return kern32_read_clock() * 12 / 625;
    static uint64_t hz;
    if (!hz) hz = plat_counter_hz();
    return (uint64_t)((unsigned __int128)plat_counter() * 19200000 / hz);
}

void rt32_fpscr_write(Cpu32 *c, uint32_t v) {
    c->FN = v >> 31; c->FZ = v >> 30 & 1; c->FC = v >> 29 & 1; c->FV = v >> 28 & 1;
    c->fpscr = v & 0x07FFFFFF;
    static const uint32_t rmode[] = {0x0000, 0x4000, 0x2000, 0x6000};   // nearest, up, down, zero
    __builtin_ia32_ldmxcsr(0x1F80 | rmode[v >> 22 & 3] | (v >> 24 & 1 ? 0x8040 : 0));
}

// ---- start
#ifdef _WIN32
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *e) {
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW)
        return EXCEPTION_CONTINUE_SEARCH;
    const void *pc = e->ExceptionRecord->ExceptionAddress;
    HMODULE m = NULL;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, pc, &m))
        GetModuleFileNameA(m, path, sizeof path);
    const char *name = strrchr(path, '\\');
    name = name ? name + 1 : path;
    unsigned long long offset = (unsigned long long)((uintptr_t)pc - (uintptr_t)m);
    if (code == EXCEPTION_ACCESS_VIOLATION)
        rt32_fatal("access violation, %s %#llx at %s+%#llx", e->ExceptionRecord->ExceptionInformation[0] ? "write to" : "read of",
                   (unsigned long long)e->ExceptionRecord->ExceptionInformation[1], name, offset);
    rt32_fatal("host exception %#lx at %s+%#llx", code, name, offset);
}
static void catch_faults(void) { AddVectoredExceptionHandler(1, on_fault); }
#else
static void on_fault(const PlatCrash *e) {
    if (e->access >= 0)
        rt32_fatal("access violation, %s %#llx at %s%s+%#llx", e->access == 1 ? "write to" : "read of", (unsigned long long)e->addr,
                   e->module ? e->module : "", e->module ? "" : "alph", (unsigned long long)e->offset);
    rt32_fatal("%s at %s%s+%#llx", e->what, e->module ? e->module : "", e->module ? "" : "alph", (unsigned long long)e->offset);
}
static void catch_faults(void) { plat_crash_hook(on_fault); }
#endif

static void run_inits(Cpu32 *c) {      // rtld's job: DT_INIT of every module runs its static constructors
    for (int m = 0; m < rt32_module_count; m++) {
        uint64_t before = kern32_svc_count(), t = rt32_counter();
        rt32_call(c, rt32_modules[m].init, 0, 0, 0, 0);
        rt32_log("boot: %s DT_INIT done: %llu SVCs, %.1f ms", rt32_modules[m].name,
                 (unsigned long long)(kern32_svc_count() - before), (rt32_counter() - t) / 19200.0);
    }
}

static void run_finis(Cpu32 *c) {
    (void)c;
    rt32_log("boot: finalizers requested");
}

static void map(uint32_t addr, uint64_t size) {
    if (!plat_mem_reserve(addr, size, 0) || !plat_mem_commit(addr, size))
        rt32_fatal("cannot map %#llx bytes at guest address %#x", (unsigned long long)size, addr);
}

static uint8_t game_id[32];             // of the modules: online both players need the same
static void load_images(const char *dir) {
    for (int m = 0; m < rt32_module_count; m++) {
        const Rt32Module *M = &rt32_modules[m];
        char path[600];
        snprintf(path, sizeof path, "%s/%s.img", dir, M->name);
        map(M->base, M->size);
        FILE *f = fopen(path, "rb");
        if (!f || fread((void *)(uintptr_t)M->base, 1, M->size, f) != M->size) rt32_fatal("cannot read %s", path);
        fclose(f);
        uint8_t both[64];
        memcpy(both, game_id, 32), sha256((void *)(uintptr_t)M->base, M->size, both + 32);
        sha256(both, sizeof both, game_id);
        fn_at[m] = calloc(M->text_size / 4 + 1, sizeof(Fn32));
        for (uint32_t i = 0; i < *M->fn_count; i++) fn_at[m][(M->fns[i].addr - M->base) >> 2] = M->fns[i].fn;
        rt32_log("boot: %-8s at %#x, %u functions", M->name, M->base, *M->fn_count);
    }
}

// --course: a new game starts in another area (mapA to mapE). For tests: the story has not got there.
static void rename_course(const char *to) {
    static const char first[] = "\0mapC";       // the string and the end of the one before it
    const Rt32Module *m = rt32_modules;
    while (strcmp(m->name, "main")) m++;
    char *p = (char *)(uintptr_t)(m->base + m->rodata), *end = (char *)(uintptr_t)(m->base + m->data);
    if (strlen(to) != 4) rt32_fatal("--course %s: a name like mapA", to);
    int n = 0;
    for (; p + sizeof first <= end; p++)
        if (!memcmp(p, first, sizeof first)) memcpy(p + 1, to, 4), n++;
    rt32_log("boot: mapC is %s, in %d places", to, n);
}

// --progress: a new game starts that far in the story (10 at the start, 140 at the end). The game's state is at
// *STATE: the mode at +0x2f0 (0 for the story) and the progress at +0x330.
#define STATE 0x1ea24bc
static int test_progress;

void test32_frame(void) {
    static uint32_t state;
    if (!test_progress) return;
    if (!state) {
        const Rt32Module *m = rt32_modules;
        while (strcmp(m->name, "main")) m++;
        state = m->base + STATE;
    }
    uint32_t game = ld_u32(state);
    if (!game || ld_u32(game + 0x2f0)) return;
    // The game sets the start's progress when a new save is made and again, after a reset, when the prologue ends.
    static uint32_t was, starts;
    uint32_t now = ld_u32(game + 0x330);
    starts += now == 10 && was != 10;
    was = now;
    if (starts < 2 || now != 10) return;
    st_u32(game + 0x330, (uint32_t)test_progress);
    rt32_log("boot: the story's progress is %d", test_progress);
    test_progress = 0;
}

static void guest_main(Cpu32 *c) {
    uint32_t inits = rt32_host_function("run_inits", run_inits), finis = rt32_host_function("run_finis", run_finis);
    rt32_call(c, SYM_START, kern32_main_handle(), 0, inits, finis);
    rt32_log("boot: nn::init::Start returned");
}

// The shaders and pipelines recorded in earlier runs are made ready while the game loads its modules; it waits for them.
static void prewarm(void *arg) {
    (void)arg;
    vk_pipeline_prewarm();
}

static void main_thread(void *arg) {
    (void)arg;
    kern32_run_main(guest_main, STACK_ADDR + STACK_SIZE);
}

int main(int argc, char **argv) {
    const char *dir = "generated/pikmin3", *romfs = NULL, *save = "build/pikmin3/save", *gpu = NULL, *shot = NULL, *course = NULL;
    uint64_t frames = 0, every = 0, from = 0;
    int test = 0, bare = 0, shaders = 0;                     // --bare: no host services, so the run ends at the first one the guest asks for
    uint64_t limit = 0;                                      // ms, 0 for none
    PlatThread *warm = NULL;
    Net32Options net = {0};
    const char *version = "";
    int start = 0;
    static char code[16];
    char area[8] = "";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--trace")) rt32_trace_svc = 1;
        else if (!strcmp(argv[i], "--bare")) bare = kern32_no_services = 1;
        else if (!strcmp(argv[i], "--kernel-test")) test = 1;
        else if (!strcmp(argv[i], "--prepare-shaders")) shaders = 1;
        else if (!strcmp(argv[i], "--warm-shaders")) shaders = 2;
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump_dir = argv[++i];
        else if (!strcmp(argv[i], "--romfs") && i + 1 < argc) romfs = argv[++i];
        else if (!strcmp(argv[i], "--save") && i + 1 < argc) save = argv[++i];
        else if (!strcmp(argv[i], "--course") && i + 1 < argc) course = argv[++i];
        else if (!strcmp(argv[i], "--progress") && i + 1 < argc) test_progress = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--gpu") && i + 1 < argc) gpu = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--every") && i + 1 < argc) every = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--from") && i + 1 < argc) from = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--input") && i + 1 < argc) plat_setenv("TOTK_INPUT_SCRIPT", argv[++i]);
        else if (!strcmp(argv[i], "--interval") && i + 1 < argc) nvn32_interval = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--profile") && i + 1 < argc) prof32_start(argv[++i], 15000);
        else if (!strcmp(argv[i], "--start-screen")) start = 1;
        else if (!strcmp(argv[i], "--alph-version") && i + 1 < argc) version = argv[++i];
        else if (!strcmp(argv[i], "--host-online")) start32_code(code), net.host = 1, net.relay = start32_relay(), net.room = code;
        else if (!strcmp(argv[i], "--join-online") && i + 1 < argc) {
            if (!start32_code_read(argv[++i], code)) notice32_fatal("An invite code has six letters and digits");
            net.relay = start32_relay(), net.room = code;
        } else if (!strcmp(argv[i], "--host")) net.host = 1;
        else if (!strcmp(argv[i], "--join") && i + 1 < argc) net.join = argv[++i];
        else if (!strcmp(argv[i], "--relay") && i + 1 < argc) net.relay = argv[++i];
        else if (!strcmp(argv[i], "--room") && i + 1 < argc) net.room = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) net.port = (uint16_t)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--shot") && i + 1 < argc) shot = argv[++i];
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) limit = 1000 * (uint64_t)atoi(argv[++i]);
        else dir = argv[i];
    }
    if (shaders) {                              // tools/alph_shaders.py
        plat_timer_1ms();
        gfx32_start(NULL);
        settings32_start();                     // a setup leaves an alph.ini to edit before the first start
        return shaders == 1 ? vk_pipeline_prepare_shaders() : vk_pipeline_warm_shaders();
    }
    if (!test && !bare && !romfs) {
        fputs("usage: alph --romfs DIR [--save DIR] [--gpu null] [--frames N [--shot FILE.png [--every M [--from L]]]]\n"
              "            [--input SCRIPT] [--interval N] [--profile FILE] [--seconds N] [--course mapA]\n"
              "            [--progress N] [--trace]\n"
              "            [--start-screen | --host-online | --join-online CODE]\n"
              "            [--host [--port N] | --join ADDRESS | --relay ADDRESS --room NAME [--host]] [--alph-version V]\n"
              "            [--bare] [--kernel-test] [--dump DIR] [generated dir]\n"
              "       alph --prepare-shaders | --warm-shaders\n", stderr);
        return 2;
    }
    plat_timer_1ms();
    undo32_start();
    load_symbols(dir);
    load_images(dir);
    screen32_start(0);
    if (course) snprintf(area, sizeof area, "%s", course);
    map(TLS_ADDR, TLS_REGION_SIZE);
    map(STACK_ADDR, STACK_SIZE);
    if (!plat_mem_reserve(STACK_REGION, STACK_REGION_SIZE, 0) || !plat_mem_reserve(HEAP_ADDR, HEAP_MAX, 1))
        rt32_fatal("the guest's stack or heap addresses are taken");
    catch_faults();
    if (test) return kernel32_test();
    if (!bare) {
        services32_bind();
        devices32_bind();
        input32_bind();
        movie32_bind();
        nvn32_bind();
        gfx32_start(gpu);
        settings32_start();
        const char *wanted = cfg_get("TOTK_START_SCREEN"), *folder = save, *said = NULL;
        if (net.host || net.join || net.relay) {
            if (code[0] && net.host) {
                char line[100];
                snprintf(line, sizeof line, "Your invite code: %s", start32_code_show(code));
                rt32_log("online: %s", line), notice32(line, 0);
            }
            save = sync32_online(&net, game_id, folder, area, &test_progress);
        } else if (start && (!wanted || !*wanted || atoi(wanted))) {
            do {
                if (!start32(&net, version, said)) return 0;
                save = net.relay ? sync32_online(&net, game_id, folder, area, &test_progress) : folder;
                said = net32_trouble();
            } while (!save);
            start32_close();
        }
        sync32_start();
        if (area[0]) rename_course(area);
        screen32_start(1);
        vk_pipeline_async_enable();
        warm = plat_thread_new(prewarm, NULL, "prewarm");
        gfx32_shot(shot, frames, every, from);
        fs32_bind(romfs, save);
    }
    if (warm) plat_thread_join(warm);
    PlatThread *t = plat_thread_new_ex(main_thread, NULL, "main guest thread", 64u << 20);
    if (!t) rt32_fatal("cannot start the main thread");
    if (limit && !plat_thread_join_ns(t, limit * 1000000)) rt32_fatal("the time limit of the run is over");
    if (!limit) plat_thread_join(t);
    return 0;
}

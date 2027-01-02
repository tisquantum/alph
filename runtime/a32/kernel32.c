// The Horizon kernel under a 32-bit guest: threads, virtual cores, synchronisation, memory and the SVC table.
//
// The SDK's nn::os runs as lifted code; this file is only what it asks the kernel for. A guest thread is a host thread
// that runs guest code while it holds one of three virtual cores: the game keeps per-core data without locks and relies
// on priorities, as in runtime/kernel.c. A holder gives its core to a better waiting thread at its next SVC or indirect
// call (Cpu32.preempt). Every wait hangs on one lock, with a condition variable per thread; the best priority wakes
// first, then the longest wait.
//
// SVC registers are those of the SDK's own 32-bit wrappers: results from R0 up, 64-bit values in two registers.
#include <stdlib.h>
#include <string.h>

#include "gfx32.h"
#include "kernel32.h"
#include "undo32.h"

enum { R_BAD_HANDLE = 0xE401, R_TIMEOUT = 0xEA01, R_CANCELLED = 0xEC01, R_INVALID_ENUM = 0xF001, R_BUSY = 0xFA01,
       R_NOT_FOUND = 0xF201 };
#define WAITERS_BIT 0x40000000u
#define H_THREAD_SELF 0xFFFF8000u
#define NCORE 3
#define MAX_OBJ 4096
#define HOST_STACK (64ull << 20)
#define MAX_TLS 256
#define TLS_SIZE 0x200u
_Static_assert(MAX_TLS * TLS_SIZE == TLS_REGION_SIZE, "one slot per thread");

enum { W_NONE, W_LOCK, W_KEY, W_ADDR, W_SYNC, W_SLEEP };
static const char *const wait_name[] = {"runs", "mutex", "condition variable", "address", "handles", "sleep"};

typedef struct Thread Thread;
struct Thread {
    Cpu32 cpu;
    uint32_t handle, entry, arg, sp, tlr;
    uint64_t id, mask, seq;
    int prio, core;               // core: the ideal one
    int held;                     // virtual core held, -1 for none
    int wants_core, started, exited, cancel;
    int spins;                    // lockstep: gave the core up in a loop that waits for another thread
    int amid;                     // lockstep: in line for the core because another took it, not after a wait
    int wait, woke;               // W_*, and whether the wait was ended by someone else
    uint64_t deadline;
    uint64_t end;                    // of a wait for handles, which may take several blocks            // lockstep: when the wait ends by itself, 0 for never
    uint32_t addr, key, tag, result, handles, nhandles;
    PlatCond cv;
    PlatJmp exit_jmp;
    char name[40];
    Thread *next;
};

enum { O_FREE, O_THREAD, O_EVENT, O_IPC };
typedef struct { int type, signaled, writable; Thread *thread; uint32_t peer; int kind; void *ipc; } Object;   // peer: the readable end

static PlatMutex G = PLAT_MUTEX_INIT;
static Object obj[MAX_OBJ];
static Thread *threads, *core_holder[NCORE];
static uint64_t next_seq = 1ull << 40, next_id = 1;
static uint8_t tls_used[MAX_TLS];
static __thread Thread *self;
static uint64_t svc_count;
int rt32_trace_svc, kern32_no_services;

uint64_t kern32_svc_count(void) { return svc_count; }
Cpu32 *kern32_cpu(void) { return self ? &self->cpu : NULL; }

// ---- handles
static uint32_t handle_new(int type) {
    for (uint32_t i = 1; i < MAX_OBJ; i++)
        if (obj[i].type == O_FREE) {
            obj[i] = (Object){.type = type};
            return 0x8000 + i;
        }
    rt32_fatal("more than %d kernel handles", MAX_OBJ);
}

static Object *handle_get(uint32_t h, int type) {
    uint32_t i = h - 0x8000;
    return i < MAX_OBJ && obj[i].type != O_FREE && (!type || obj[i].type == type) ? &obj[i] : NULL;
}

static Thread *thread_of(uint32_t h) {
    if (h == H_THREAD_SELF) return self;
    Object *o = handle_get(h, O_THREAD);
    return o ? o->thread : NULL;
}

// ---- virtual cores (all holding G)
static int better(const Thread *a, const Thread *b) {
    if (a->spins != b->spins) return b->spins;             // only kern32_lockstep has threads that spin
    return a->prio != b->prio && !a->spins ? a->prio < b->prio : a->seq < b->seq;
}

// Lockstep: what the guest computes depends on its input alone, not on the host's scheduler or clock, so that two
// machines can run the same game. One guest thread runs at a time, on core 0 whatever cores it asked for (it still reads
// its ideal core's number). A thread is in line for the core from the moment it is woken, and host work keeps the core.
// Time is virtual: it stands still while a thread can run, and jumps to the next deadline or timer when none can.
// Loops that wait for another thread without the kernel's help say so (rt32_spin) and go behind everyone else.
int kern32_lockstep;
static int undone;                                         // in a frame that is undone: time passes for the threads, not for the timers
#define TIMERS 16
#define TURNS 20000                  // calls by address in a thread's turn
#define TURN_NS 10000                // how long a turn takes in virtual time
typedef struct { uint64_t due, period; void (*fn)(void *); void *arg; } Timer;
static Timer timers[TIMERS];
static uint64_t virtual_ns = 10000000000ull;
static uint64_t first_seq = 1ull << 40;                    // a preempted thread goes before those that waited already
static int spun;                                           // rt32_spin calls since a thread that does not spin ran
static Thread clock_thread = {.prio = 1000, .held = 0};    // holds the core while a timer's function runs
static void wake(Thread *t, uint32_t result);

uint64_t kern32_now_ns(void) { return kern32_lockstep ? __atomic_load_n(&virtual_ns, __ATOMIC_RELAXED) : plat_now_ns(); }

static void line_up(Thread *t, uint64_t seq) {
    t->wants_core = 1;
    t->seq = seq;
    if (core_holder[0] && !t->spins && core_holder[0]->prio > t->prio) core_holder[0]->cpu.preempt = 1;
}

static int time_passes(uint64_t limit) {   // to the next timer or deadline, which happens, if it is not after limit.
    Timer *timer = NULL;                   // Lets G go around a timer's function
    Thread *late = NULL;
    for (Timer *m = timers; m < timers + TIMERS; m++)
        if (m->fn && (!timer || m->due < timer->due)) timer = m;
    for (Thread *t = threads; t; t = t->next)
        if (t->wait != W_NONE && t->deadline && (!late || t->deadline < late->deadline || (t->deadline == late->deadline && t->seq < late->seq)))
            late = t;
    if (undone && (late || limit != UINT64_MAX)) timer = NULL;   // what a timer does cannot be undone
    if (!timer && !late && limit != UINT64_MAX) return 0;
    if (!timer && !late) {
        plat_mutex_unlock(&G);
        rt32_fatal("lockstep: every thread waits for another");
    }
    int timed = timer && (!late || timer->due <= late->deadline);
    uint64_t to = timed ? timer->due : late->deadline;
    if (to > limit) return 0;
    if (to > virtual_ns) __atomic_store_n(&virtual_ns, to, __ATOMIC_RELAXED);
    if (!timed) { wake(late, R_TIMEOUT); return 1; }
    timer->due += timer->period;
    Thread *holder = core_holder[0];
    if (!holder) core_holder[0] = &clock_thread;
    void (*fn)(void *) = timer->fn;
    void *arg = timer->arg;
    plat_mutex_unlock(&G);
    fn(arg);
    plat_mutex_lock(&G);
    core_holder[0] = holder;
    return 1;
}

void kern32_timer(uint64_t period_ns, void (*fn)(void *), void *arg) {
    plat_mutex_lock(&G);
    Timer *m = timers;
    while (m < timers + TIMERS && m->fn) m++;
    if (m == timers + TIMERS) rt32_fatal("more than %d timers", TIMERS);
    *m = (Timer){virtual_ns + period_ns, period_ns, fn, arg};
    plat_mutex_unlock(&G);
}
void kern32_timer_stop(void (*fn)(void *), void *arg) {
    plat_mutex_lock(&G);
    for (Timer *m = timers; m < timers + TIMERS; m++)
        if (m->fn == fn && m->arg == arg) m->fn = NULL;
    plat_mutex_unlock(&G);
}

static Thread *best_for(int c) {
    Thread *best = NULL;
    for (Thread *t = threads; t; t = t->next)
        if (t->wants_core && (kern32_lockstep || t->mask >> c & 1) && (!best || better(t, best))) best = t;
    return best;
}

static void core_to(Thread *best, int c);
static void core_give(int c) {       // core c is free: the best thread that waits for it gets it
    Thread *best = best_for(c);
    core_holder[c] = NULL;
    while (!best && kern32_lockstep) time_passes(UINT64_MAX), best = best_for(c);
    if (best) core_to(best, c);
}

static void core_to(Thread *best, int c) {
    core_holder[c] = best;
    if (!best->spins) spun = 0;
    best->spins = 0;
    best->wants_core = best->amid = 0;
    best->held = c;
    best->cpu.turns = TURNS;
    plat_cond_signal(&best->cv);
}

static void core_put(Thread *t) {
    int c = t->held;
    if (c < 0) return;
    t->held = -1;
    t->cpu.preempt = 0;
    core_give(c);
}

static void core_take_as(Thread *t, uint64_t seq) {
    if (t->held >= 0) return;
    int pick = -1;
    for (int k = 0; k < NCORE && pick < 0; k++) {
        int c = kern32_lockstep ? 0 : (t->core + k) % NCORE;
        if ((kern32_lockstep || t->mask >> c & 1) && !core_holder[c]) pick = c;
    }
    if (pick >= 0) {
        core_holder[pick] = t;
        t->held = pick;
        return;
    }
    if (kern32_lockstep) line_up(t, seq);
    else {
        t->wants_core = 1;
        t->seq = seq;
        Thread *worst = NULL;        // the holder to ask for its core
        for (int c = 0; c < NCORE; c++)
            if (t->mask >> c & 1 && core_holder[c]->prio > t->prio && (!worst || core_holder[c]->prio > worst->prio))
                worst = core_holder[c];
        if (worst) worst->cpu.preempt = 1;
    }
    while (t->held < 0) plat_cond_wait(&t->cv, &G);
}

static void core_take(Thread *t) { core_take_as(t, next_seq++); }

// Hands the core over when a waiting thread is better (or, with equal, as good) and takes one again.
static void core_yield(Thread *t, int equal) {
    t->cpu.preempt = 0;
    for (Thread *o = threads; o; o = o->next)
        if (o->wants_core && !o->spins && t->held >= 0 && (kern32_lockstep || o->mask >> t->held & 1) && o->prio < t->prio + (equal != 0)) {
            t->amid = 1;
            if (kern32_lockstep) line_up(t, --first_seq);  // before the core goes, or time would pass with t ready
            core_put(t);
            if (kern32_lockstep) while (t->held < 0) plat_cond_wait(&t->cv, &G);
            else core_take(t);
            return;
        }
}

void rt32_preempt(Cpu32 *c) {
    Thread *t = self;
    if (!t || c != &t->cpu) return;
    plat_mutex_lock(&G);
    core_yield(t, 0);
    plat_mutex_unlock(&G);
}

// Lockstep: one pass of a loop that waits for another thread, or a yield. Everyone else goes first; when all the threads
// that can run are such loops and none gets on, time has to pass.
static void spin(Thread *t) {
    int others = 0;
    for (Thread *o = threads; o; o = o->next) others += o->wants_core;
    if (++spun > 4 * others + 2) time_passes(UINT64_MAX), spun = 0;
    t->spins = 1;
    line_up(t, next_seq++);
    core_put(t);
    while (t->held < 0) plat_cond_wait(&t->cv, &G);
}
void rt32_spin(Cpu32 *c) {
    Thread *t = self;
    if (!t || c != &t->cpu) return;
    plat_mutex_lock(&G);
    spin(t);
    plat_mutex_unlock(&G);
}

// Lockstep: the end of a turn. A thread may wait for others in a loop that rt32_spin does not know, or for the time, so
// the turn goes to a thread that the console would run beside this one: of those of another core the one in line the
// longest, whatever its priority, or a loop that keeps waking better threads would starve the one it waits for. A thread
// never goes before a better one of its own core that was interrupted in the middle of its work, which the game may rely
// on; one that has just been woken may as well have been woken a moment later.
static int held_back(const Thread *o) {
    for (const Thread *b = threads; b; b = b->next)
        if (b->wants_core && b->amid && b->core == o->core && b->prio < o->prio) return 1;
    return 0;
}
void rt32_turn(Cpu32 *c) {
    Thread *t = self, *o, *best = NULL;
    if (!kern32_lockstep || !t || c != &t->cpu) { c->turns = INT32_MAX; return; }
    c->turns = TURNS;
    sync32_turn(c, (uint32_t)t->id);
    plat_mutex_lock(&G);
    __atomic_add_fetch(&virtual_ns, TURN_NS, __ATOMIC_RELAXED);
    while (time_passes(virtual_ns)) {}
    for (o = threads; o; o = o->next)
        if (o->wants_core && o->core != t->core && (!best || o->seq < best->seq) && !held_back(o)) best = o;
    if (best) {
        t->amid = 1;
        t->wants_core = 1;
        t->seq = next_seq++;
        t->held = -1;
        c->preempt = 0;
        core_to(best, 0);
        while (t->held < 0) plat_cond_wait(&t->cv, &G);
    }
    plat_mutex_unlock(&G);
}

void kern32_away(void) {             // host work that may block runs without a core, as an IPC request does
    if (!self || kern32_lockstep) return;
    plat_mutex_lock(&G);
    core_put(self);
    plat_mutex_unlock(&G);
}

void kern32_back(void) {
    if (!self || kern32_lockstep) return;
    plat_mutex_lock(&G);
    core_take(self);
    plat_mutex_unlock(&G);
}

// ---- waiting (holding G)
static uint32_t block(Thread *t, int kind, int64_t ns) {   // ns < 0: for ever
    if (kern32_lockstep) {
        t->wait = kind;
        t->woke = 0;
        t->seq = next_seq++;
        t->deadline = ns >= 0 ? virtual_ns + (uint64_t)ns : 0;
        core_put(t);
        while (t->held < 0) plat_cond_wait(&t->cv, &G);
        return t->result;
    }
    uint64_t end = ns >= 0 ? plat_now_ns() + (uint64_t)ns : 0;
    t->wait = kind;
    t->woke = 0;
    t->result = R_TIMEOUT;
    t->seq = next_seq++;
    core_put(t);
    while (!t->woke) {
        if (ns < 0) {
            plat_cond_wait(&t->cv, &G);
            continue;
        }
        uint64_t now = plat_now_ns();
        if (now >= end) break;
        plat_cond_wait_ns(&t->cv, &G, end - now);
    }
    t->wait = W_NONE;
    core_take(t);
    return t->result;
}

static void wake(Thread *t, uint32_t result) {
    t->woke = 1;
    t->wait = W_NONE;
    t->result = result;
    t->deadline = 0;
    if (kern32_lockstep) line_up(t, next_seq++);
    else plat_cond_signal(&t->cv);
}

static Thread *best_waiter(int kind, uint32_t a) {
    Thread *best = NULL;
    for (Thread *t = threads; t; t = t->next)
        if (t->wait == kind && !t->woke && (kind == W_KEY ? t->key : t->addr) == a && (!best || better(t, best))) best = t;
    return best;
}

static void mutex_release(uint32_t addr) {                 // to the best waiter, or free
    Thread *t = best_waiter(W_LOCK, addr);
    if (!t) {
        __atomic_store_n((uint32_t *)undo32_at(addr, 4), 0, __ATOMIC_SEQ_CST);
        return;
    }
    wake(t, 0);
    __atomic_store_n((uint32_t *)undo32_at(addr, 4), t->tag | (best_waiter(W_LOCK, addr) ? WAITERS_BIT : 0), __ATOMIC_SEQ_CST);
}

// A thread signalled out of a condition variable needs its mutex: it gets it now or becomes a waiter of it.
static void key_wake(Thread *t) {
    uint32_t *m = undo32_at(t->addr, 4), old = 0;
    while (!__atomic_compare_exchange_n(m, &old, old ? old | WAITERS_BIT : t->tag, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {}
    if (old) t->wait = W_LOCK;
    else wake(t, 0);
}

static int signaled(uint32_t h) {     // -1: no such object
    Object *o = handle_get(h, 0);
    return !o ? -1 : o->type == O_THREAD ? o->thread->exited : o->signaled;
}

static int sync_ready(Thread *t) {    // index of the first signaled handle, -1 for none, -2 for a bad one
    for (uint32_t i = 0; i < t->nhandles; i++) {
        int s = signaled(ld_u32(t->handles + 4 * i));
        if (s) return s < 0 ? -2 : (int)i;
    }
    return -1;
}

static void sync_wake(void) {
    for (Thread *t = threads; t; t = t->next)
        if (t->wait == W_SYNC && !t->woke && sync_ready(t) != -1) wake(t, 0);
}

static void event_signal(Object *o) {
    Object *r = o->writable ? handle_get(o->peer, O_EVENT) : o;
    if (!r) return;
    r->signaled = 1;
    sync_wake();
}

void kern32_event_new(uint32_t *writable, uint32_t *readable) {
    plat_mutex_lock(&G);
    *writable = handle_new(O_EVENT);
    *readable = handle_new(O_EVENT);
    Object *w = handle_get(*writable, O_EVENT);
    w->writable = 1;
    w->peer = *readable;
    plat_mutex_unlock(&G);
}

void kern32_event_signal(uint32_t h) {
    plat_mutex_lock(&G);
    Object *o = handle_get(h, O_EVENT);
    if (o) event_signal(o);
    plat_mutex_unlock(&G);
}

uint32_t kern32_event_readable(uint32_t h) {
    plat_mutex_lock(&G);
    Object *o = handle_get(h, O_EVENT);
    uint32_t r = o ? o->peer : 0;
    plat_mutex_unlock(&G);
    return r;
}

// ---- objects of ipc.c
uint32_t kern32_object_new(int kind, void *object) {
    plat_mutex_lock(&G);
    uint32_t h = handle_new(O_IPC);
    handle_get(h, O_IPC)->kind = kind;
    handle_get(h, O_IPC)->ipc = object;
    plat_mutex_unlock(&G);
    return h;
}

void *kern32_object_get(uint32_t h, int kind) {
    plat_mutex_lock(&G);
    Object *o = handle_get(h, O_IPC);
    void *object = o && o->kind == kind ? o->ipc : NULL;
    plat_mutex_unlock(&G);
    return object;
}

static uint32_t close_handle(uint32_t h) {                 // not holding G: an IPC object's end may call the kernel
    plat_mutex_lock(&G);
    Object *o = handle_get(h, 0), was = o ? *o : (Object){0};
    if (o) o->type = O_FREE;
    plat_mutex_unlock(&G);
    if (was.type == O_IPC) ipc_handle_closed(was.kind, was.ipc);
    return o ? 0 : R_BAD_HANDLE;
}
void kern32_close(uint32_t h) { close_handle(h); }

// ---- threads
static Thread *thread_new(uint32_t entry, uint32_t arg, uint32_t sp, int prio, int core) {
    Thread *t = plat_aligned_alloc(sizeof *t, 64);
    if (!t) rt32_fatal("out of memory for a thread");
    memset(t, 0, sizeof *t);
    int slot = 0;
    while (slot < MAX_TLS && tls_used[slot]) slot++;
    if (slot == MAX_TLS) rt32_fatal("more than %d guest threads", MAX_TLS);
    tls_used[slot] = 1;
    t->tlr = TLS_ADDR + TLS_SIZE * (uint32_t)slot;
    memset((void *)(uintptr_t)t->tlr, 0, TLS_SIZE);
    if (core == -2) core = 0;                               // the process's default core
    t->prio = prio;
    t->core = core < 0 ? 0 : core;
    t->mask = core < 0 ? 7 : 1ull << core;
    t->held = -1;
    t->entry = entry;
    t->arg = arg;
    t->sp = sp;
    t->id = next_id++;
    t->cpu.tls_ro = t->tlr;
    t->cpu.thread = t;
    plat_cond_init(&t->cv);
    t->handle = handle_new(O_THREAD);
    handle_get(t->handle, O_THREAD)->thread = t;
    t->next = threads;
    threads = t;
    return t;
}

static void thread_run(void *arg) {
    Thread *t = self = arg;
    plat_mutex_lock(&G);
    if (kern32_lockstep) while (t->held < 0) plat_cond_wait(&t->cv, &G);   // in line since thread_start
    else core_take(t);
    plat_mutex_unlock(&G);
    rt32_fpscr_write(&t->cpu, 0);
    t->cpu.r[13] = t->sp;
    if (!plat_jmp_save(&t->exit_jmp)) rt32_call(&t->cpu, t->entry, t->arg, 0, 0, 0);
    plat_mutex_lock(&G);
    t->exited = 1;
    tls_used[(t->tlr - TLS_ADDR) / TLS_SIZE] = 0;
    if (kern32_lockstep) sync_wake();
    core_put(t);
    if (!kern32_lockstep) sync_wake();
    plat_mutex_unlock(&G);
}

static uint32_t thread_start(Thread *t) {                   // holding G
    if (t->started) return R_BUSY;
    t->started = 1;
    if (kern32_lockstep) line_up(t, next_seq++);
    if (!plat_thread_spawn(thread_run, t, "guest", HOST_STACK)) rt32_fatal("cannot start a host thread");
    return 0;
}

void kern32_run_main(void (*fn)(Cpu32 *c), uint32_t sp) {
    plat_mutex_lock(&G);
    Thread *t = self = thread_new(0, 0, sp, 44, 0);          // main.npdm: priority 44, core 0
    t->started = 1;
    snprintf(t->name, sizeof t->name, "main");
    core_take(t);
    plat_mutex_unlock(&G);
    rt32_fpscr_write(&t->cpu, 0);
    t->cpu.r[13] = sp;
    if (!plat_jmp_save(&t->exit_jmp)) fn(&t->cpu);
}

uint32_t kern32_main_handle(void) { return 0x8001; }

void kern32_sleep_until(uint64_t ns) {                       // of kern32_now_ns; lockstep only, on a guest thread
    plat_mutex_lock(&G);
    if (ns > virtual_ns) block(self, W_SLEEP, (int64_t)(ns - virtual_ns));
    plat_mutex_unlock(&G);
}
void kern32_start_clock(uint64_t ns) { virtual_ns += ns; }
uint64_t kern32_read_clock(void) {                         // lockstep: reading it takes time, or a loop could wait for ever
    return __atomic_add_fetch(&virtual_ns, 500, __ATOMIC_RELAXED);
}

void kern32_name_thread(uint32_t handle, const char *name) {
    plat_mutex_lock(&G);
    Thread *t = thread_of(handle);
    if (t) snprintf(t->name, sizeof t->name, "%s", name);
    plat_mutex_unlock(&G);
}

void kern32_report(void) {            // every thread: what it waits for and where. Reads without G: for the end of a run
    char b[256];
    for (Thread *t = threads; t; t = t->next) {
        if (!t->started || t->exited) continue;
        rt32_log("thread %llu \"%s\" priority %d, core %d: %s%s", (unsigned long long)t->id, t->name, t->prio, t->held,
                 wait_name[t->wait], t->wants_core ? ", wants a core" : "");
        if (t->wait == W_LOCK) rt32_log("  owner %#x", ld_u32(t->addr) & ~WAITERS_BIT);
        rt32_log("  handle %#x, lr %s", t->handle, rt32_describe(t->cpu.r[14], b, sizeof b));
        rt32_backtrace(&t->cpu, 10);
    }
}

// ---- memory
typedef struct { uint32_t start, end, state, perm; } Region;
static uint64_t heap_size;
uint64_t kern32_heap_size(void) { return heap_size; }
static struct { uint32_t dst, src, size; } maps[256];
static int nmaps;

static int regions(Region *r) {
    int n = 0;
    for (int m = 0; m < rt32_module_count; m++) {
        const Rt32Module *M = &rt32_modules[m];
        r[n++] = (Region){M->base, M->base + ((M->text_size + 0xFFF) & ~0xFFFu), 3, 5};    // code, r-x
        r[n++] = (Region){M->base + M->rodata, M->base + M->data, 3, 1};                   // code, r--
        r[n++] = (Region){M->base + M->data, M->base + M->size, 4, 3};                     // module data, rw-
    }
    r[n++] = (Region){TLS_ADDR, TLS_ADDR + TLS_REGION_SIZE, 12, 3};
    r[n++] = (Region){STACK_ADDR, STACK_ADDR + STACK_SIZE, 11, 3};
    for (int i = 0; i < nmaps; i++) r[n++] = (Region){maps[i].dst, maps[i].dst + maps[i].size, 11, 3};
    if (heap_size) r[n++] = (Region){HEAP_ADDR, (uint32_t)(HEAP_ADDR + heap_size), 5, 3};
    return n;
}

static void query_memory(Cpu32 *c) {
    uint32_t out = c->r[0], a = c->r[2];
    Region r[300], hit = {0, 0, 0, 0};
    int n = regions(r);
    uint64_t lo = 0, hi = 1ull << 32;
    for (int i = 0; i < n; i++) {
        if (a >= r[i].start && a < r[i].end) { hit = r[i]; lo = r[i].start; hi = r[i].end; break; }
        if (r[i].end <= a && r[i].end > lo) lo = r[i].end;
        if (r[i].start > a && r[i].start < hi) hi = r[i].start;
    }
    st_u64(out, lo);                  // MemoryInfo: 64-bit base and size, then state, attribute, permission, counts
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

static uint32_t map_memory(uint32_t dst, uint32_t src, uint32_t size) {   // a second view: the guest uses only dst
    if (dst < STACK_REGION || (uint64_t)dst + size > STACK_REGION + (uint64_t)STACK_REGION_SIZE)
        rt32_fatal("MapMemory(%#x, %#x, %#x) outside the stack region", dst, src, size);
    if (nmaps == 256) rt32_fatal("more than 256 mapped stacks");
    if (!plat_mem_commit(dst, size)) rt32_fatal("cannot commit a stack of %#x bytes at %#x", size, dst);
    memcpy((void *)(uintptr_t)dst, (void *)(uintptr_t)src, size);
    maps[nmaps].dst = dst; maps[nmaps].src = src; maps[nmaps++].size = size;
    return 0;
}

static uint32_t unmap_memory(uint32_t dst, uint32_t src, uint32_t size) {
    for (int i = 0; i < nmaps; i++)
        if (maps[i].dst == dst && maps[i].src == src && maps[i].size == size) {
            memcpy((void *)(uintptr_t)src, (void *)(uintptr_t)dst, size);
            plat_mem_decommit(dst, size);
            undo32_gone(dst, size);
            maps[i] = maps[--nmaps];
            return 0;
        }
    return 0xD401;                    // not mapped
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
    case 6: case 21: v = MEMORY_TOTAL; break;
    case 7: case 22: v = MEMORY_FIXED + heap_size; break;
    case 8: v = 0; break;                                  // no debugger
    case 11: v = 0x9E3779B97F4A7C15ull * (sub + 1); break; // entropy: fixed, so that runs repeat
    case 12: v = 0x00200000; break;
    case 13: v = 0xFFE00000ull; break;
    case 14: v = STACK_REGION; break;
    case 15: v = STACK_REGION_SIZE; break;
    case 16: case 17: v = 0; break;                        // no system resource
    case 18: v = 0x0100F4C009322000ull; break;             // program id
    default: c->r[0] = R_INVALID_ENUM; c->r[1] = c->r[2] = 0; return;
    }
    c->r[0] = 0;
    c->r[1] = (uint32_t)v;
    c->r[2] = (uint32_t)(v >> 32);
}

// ---- the SVC table
static int64_t ns_of(uint32_t lo, uint32_t hi) { return (int64_t)((uint64_t)hi << 32 | lo); }

static void wait_sync(Thread *t, Cpu32 *c) {   // (r1 handles, r2 count, r0:r3 timeout) -> r1 index
    int64_t ns = ns_of(c->r[0], c->r[3]);
    t->handles = c->r[1];
    t->nhandles = c->r[2];
    t->end = ns >= 0 ? kern32_now_ns() + (uint64_t)ns : UINT64_MAX;   // in the thread, where a frame's undo puts it back
    c->r[1] = 0xFFFFFFFF;
    for (;;) {
        if (t->cancel) { t->cancel = 0; c->r[0] = R_CANCELLED; return; }
        int i = sync_ready(t);
        if (i >= 0) { c->r[0] = 0; c->r[1] = (uint32_t)i; return; }
        if (i == -2) { c->r[0] = R_BAD_HANDLE; return; }
        uint64_t now = kern32_now_ns();
        if (now >= t->end) { c->r[0] = R_TIMEOUT; return; }
        c->r[0] = block(t, W_SYNC, t->end == UINT64_MAX ? -1 : (int64_t)(t->end - now));   // looked at again: another may have reset it
    }
}

static uint32_t wait_address(Thread *t, Cpu32 *c) {        // (address, type, value, r3:r4 timeout)
    uint32_t a = c->r[0], type = c->r[1], v = c->r[2];
    int64_t ns = ns_of(c->r[3], c->r[4]);
    int32_t *p = undo32_at(a, 4), now = __atomic_load_n(p, __ATOMIC_SEQ_CST);
    if (type > 2) return R_INVALID_ENUM;
    if (type < 2) {                                        // wait if less than, with 1 decrementing it
        for (;;) {
            if (now >= (int32_t)v) return R_BUSY;
            if (!type || __atomic_compare_exchange_n(p, &now, now - 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) break;
        }
    } else if (now != (int32_t)v) return R_BUSY;
    if (!ns) return R_TIMEOUT;
    t->addr = a;
    return block(t, W_ADDR, ns);
}

static uint32_t signal_address(uint32_t a, uint32_t type, int32_t v, int32_t count) {
    int32_t *p = undo32_at(a, 4), want = v;
    if (type > 2) return R_INVALID_ENUM;
    if (type) {
        int32_t to = v + 1;
        if (type == 2) {                                   // the new value tells how many still wait
            int n = 0;
            for (Thread *t = threads; t; t = t->next) n += t->wait == W_ADDR && !t->woke && t->addr == a;
            to = !n ? v + 1 : count <= 0 || n <= count ? v - 1 : v;
        }
        if (!__atomic_compare_exchange_n(p, &want, to, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return R_BUSY;
    }
    for (int k = 0; count <= 0 || k < count; k++) {
        Thread *t = best_waiter(W_ADDR, a);
        if (!t) break;
        wake(t, 0);
    }
    return 0;
}

static void svc_locked(Thread *t, Cpu32 *c, uint32_t n) {
    uint32_t *r = c->r;
    Thread *o;
    Object *e;
    switch (n) {
    case 0x01:                                             // SetHeapSize(r1) -> r1
        if (r[1] > HEAP_MAX) rt32_fatal("SetHeapSize(%#x)", r[1]);
        if (r[1] > heap_size && !plat_mem_commit(HEAP_ADDR + (uint32_t)heap_size, r[1] - heap_size))
            rt32_fatal("cannot commit a heap of %#x bytes", r[1]);
        if (r[1] < heap_size) plat_mem_decommit(HEAP_ADDR + r[1], heap_size - r[1]);
        heap_size = r[1];
        r[0] = 0;
        r[1] = HEAP_ADDR;
        return;
    case 0x02: case 0x03: r[0] = 0; return;                // SetMemoryPermission, SetMemoryAttribute
    case 0x04: r[0] = map_memory(r[0], r[1], r[2]); return;
    case 0x05: r[0] = unmap_memory(r[0], r[1], r[2]); return;
    case 0x06: query_memory(c); return;
    case 0x08:                                             // CreateThread(r1 entry, r2 arg, r3 stack top, r0 prio, r4 core)
        o = thread_new(r[1], r[2], r[3], (int)r[0], (int)r[4]);
        r[0] = 0;
        r[1] = o->handle;
        return;
    case 0x09: o = thread_of(r[0]); r[0] = o ? thread_start(o) : R_BAD_HANDLE; return;
    case 0x0B: {                                           // SleepThread; 0, -1 and -2 yield
        int64_t ns = ns_of(r[0], r[1]);
        r[0] = 0;
        if (ns > 0) block(t, W_SLEEP, ns);
        else if (kern32_lockstep) spin(t);
        else core_yield(t, 1);
        return;
    }
    case 0x0C: o = thread_of(r[1]); r[0] = o ? 0 : R_BAD_HANDLE; r[1] = o ? (uint32_t)o->prio : 0; return;
    case 0x0D:
        o = thread_of(r[0]);
        if (o) {
            o->prio = (int)r[1];
            if (o->held >= 0) o->cpu.preempt = 1;          // it may no longer be the best for its core
        }
        r[0] = o ? 0 : R_BAD_HANDLE;
        return;
    case 0x0E:                                             // GetThreadCoreMask(r2) -> r1 core, r2:r3 mask
        o = thread_of(r[2]);
        r[0] = o ? 0 : R_BAD_HANDLE;
        r[1] = o ? (uint32_t)o->core : 0;
        r[2] = o ? (uint32_t)o->mask : 0;
        r[3] = 0;
        return;
    case 0x0F: {                                           // SetThreadCoreMask(handle, core, r2:r3 mask)
        o = thread_of(r[0]);
        int core = (int)r[1];
        uint32_t mask = r[2] & 7;
        if (core == -2) { core = 0; mask = 1; }
        if (o) {
            if (core >= 0) o->core = core;
            if (core != -3 || mask) o->mask = mask ? mask : 1ull << o->core;
            if (!(o->mask >> o->core & 1)) o->core = __builtin_ctzll(o->mask);
            if (!kern32_lockstep && o == t && t->held >= 0 && !(t->mask >> t->held & 1)) { core_put(t); core_take(t); }
        }
        r[0] = o ? 0 : R_BAD_HANDLE;
        return;
    }
    case 0x10: r[0] = (uint32_t)(kern32_lockstep ? t->core : t->held); return;   // GetCurrentProcessorNumber
    case 0x11: case 0x12: case 0x17:                       // SignalEvent, ClearEvent, ResetSignal
        e = handle_get(r[0], O_EVENT);
        if (n == 0x17 && !e && handle_get(r[0], O_THREAD)) { r[0] = R_BUSY; return; }
        if (!e) { r[0] = R_BAD_HANDLE; return; }
        r[0] = 0;
        if (n == 0x11) { event_signal(e); return; }
        if (e->writable) e = handle_get(e->peer, O_EVENT);
        if (e && n == 0x17 && !e->signaled) r[0] = R_BUSY;
        if (e) e->signaled = 0;
        return;
    case 0x18: wait_sync(t, c); return;
    case 0x19:                                             // CancelSynchronization
        o = thread_of(r[0]);
        r[0] = o ? 0 : R_BAD_HANDLE;
        if (o) o->cancel = 1;                              // wait_sync takes it, now or at the thread's next wait
        if (o && o->wait == W_SYNC && !o->woke) wake(o, R_CANCELLED);
        return;
    case 0x1A: {                                           // ArbitrateLock(owner, address, tag)
        uint32_t now = __atomic_load_n((uint32_t *)(uintptr_t)r[1], __ATOMIC_SEQ_CST);
        if (now != (r[0] | WAITERS_BIT)) { r[0] = 0; return; }
        t->addr = r[1];
        t->tag = r[2];
        r[0] = block(t, W_LOCK, -1);
        return;
    }
    case 0x1B: mutex_release(r[0]); r[0] = 0; return;
    case 0x1C: {                                           // WaitProcessWideKeyAtomic(mutex, key, tag, r3:r4 timeout)
        int64_t ns = ns_of(r[3], r[4]);
        t->addr = r[0];
        t->key = r[1];
        t->tag = r[2];
        __atomic_store_n((uint32_t *)undo32_at(r[1], 4), 1, __ATOMIC_SEQ_CST);
        mutex_release(r[0]);
        r[0] = ns ? block(t, W_KEY, ns) : R_TIMEOUT;
        // After a signal the variable may be gone already; the signaller has cleared the key.
        if (r[0] == R_TIMEOUT && !best_waiter(W_KEY, t->key)) __atomic_store_n((uint32_t *)undo32_at(t->key, 4), 0, __ATOMIC_SEQ_CST);
        return;
    }
    case 0x1D: {                                           // SignalProcessWideKey(key, count)
        uint32_t key = r[0];
        int32_t count = (int32_t)r[1];
        for (int k = 0; count <= 0 || k < count; k++) {
            o = best_waiter(W_KEY, key);
            if (!o) break;
            key_wake(o);
        }
        if (!best_waiter(W_KEY, key)) __atomic_store_n((uint32_t *)undo32_at(key, 4), 0, __ATOMIC_SEQ_CST);
        r[0] = 0;
        return;
    }
    case 0x25:                                             // GetThreadId(r1) -> r1:r2
        o = thread_of(r[1]);
        r[0] = o ? 0 : R_BAD_HANDLE;
        r[1] = o ? (uint32_t)o->id : 0;
        r[2] = 0;
        return;
    case 0x29: get_info(c); return;
    case 0x5D: case 0x5E: case 0x5F: r[0] = 0; return;     // Invalidate, Store, FlushProcessDataCache: one memory here
    case 0x34: r[0] = wait_address(t, c); return;
    case 0x35: r[0] = signal_address(r[0], r[1], (int32_t)r[2], (int32_t)r[3]); return;
    default: rt32_fatal("SVC %#x (%x %x %x %x) is not implemented", n, r[0], r[1], r[2], r[3]);
    }
}

void rt32_svc(Cpu32 *c, uint32_t n) {
    char b[256];
    Thread *t = self;
    __atomic_fetch_add(&svc_count, 1, __ATOMIC_RELAXED);
    if (rt32_trace_svc) rt32_log("svc %#x (%x %x %x %x) from %s", n, c->r[0], c->r[1], c->r[2], c->r[3],
                                 rt32_describe(c->r[14], b, sizeof b));
    switch (n) {                                           // these need no lock, or must not hold it
    case 0x07: rt32_fatal("the guest exited (ExitProcess)");
    case 0x0A: plat_jmp_go(&t->exit_jmp);                  // ExitThread
    case 0x16: c->r[0] = close_handle(c->r[0]); return;
    case 0x15: case 0x1F: case 0x21: case 0x22:            // CreateTransferMemory, ConnectToNamedPort, SendSyncRequest
        if (n == 0x1F && kern32_no_services)
            rt32_fatal("ConnectToNamedPort(\"%.12s\"): the guest asked for an OS service", (const char *)(uintptr_t)c->r[1]);
        ipc32_svc(c->r, n, c->tls_ro);
        return;
    case 0x26:                                             // Break(reason, info, size); bit 31: only a notification
        if (c->r[0] >> 31) { c->r[0] = 0; return; }
        rt32_fatal("guest called svcBreak(%#x, %#x, %#x)", c->r[0], c->r[1], c->r[2]);
    case 0x27:
        rt32_log("guest: %.*s", (int)c->r[1], (const char *)(uintptr_t)c->r[0]);
        c->r[0] = 0;
        return;
    case 0x45: {                                           // CreateEvent -> r1 writable, r2 readable
        uint32_t w, r;
        kern32_event_new(&w, &r);
        c->r[0] = 0; c->r[1] = w; c->r[2] = r;
        return;
    }
    }
    plat_mutex_lock(&G);
    svc_locked(t, c, n);
    if (c->preempt) core_yield(t, 0);
    plat_mutex_unlock(&G);
}

// ---- frames that are undone (undo32.c): the threads and what the kernel knows. Called by the game's main thread at the
// start of a frame, where all the others wait, and again at the start of a later one, where they wait in the same places.
// A thread's host stack is then as it was too, so its registers are all there is to put back.
static struct {
    struct { Thread *t; Thread was; } thread[MAX_TLS];
    int threads, spun;
    Object obj[MAX_OBJ];
    Timer timers[TIMERS];
    uint64_t first_seq, next_seq, next_id, virtual_ns;
} mark;
int kern32_mark(void) {              // 0: a thread is at work, as when a level loads
    int ok = 1;
    plat_mutex_lock(&G);
    mark.threads = 0;
    for (Thread *t = threads; t && ok; t = t->next) {
        if (t != self && t->started && !t->exited && (t->wait == W_NONE || t->wants_core)) ok = 0;
        else if (mark.threads == MAX_TLS) ok = 0;
        else mark.thread[mark.threads].t = t, mark.thread[mark.threads++].was = *t;
    }
    if (ok) {
        memcpy(mark.obj, obj, sizeof obj);
        memcpy(mark.timers, timers, sizeof timers);
        mark.spun = spun, mark.first_seq = first_seq, mark.next_seq = next_seq, mark.next_id = next_id;
        mark.virtual_ns = virtual_ns;
        undone = 1;
    }
    plat_mutex_unlock(&G);
    return ok;
}

void kern32_settle(void) {           // the other threads go on until all of them wait
    Thread *t = self;
    plat_mutex_lock(&G);
    for (;;) {
        int others = 0;
        for (Thread *o = threads; o; o = o->next) others += o->wants_core;
        if (!others) break;
        t->spins = 1;
        line_up(t, next_seq++);
        core_put(t);
        while (t->held < 0) plat_cond_wait(&t->cv, &G);
    }
    plat_mutex_unlock(&G);
}

static int same_place(const Thread *t, const Thread *was) {
    const uint32_t *r = t->cpu.r, *w = was->cpu.r;
    return t->started == was->started && t->exited == was->exited && t->wait == was->wait && t->held == was->held &&
           t->wants_core == was->wants_core && r[13] == w[13] &&
           (t == self || (r[14] == w[14] && r[15] == w[15] && t->addr == was->addr && t->key == was->key));
}
int kern32_undo(void) {              // 0: a thread or a handle is not where it was, and nothing is changed
    int ok = 1, n = 0;
    plat_mutex_lock(&G);
    undone = 0;
    for (Thread *t = threads; t && ok; t = t->next, n++) ok = n < mark.threads && mark.thread[n].t == t && same_place(t, &mark.thread[n].was);
    ok = ok && n == mark.threads;
    for (int i = 0; i < MAX_OBJ && ok; i++) ok = obj[i].type == mark.obj[i].type;
    for (n = 0; ok && n < mark.threads; n++) {
        Thread *t = mark.thread[n].t;
        const Thread *w = &mark.thread[n].was;
        t->cpu = w->cpu;
        t->mask = w->mask, t->seq = w->seq, t->prio = w->prio, t->core = w->core, t->cancel = w->cancel;
        t->spins = w->spins, t->amid = w->amid, t->woke = w->woke, t->deadline = w->deadline, t->end = w->end;
        t->addr = w->addr, t->key = w->key, t->tag = w->tag, t->result = w->result;
        t->handles = w->handles, t->nhandles = w->nhandles;
    }
    if (ok) {
        memcpy(obj, mark.obj, sizeof obj);
        memcpy(timers, mark.timers, sizeof timers);
        spun = mark.spun, first_seq = mark.first_seq, next_seq = mark.next_seq, next_id = mark.next_id;
        virtual_ns = mark.virtual_ns;
    }
    plat_mutex_unlock(&G);
    return ok;
}

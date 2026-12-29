// alph --kernel-test: the kernel's SVCs used the way the SDK uses them, from several guest threads at once.
#include <stdlib.h>
#include <string.h>

#include "kernel32.h"

enum { M = HEAP_ADDR, KEY = HEAP_ADDR + 0x40, HANDLES = HEAP_ADDR + 0x80, WORD = HEAP_ADDR + 0xC0 };
enum { THREADS = 8, ROUNDS = 20000, ITEMS = 4000 };
static uint32_t counter, queued, taken, fn_nop;
static int on_core[3], overlaps, failures;

static uint32_t svc(Cpu32 *c, uint32_t n, uint32_t a, uint32_t b, uint32_t d, uint32_t e, uint32_t f) {
    c->r[0] = a; c->r[1] = b; c->r[2] = d; c->r[3] = e; c->r[4] = f;
    rt32_svc(c, n);
    return c->r[0];
}
static uint32_t me(Cpu32 *c) { return ld_u32(c->tls_ro + 0x1FC); }       // set by worker_begin: the thread's own handle

static void mutex_lock(Cpu32 *c) {
    uint32_t *m = (uint32_t *)(uintptr_t)M, tag = me(c);
    for (;;) {
        uint32_t old = 0;
        if (__atomic_compare_exchange_n(m, &old, tag, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return;
        if ((old & ~0x40000000u) == tag) return;                         // handed over by the unlocking thread
        if (old & 0x40000000u || __atomic_compare_exchange_n(m, &old, old | 0x40000000u, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
            svc(c, 0x1A, old & ~0x40000000u, M, tag, 0, 0);
    }
}
static void mutex_unlock(Cpu32 *c) {
    uint32_t old = me(c);
    if (!__atomic_compare_exchange_n((uint32_t *)(uintptr_t)M, &old, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
        svc(c, 0x1B, M, 0, 0, 0, 0);
}

static void begin(Cpu32 *c) { st_u32(c->tls_ro + 0x1FC, c->r[0] ? ld_u32(c->r[0]) : 0); }

static void contend(Cpu32 *c) {
    begin(c);
    for (int i = 0; i < ROUNDS; i++) {
        mutex_lock(c);
        counter++;                                                       // plain: only the mutex protects it
        mutex_unlock(c);
        svc(c, 0x10, 0, 0, 0, 0, 0);
        uint32_t core = c->r[0];
        if (__atomic_add_fetch(&on_core[core], 1, __ATOMIC_SEQ_CST) != 1) __atomic_add_fetch(&overlaps, 1, __ATOMIC_SEQ_CST);
        for (volatile int k = 0; k < 50; k++) {}
        __atomic_sub_fetch(&on_core[core], 1, __ATOMIC_SEQ_CST);
        rt32_call(c, fn_nop, 0, 0, 0, 0);                                // a dispatch: the point where a core is given up
    }
}

static void consume(Cpu32 *c) {
    begin(c);
    for (int i = 0; i < ITEMS; i++) {
        mutex_lock(c);
        while (!queued) svc(c, 0x1C, M, KEY, me(c), 0xFFFFFFFF, 0xFFFFFFFF);
        queued--;
        taken++;
        mutex_unlock(c);
    }
}
static void produce(Cpu32 *c) {
    begin(c);
    for (int i = 0; i < ITEMS; i++) {
        mutex_lock(c);
        queued++;
        mutex_unlock(c);
        svc(c, 0x1D, KEY, 1, 0, 0, 0);
    }
}
static void nop(Cpu32 *c) { (void)c; }

static void check(int ok, const char *what) {
    rt32_log("%s  %s", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

// Runs n threads of fn and joins them through WaitSynchronization.
static void run(Cpu32 *c, Fn32 *fn, int n) {
    uint32_t h[THREADS];
    for (int i = 0; i < n; i++) {
        static const int prio[] = {44, 44, 30, 45, 44, 28, 43, 44}, core[] = {0, 1, 2, -1, 0, 1, -1, 2};
        uint32_t slot = HANDLES + 0x100 + 4 * (uint32_t)i;
        svc(c, 0x08, (uint32_t)prio[i], rt32_host_function("test", fn[i]), slot, STACK_ADDR + 0x1000, (uint32_t)core[i]);
        h[i] = c->r[1];
        st_u32(slot, h[i]);
    }
    for (int i = 0; i < n; i++) svc(c, 0x09, h[i], 0, 0, 0, 0);
    for (int i = 0; i < n; i++) {
        st_u32(HANDLES, h[i]);
        svc(c, 0x18, 0xFFFFFFFF, HANDLES, 1, 0xFFFFFFFF, 0);
        svc(c, 0x16, h[i], 0, 0, 0, 0);
    }
}

static void times_out(Cpu32 *c, const char *what, uint32_t n, uint32_t a, uint32_t b, uint32_t d, uint32_t e, uint32_t f) {
    uint64_t t = plat_now_ns();
    uint32_t r = svc(c, n, a, b, d, e, f);
    check(r == 0xEA01 && plat_now_ns() - t >= 20000000, what);
}

static void test_main(Cpu32 *c) {
    enum { MS20 = 20000000 };
    svc(c, 0x01, 0, 0x200000, 0, 0, 0);
    fn_nop = rt32_host_function("nop", nop);
    st_u32(c->tls_ro + 0x1FC, kern32_main_handle());

    Fn32 all[THREADS];
    for (int i = 0; i < THREADS; i++) all[i] = contend;
    run(c, all, THREADS);
    check(counter == THREADS * ROUNDS, "mutex: no increment lost");
    check(!overlaps, "one thread at a time on a virtual core");
    check(!ld_u32(M), "mutex: free at the end");

    Fn32 pairs[THREADS] = {consume, produce, produce, consume, consume, produce, consume, produce};
    run(c, pairs, THREADS);
    check(taken == 4 * ITEMS && !queued, "condition variable: every item taken once");

    mutex_lock(c);
    times_out(c, "condition variable: timeout", 0x1C, M, KEY, me(c), MS20, 0);
    check(!ld_u32(M) && !ld_u32(KEY), "condition variable: mutex released, no waiter left");
    uint32_t w, r;
    kern32_event_new(&w, &r);
    st_u32(HANDLES, kern32_main_handle());
    st_u32(HANDLES + 4, r);
    times_out(c, "handles: timeout", 0x18, MS20, HANDLES, 2, 0, 0);
    svc(c, 0x11, w, 0, 0, 0, 0);
    check(!svc(c, 0x18, 0, HANDLES, 2, 0, 0) && c->r[1] == 1, "handles: index of the signaled event");
    check(!svc(c, 0x17, r, 0, 0, 0, 0) && svc(c, 0x17, r, 0, 0, 0, 0) == 0xFA01, "event: reset once");
    st_u32(HANDLES, 0x8FFF);
    check(svc(c, 0x18, 0, HANDLES, 1, 0, 0) == 0xE401, "handles: a bad one is refused");
    st_u32(WORD, 5);
    times_out(c, "address: timeout", 0x34, WORD, 2, 5, MS20, 0);
    check(svc(c, 0x34, WORD, 2, 6, MS20, 0) == 0xFA01, "address: a different value does not wait");
}

int kernel32_test(void) {
    kern32_run_main(test_main, STACK_ADDR + STACK_SIZE);
    rt32_log("kernel test: %d failures", failures);
    return failures != 0;
}

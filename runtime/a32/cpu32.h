// Guest CPU state and instruction helpers for lifted AArch32 code (recomp/a32/lift.py writes the calls).
//
// Guest addresses equal host addresses, as in the ARM64 runtime: the 32-bit address space is mapped in the host's low
// 4 GiB, so a load is one x86 instruction on a zero-extended register.
//
// Floating point: VFP follows FPSCR through the host's MXCSR (rt32_fpscr_write); NEON always flushes denormals and
// returns the default NaN, whatever FPSCR says. Compile with -ffp-contract=off: VMLA rounds twice.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

typedef struct Cpu32 {
    uint32_t r[16];
    uint32_t N, Z, C, V, Q;          // APSR, each 0 or 1
    uint32_t GE;                     // four bits
    uint32_t FN, FZ, FC, FV;         // FPSCR condition flags
    uint32_t fpscr;                  // the other FPSCR bits
    uint32_t tls_ro, tls_rw;         // TPIDRURO, TPIDRURW
    uint32_t ex_addr, ex_size;       // exclusive monitor: size 0 when open
    uint64_t ex_val;
    void *thread;
    union {
        _Alignas(16) uint8_t u8[256];
        int8_t s8[256];
        uint16_t u16[128];
        int16_t s16[128];
        uint32_t u32[64];
        int32_t s32[64];
        uint64_t u64[32];
        int64_t s64[32];
        float f32[64];
        double f64[32];
    };
    int preempt;                     // a better thread waits for this one's virtual core (kernel32.c)
    int turns;                       // calls by address until rt32_turn
} Cpu32;

typedef void (*Fn32)(Cpu32 *c);

void rt32_dispatch(Cpu32 *c);                          // tail-calls the function at c->r[15]
void rt32_svc(Cpu32 *c, uint32_t n);
void rt32_preempt(Cpu32 *c);                           // gives the virtual core to the thread that asked for it
extern int kern32_lockstep;          // one guest thread runs at a time: a loop that waits for another lets it run
void rt32_spin(Cpu32 *c);
void rt32_turn(Cpu32 *c);                              // after Cpu32.turns calls by address
extern uint32_t rt32_screen[17];     // the size of the picture (screen32.c)
void screen32_layout(Cpu32 *c);      // hooks in lifted code: recomp/a32/screen.py HOOKS
void fog32_brush(Cpu32 *c);
void fog32_buffer(Cpu32 *c);
void fog32_loaded(Cpu32 *c);
void fog32_read_r5(Cpu32 *c);
void fog32_read_r6(Cpu32 *c);
void fog32_save(Cpu32 *c);
int frame32_calc(Cpu32 *c);
int frame32_water(Cpu32 *c);
void frame32_physics(Cpu32 *c);
void swarm32_follower(Cpu32 *c);
void swarm32_leader(Cpu32 *c);
void frame32_cameras(Cpu32 *c);
void frame32_look(Cpu32 *c);
void frame32_tilt(Cpu32 *c);
void frame32_own_end(Cpu32 *c);
void frame32_spin(Cpu32 *c);
int frame32_filter(Cpu32 *c);
int frame32_turn(Cpu32 *c);
int frame32_chase(Cpu32 *c);
int frame32_chase_point(Cpu32 *c);
int frame32_chase_turn(Cpu32 *c);
int frame32_filter_point(Cpu32 *c);
void frame32_timer(Cpu32 *c);
void frame32_creatures(Cpu32 *c);
int frame32_skip(Cpu32 *c);
int frame32_marks(Cpu32 *c);
void frame32_cursor(Cpu32 *c);
void frame32_contact(Cpu32 *c);
void frame32_aim_reach(Cpu32 *c);
void frame32_aim(Cpu32 *c);
void frame32_aim_seen(Cpu32 *c);
void frame32_aim_speed(Cpu32 *c);
void frame32_aim_screen(Cpu32 *c);
int frame32_pose(Cpu32 *c);
int frame32_placed(Cpu32 *c);
void frame32_moves(Cpu32 *c);
void frame32_moved(Cpu32 *c);
int frame32_animation(Cpu32 *c);
void frame32_slew(Cpu32 *c);
void frame32_animate(Cpu32 *c);
void frame32_layout(Cpu32 *c);
void frame32_walk(Cpu32 *c);
void frame32_state_ends(Cpu32 *c);
void frame32_drive(Cpu32 *c);
void frame32_face(Cpu32 *c);
void frame32_drive_turn(Cpu32 *c);
void frame32_drive_gain(Cpu32 *c);
void frame32_face_turn(Cpu32 *c);
void frame32_velocity(Cpu32 *c);
void frame32_simulated(Cpu32 *c);
void frame32_effects(Cpu32 *c);
void frame32_emitter(Cpu32 *c);
void frame32_emitter_curve(Cpu32 *c);
void frame32_birth_due(Cpu32 *c);
void frame32_birth(Cpu32 *c);
void frame32_born(Cpu32 *c);
void frame32_birth_asked(Cpu32 *c);
void frame32_born_asked(Cpu32 *c);
void frame32_particle_age(Cpu32 *c);
void screen32_place(Cpu32 *c);
void screen32_pane(Cpu32 *c);
void screen32_movie(Cpu32 *c);
void sync32_random(Cpu32 *c);
void screen32_fov_r0(Cpu32 *c);
void screen32_fov_r4(Cpu32 *c);
void screen32_fov_new(Cpu32 *c);
void screen32_scene(Cpu32 *c);
void rt32_trap(Cpu32 *c, uint32_t pc, uint32_t word);  // an instruction the lifter does not know, or UDF
uint64_t rt32_counter(void);                           // CNTPCT, 19.2 MHz
void rt32_fpscr_write(Cpu32 *c, uint32_t v);

#define A32_TAIL __attribute__((musttail)) return
#define A32_INL static inline __attribute__((always_inline, unused))
#define A32_COLD __attribute__((noinline, cold, unused)) static
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

// ---- memory: any alignment ----
// A frame that is undone (undo32.c) keeps each page as it was before the first store to it. The byte of a page in this
// table tells that there is nothing to keep, which outside such a frame is so for all of them.
#define KEPT_ADDR 0x01900000u
void rt32_keep(uint32_t a) __attribute__((cold, noinline, preserve_most));
#ifndef A32_KEEP
#define A32_KEEP(a) (UNLIKELY(!*(volatile const uint8_t *)(uintptr_t)(KEPT_ADDR + ((uint32_t)(a) >> 12))) ? rt32_keep(a) : (void)0)
#endif
#define A32_MEM(name, T)                                                                                     \
    typedef struct __attribute__((packed, may_alias)) { T v; } name##_u;                                     \
    A32_INL T ld_##name(uint32_t a) { return ((const name##_u *)(uintptr_t)a)->v; }                          \
    A32_INL void st_##name(uint32_t a, T v) { A32_KEEP(a); ((name##_u *)(uintptr_t)a)->v = v; }
A32_MEM(u8, uint8_t)
A32_MEM(s8, int8_t)
A32_MEM(u16, uint16_t)
A32_MEM(s16, int16_t)
A32_MEM(u32, uint32_t)
A32_MEM(u64, uint64_t)

#define A32_FENCE() __atomic_thread_fence(__ATOMIC_SEQ_CST)

#ifndef CPU32_STATE_ONLY               // code that touches the state without computing on it needs no more than the above

// ---- integer ----
A32_INL uint32_t addc(Cpu32 *c, uint32_t a, uint32_t b, uint32_t ci) {   // a + b + ci with NZCV
    uint64_t w = (uint64_t)a + b + ci;
    uint32_t r = (uint32_t)w;
    c->N = r >> 31;
    c->Z = !r;
    c->C = (uint32_t)(w >> 32);
    c->V = (~(a ^ b) & (a ^ r)) >> 31;
    return r;
}
A32_INL uint32_t ror32(uint32_t v, uint32_t n) { return __builtin_rotateright32(v, n & 31); }
// Shifts by a register: the low byte of n, up to 255. The _rc forms replace *co, which holds the carry in.
A32_INL uint32_t lsl_r(uint32_t v, uint32_t n) { n &= 255; return n < 32 ? v << n : 0; }
A32_INL uint32_t lsr_r(uint32_t v, uint32_t n) { n &= 255; return n < 32 ? v >> n : 0; }
A32_INL uint32_t asr_r(uint32_t v, uint32_t n) { n &= 255; return (uint32_t)((int32_t)v >> (n < 32 ? n : 31)); }
A32_INL uint32_t lsl_rc(uint32_t v, uint32_t n, uint32_t *co) {
    n &= 255;
    if (n) *co = n <= 32 ? (uint32_t)(((uint64_t)v << n) >> 32) & 1 : 0;
    return lsl_r(v, n);
}
A32_INL uint32_t lsr_rc(uint32_t v, uint32_t n, uint32_t *co) {
    n &= 255;
    if (n) *co = n <= 32 ? (v >> (n - 1)) & 1 : 0;
    return lsr_r(v, n);
}
A32_INL uint32_t asr_rc(uint32_t v, uint32_t n, uint32_t *co) {
    n &= 255;
    if (n) *co = (uint32_t)((int32_t)v >> (n <= 32 ? n - 1 : 31)) & 1;
    return asr_r(v, n);
}
A32_INL uint32_t ror_rc(uint32_t v, uint32_t n, uint32_t *co) {
    uint32_t r = ror32(v, n);
    if (n & 255) *co = r >> 31;
    return r;
}
A32_INL uint32_t sdiv32(uint32_t a, uint32_t b) {
    return !b ? 0 : b == 0xFFFFFFFFu ? 0u - a : (uint32_t)((int32_t)a / (int32_t)b);
}
A32_INL uint32_t udiv32(uint32_t a, uint32_t b) { return b ? a / b : 0; }
A32_INL uint32_t clz32(uint32_t a) { return a ? (uint32_t)__builtin_clz(a) : 32; }
A32_INL uint32_t rev16(uint32_t a) { return (a >> 8 & 0x00FF00FF) | (a & 0x00FF00FF) << 8; }
A32_INL uint32_t ssatq(Cpu32 *c, int64_t v, int bits) {
    int64_t hi = ((int64_t)1 << (bits - 1)) - 1, lo = -hi - 1;
    if (v > hi) { c->Q = 1; v = hi; }
    if (v < lo) { c->Q = 1; v = lo; }
    return (uint32_t)v;
}
A32_INL uint32_t usatq(Cpu32 *c, int64_t v, int bits) {
    int64_t hi = ((int64_t)1 << bits) - 1;
    if (v > hi) { c->Q = 1; v = hi; }
    if (v < 0) { c->Q = 1; v = 0; }
    return (uint32_t)v;
}
A32_INL uint32_t addq(Cpu32 *c, uint32_t a, uint32_t b) {   // SMLAxy: wraps, Q on signed overflow
    int32_t r;
    if (__builtin_add_overflow((int32_t)a, (int32_t)b, &r)) c->Q = 1;
    return (uint32_t)r;
}
A32_INL uint32_t crc32_step(uint32_t crc, uint32_t v, int bytes, uint32_t poly) {
    crc ^= v;
    for (int i = 0; i < bytes * 8; i++) crc = crc >> 1 ^ (crc & 1 ? poly : 0);
    return crc;
}

// ---- exclusives: compare-and-swap on the value the load saw. Like the ARM64 runtime, A->B->A is not noticed. ----
#define A32_EXCL(name, T, bytes)                                                                             \
    A32_INL T ldex_##name(Cpu32 *c, uint32_t a) {                                                            \
        T v = __atomic_load_n((T *)(uintptr_t)a, __ATOMIC_SEQ_CST);                                          \
        c->ex_addr = a; c->ex_size = bytes; c->ex_val = v;                                                   \
        return v;                                                                                            \
    }                                                                                                        \
    A32_INL uint32_t stex_##name(Cpu32 *c, uint32_t a, T v) {                                                \
        T want = (T)c->ex_val;                                                                               \
        int held = c->ex_size == bytes && c->ex_addr == a;                                                   \
        c->ex_size = 0;                                                                                      \
        A32_KEEP(a);                                                                                         \
        return !(held && __atomic_compare_exchange_n((T *)(uintptr_t)a, &want, v, 0, __ATOMIC_SEQ_CST,       \
                                                     __ATOMIC_SEQ_CST));                                     \
    }
A32_EXCL(u8, uint8_t, 1)
A32_EXCL(u16, uint16_t, 2)
A32_EXCL(u32, uint32_t, 4)
A32_EXCL(u64, uint64_t, 8)

// ---- VFP ----
A32_INL uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
A32_INL float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
A32_INL uint64_t d2u(double f) { uint64_t u; memcpy(&u, &f, 8); return u; }
A32_INL double u2d(uint64_t u) { double f; memcpy(&f, &u, 8); return f; }

#define FPSCR_DN (1u << 25)
#define FPSCR_FZ (1u << 24)

// The NaN an operation returns: the first signalling operand, else the first quiet one, quieted; the default NaN when
// no operand is one (x86's own default has the sign set) or FPSCR.DN is on. s: f or d.
#define A32_NAN(s, T, U, tou, tof, QBIT, INF2, DEF)                                                          \
    A32_INL int isnan_##s(T a) { return (U)(tou(a) << 1) > INF2; }                                           \
    A32_INL int issnan_##s(T a) { return isnan_##s(a) && !(tou(a) & QBIT); }                                 \
    A32_COLD T nan_##s(Cpu32 *c, T a, T b) {                                                                 \
        if (c->fpscr & FPSCR_DN) return tof(DEF);                                                            \
        if (issnan_##s(a)) return tof(tou(a) | QBIT);                                                        \
        if (issnan_##s(b)) return tof(tou(b) | QBIT);                                                        \
        return isnan_##s(a) ? a : isnan_##s(b) ? b : tof(DEF);                                               \
    }                                                                                                        \
    A32_COLD T nan3_##s(Cpu32 *c, T d, T a, T b) {                                                           \
        if (issnan_##s(d)) return nan_##s(c, d, d);                                                          \
        if (issnan_##s(a) || issnan_##s(b)) return nan_##s(c, a, b);                                         \
        if ((isinf(a) && b == 0) || (isinf(b) && a == 0)) return tof(DEF);                                   \
        return isnan_##s(d) ? nan_##s(c, d, d) : nan_##s(c, a, b);                                           \
    }                                                                                                        \
    A32_INL T fadd_##s(Cpu32 *c, T a, T b) { T r = a + b; return UNLIKELY(r != r) ? nan_##s(c, a, b) : r; }  \
    A32_INL T fsub_##s(Cpu32 *c, T a, T b) { T r = a - b; return UNLIKELY(r != r) ? nan_##s(c, a, b) : r; }  \
    A32_INL T fmul_##s(Cpu32 *c, T a, T b) { T r = a * b; return UNLIKELY(r != r) ? nan_##s(c, a, b) : r; }  \
    A32_INL T fdiv_##s(Cpu32 *c, T a, T b) { T r = a / b; return UNLIKELY(r != r) ? nan_##s(c, a, b) : r; }  \
    A32_INL T fneg_##s(T a) { return tof(tou(a) ^ ~(~(U)0 >> 1)); }                                          \
    A32_INL T fabs_##s(T a) { return tof(tou(a) & ~(U)0 >> 1); }                                             \
    A32_INL T rnd_##s(Cpu32 *c, T a, T r) { return UNLIKELY(a != a) ? nan_##s(c, a, a) : r; }                \
    A32_INL void fcmp_##s(Cpu32 *c, T a, T b) {                                                              \
        int lt = a < b, eq = a == b, gt = a > b;                                                             \
        c->FN = lt; c->FZ = eq; c->FC = !lt; c->FV = !(lt | eq | gt);                                        \
    }                                                                                                        \
    A32_INL T flush_##s(Cpu32 *c, T r) {       /* a denormal is zero under FPSCR.FZ */                       \
        return UNLIKELY(c->fpscr & FPSCR_FZ) && !(tou(r) & INF2 >> 1) ? tof(tou(r) & ~(~(U)0 >> 1)) : r;     \
    }                                                                                                        \
    A32_COLD T nannm_##s(Cpu32 *c, T a, T b) {    /* VMAXNM: a number wins over a quiet NaN */               \
        if (isnan_##s(a) && !issnan_##s(a) && !isnan_##s(b)) return flush_##s(c, b);                            \
        if (isnan_##s(b) && !issnan_##s(b) && !isnan_##s(a)) return flush_##s(c, a);                            \
        return nan_##s(c, a, b);                                                                             \
    }                                                                                                        \
    A32_INL T fmaxnm_##s(Cpu32 *c, T a, T b) {                                                               \
        if (UNLIKELY(a != a || b != b)) return nannm_##s(c, a, b);                                           \
        T r = a == b ? tof(tou(a) & tou(b)) : a > b ? a : b;                                                 \
        return flush_##s(c, r);                                                                              \
    }                                                                                                        \
    A32_INL T fminnm_##s(Cpu32 *c, T a, T b) {                                                               \
        if (UNLIKELY(a != a || b != b)) return nannm_##s(c, a, b);                                           \
        T r = a == b ? tof(tou(a) | tou(b)) : a < b ? a : b;                                                 \
        return flush_##s(c, r);                                                                              \
    }
A32_NAN(f, float, uint32_t, f2u, u2f, 0x00400000u, 0xFF000000u, 0x7FC00000u)
A32_NAN(d, double, uint64_t, d2u, u2d, 0x0008000000000000ull, 0xFFE0000000000000ull, 0x7FF8000000000000ull)

A32_INL float fsqrt_f(Cpu32 *c, float a) { float r = __builtin_sqrtf(a); return UNLIKELY(r != r) ? nan_f(c, a, a) : r; }
A32_INL double fsqrt_d(Cpu32 *c, double a) { double r = __builtin_sqrt(a); return UNLIKELY(r != r) ? nan_d(c, a, a) : r; }
A32_INL float fma_f(Cpu32 *c, float d, float a, float b) {       // d + a * b, rounded once
    float r = __builtin_fmaf(a, b, d);
    return UNLIKELY(r != r) ? nan3_f(c, d, a, b) : r;
}
A32_INL double fma_d(Cpu32 *c, double d, double a, double b) {
    double r = __builtin_fma(a, b, d);
    return UNLIKELY(r != r) ? nan3_d(c, d, a, b) : r;
}

// To integer: saturating, NaN gives 0. v is already rounded, or the cast truncates.
A32_INL uint32_t to_s32(double v) {
    return v != v ? 0 : v >= 2147483647.0 ? 0x7FFFFFFFu : v <= -2147483648.0 ? 0x80000000u : (uint32_t)(int32_t)v;
}
A32_INL uint32_t to_u32(double v) { return !(v > 0) ? 0 : v >= 4294967295.0 ? 0xFFFFFFFFu : (uint32_t)v; }
A32_INL float d2f(Cpu32 *c, double a) {
    if (UNLIKELY(a != a)) {
        uint64_t u = d2u(a);
        if (c->fpscr & FPSCR_DN) return u2f(0x7FC00000);
        return u2f((uint32_t)(u >> 32 & 0x80000000u) | 0x7FC00000u | (uint32_t)(u >> 29 & 0x3FFFFF));
    }
    return (float)a;
}
A32_INL double f2d(Cpu32 *c, float a) {
    if (UNLIKELY(a != a)) {
        uint32_t u = f2u(a);
        if (c->fpscr & FPSCR_DN) return u2d(0x7FF8000000000000ull);
        return u2d((uint64_t)(u & 0x80000000u) << 32 | 0x7FF8000000000000ull | (uint64_t)(u & 0x3FFFFF) << 29);
    }
    return a;
}

// ---- NEON: flush to zero, default NaN ----
A32_INL float fz(float a) { uint32_t u = f2u(a); return (u & 0x7F800000u) ? a : u2f(u & 0x80000000u); }
A32_INL float dn(float r) { return r != r ? u2f(0x7FC00000) : fz(r); }
A32_INL float nadd(float a, float b) { return dn(fz(a) + fz(b)); }
A32_INL float nsub(float a, float b) { return dn(fz(a) - fz(b)); }
A32_INL float nmul(float a, float b) { return dn(fz(a) * fz(b)); }
A32_INL float nfma(float d, float a, float b) { return dn(__builtin_fmaf(fz(a), fz(b), fz(d))); }
A32_INL float nmax(float a, float b) {
    a = fz(a); b = fz(b);
    return a != a || b != b ? u2f(0x7FC00000) : a == b ? u2f(f2u(a) & f2u(b)) : a > b ? a : b;
}
A32_INL float nmin(float a, float b) {
    a = fz(a); b = fz(b);
    return a != a || b != b ? u2f(0x7FC00000) : a == b ? u2f(f2u(a) | f2u(b)) : a < b ? a : b;
}
A32_INL float nrecps(float a, float b) {        // two roundings in AArch32, unlike AArch64's FRECPS
    a = fz(a); b = fz(b);
    if ((isinf(a) && b == 0) || (isinf(b) && a == 0)) return 2.0f;
    return nsub(2.0f, nmul(a, b));
}
A32_INL float nrsqrts(float a, float b) {
    a = fz(a); b = fz(b);
    if ((isinf(a) && b == 0) || (isinf(b) && a == 0)) return 1.5f;
    return dn(nsub(3.0f, nmul(a, b)) * 0.5f);
}
// The architecture's 8-bit reciprocal estimates.
A32_INL float nrecpe(float v) {
    v = fz(v);
    uint32_t u = f2u(v), s = u & 0x80000000u, e = u >> 23 & 255;
    if (v != v) return u2f(0x7FC00000);
    if (v == 0) return u2f(s | 0x7F800000u);
    if (e >= 253) return u2f(s);                        // infinity, or a result that would be denormal
    uint32_t a = (u >> 15 & 255) + 256;
    uint32_t q = ((1u << 19) / (2 * a + 1) + 1) / 2;
    return u2f(s | (253 - e) << 23 | (q & 255) << 15);
}
A32_INL float nrsqrte(float v) {
    v = fz(v);
    uint32_t u = f2u(v), s = u & 0x80000000u, e = u >> 23 & 255, a, b = 512;
    if (v == 0) return u2f(s | 0x7F800000u);
    if (v != v || s) return u2f(0x7FC00000);
    if (e == 255) return 0.0f;
    if (e & 1) a = ((u >> 16 & 127) + 128) * 2 + 1;
    else a = ((((u >> 15 & 255) + 256) & ~1u) + 1) * 2;
    while (a * (b + 1) * (b + 1) < (1u << 28)) b++;
    return u2f((380 - e) / 2 << 23 | ((b + 1) / 2 & 255) << 15);
}
A32_INL int64_t sat_s(int64_t v, int bits) {
    int64_t hi = (int64_t)(((uint64_t)1 << (bits - 1)) - 1), lo = -hi - 1;
    return v > hi ? hi : v < lo ? lo : v;
}
A32_INL uint64_t sat_u(int64_t v, int bits) {
    int64_t hi = ((int64_t)1 << bits) - 1;
    return (uint64_t)(v < 0 ? 0 : v > hi ? hi : v);
}
A32_INL int64_t qadd64(int64_t a, int64_t b) {
    int64_t r;
    return __builtin_add_overflow(a, b, &r) ? (a < 0 ? INT64_MIN : INT64_MAX) : r;
}
A32_INL int64_t qsub64(int64_t a, int64_t b) {
    int64_t r;
    return __builtin_sub_overflow(a, b, &r) ? (a < 0 ? INT64_MIN : INT64_MAX) : r;
}
A32_INL uint64_t uqadd64(uint64_t a, uint64_t b) { return a + b < a ? UINT64_MAX : a + b; }
A32_INL uint64_t uqsub64(uint64_t a, uint64_t b) { return a < b ? 0 : a - b; }
// VSHL by register: the signed low byte of n, negative to the right; round adds half of the last bit shifted out.
A32_INL uint64_t nshl_u(uint64_t v, int8_t n, int bits, int round) {
    if (n >= bits || n < -bits) return 0;
    if (n >= 0) return v << n;
    if (round) return ((v >> (-n - 1)) >> 1) + ((v >> (-n - 1)) & 1);
    return n == -bits ? 0 : v >> -n;
}
A32_INL int64_t nshl_s(int64_t v, int8_t n, int bits, int round) {
    if (n >= bits) return 0;
    if (n >= 0) return (int64_t)((uint64_t)v << n);
    if (round) return n < -bits ? 0 : ((v >> (-n - 1)) >> 1) + ((v >> (-n - 1)) & 1);
    return v >> (n <= -bits ? 63 : -n);
}

// Lane loops. f is the lane array of the type (u8..f64), D/N/M first lane indices, L the lane count. The expression
// sees a = Vn lane, b = Vm lane, d = Vd lane. Results are gathered first: destination and sources may overlap.
#define N3(T, f, D, N_, M, L, expr) do { T r_[L];                                                            \
    for (int i = 0; i < (L); i++) { T a = c->f[(N_) + i], b = c->f[(M) + i], d = c->f[(D) + i];              \
        (void)a; (void)b; (void)d; r_[i] = (T)(expr); }                                                      \
    memcpy(&c->f[D], r_, sizeof r_); } while (0)
#define NCMP(T, f, U, uf, D, N_, M, L, expr) do { U r_[L];                                                   \
    for (int i = 0; i < (L); i++) { T a = c->f[(N_) + i], b = c->f[(M) + i];                                 \
        (void)a; (void)b; r_[i] = (expr) ? (U)~(U)0 : 0; }                                                   \
    memcpy(&c->uf[D], r_, sizeof r_); } while (0)
// Different element types in and out: Vn and Vm of (T, f), result of (R, g).
#define NCV(T, f, R, g, D, N_, M, L, expr) do { R r_[L];                                                     \
    for (int i = 0; i < (L); i++) { T a = c->f[(N_) + i], b = c->f[(M) + i]; R d = c->g[(D) + i];            \
        (void)a; (void)b; (void)d; r_[i] = (R)(expr); }                                                      \
    memcpy(&c->g[D], r_, sizeof r_); } while (0)
// Pairwise over the D registers n:m.
#define NPAIR(T, f, D, N_, M, L, expr) do { T r_[L];                                                         \
    for (int i = 0; i < (L) / 2; i++) {                                                                      \
        { T a = c->f[(N_) + 2 * i], b = c->f[(N_) + 2 * i + 1]; r_[i] = (T)(expr); }                         \
        { T a = c->f[(M) + 2 * i], b = c->f[(M) + 2 * i + 1]; r_[(L) / 2 + i] = (T)(expr); } }               \
    memcpy(&c->f[D], r_, sizeof r_); } while (0)
#define NTRN(T, f, D, M, L) do { for (int i = 0; i < (L); i += 2) {                                          \
        T t = c->f[(D) + i + 1]; c->f[(D) + i + 1] = c->f[(M) + i]; c->f[(M) + i] = t; } } while (0)
#define NZIP(T, f, D, M, L) do { T r_[2 * (L)];                                                              \
    for (int i = 0; i < (L); i++) { r_[2 * i] = c->f[(D) + i]; r_[2 * i + 1] = c->f[(M) + i]; }              \
    memcpy(&c->f[D], r_, sizeof r_ / 2); memcpy(&c->f[M], r_ + (L), sizeof r_ / 2); } while (0)
#define NUZP(T, f, D, M, L) do { T r_[2 * (L)], s_[2 * (L)];                                                 \
    memcpy(s_, &c->f[D], sizeof s_ / 2); memcpy(s_ + (L), &c->f[M], sizeof s_ / 2);                          \
    for (int i = 0; i < (L); i++) { r_[i] = s_[2 * i]; r_[(L) + i] = s_[2 * i + 1]; }                        \
    memcpy(&c->f[D], r_, sizeof r_ / 2); memcpy(&c->f[M], r_ + (L), sizeof r_ / 2); } while (0)
#define NEXT(D, N_, M, L, k) do { uint8_t s_[32];                                                            \
    memcpy(s_, &c->u8[N_], L); memcpy(s_ + (L), &c->u8[M], L); memcpy(&c->u8[D], s_ + (k), L); } while (0)
#define NTBL(D, N_, len, M, ext) do { uint8_t r_[8];                                                         \
    for (int i = 0; i < 8; i++) { uint8_t k = c->u8[(M) + i];                                                \
        r_[i] = k < (len) * 8 ? c->u8[(N_) + k] : (ext) ? c->u8[(D) + i] : 0; }                              \
    memcpy(&c->u8[D], r_, 8); } while (0)

#endif

// More frames than the game has steps. Pikmin 3 moves its world 30 times a second; with frame_rate in alph.ini a frame
// between two steps moves on, by its own length, what is seen to move: physics, steering, animation, cameras, effects,
// layouts. Nothing is interpolated: each frame runs the game's own code with a shorter step. What the game decides (what
// a creature does, timers, a button pressed) stays with the whole step, so that the game plays the same at any rate.
//
// In lockstep (sync32.c) two machines have to compute the same steps, whatever each of them shows. There a step is whole,
// as at 30 frames a second, and the frames after it are undone before the next (undo32.c), so each machine has its own
// rate.
//
// frame32_calc runs before the game's step and says whether this frame is one. If not, it calls the parts itself. The
// other functions are called from inside the game's code (HOOKS in recomp/a32/screen.py says where), to turn an amount
// for a step into one for the frame or to note what the frames between are to do again.
#include <math.h>
#include <string.h>
#include <stdlib.h>

#include "cfg.h"
#include "input.h"
#include "runtime32.h"
#include "services32.h"
#include "undo32.h"

#define MAIN 0x02000000u
static int more;                                    // more frames are shown than the game has steps
static double length;                               // of a frame, in steps of the game
static float late;                                  // the last whole step began so much after its time, in steps
static float f = 1;                                 // the same, for the amounts
static uint32_t world;                              // of the physics
#define THE_WORLD (MAIN + 0x1ea9258)                // where the game has it: 0 from its destructor on
#define THE_CAMERAS (MAIN + 0x18a1d54)              // the same for the list of the players' cameras
static int own;                                     // it was moved at the last whole step
// frames a second, frame_rate in alph.ini; 0: as the game has it, 30
double frame32_rate(void) {
    static double hz = -1;
    if (hz < 0) {
        const char *v = cfg_get("TOTK_FRAME_RATE");
        hz = v ? atof(v) : 0;
        if (hz < 31 || hz > 1000) hz = 0;
    }
    return hz;
}
static int off;                                     // this frame is not a whole step of the game
static void compare(int after);
static uint32_t cameras; static int own_cameras;    // those the last whole step moved
// The cameras as the game has them now, 0x28 bytes each, and how many: a new level readies its own before their first
// step, when the last level's are gone.
static uint32_t camera_list(uint32_t *n) {
    uint32_t list = ld_u32(THE_CAMERAS), first = list ? ld_u32(list + 0x14) : 0;
    *n = first ? ld_u32(list + 0x10) : 0;
    return first;
}
static float *at(uint32_t a) { return undo32_at(a, 0x400); }
// The part of a way covered in this frame when a whole step covers k of what is left.
static float part(float k) { return f == 1 ? k : k >= 1 ? 1 : k <= 0 ? 0 : 1 - powf(1 - k, f); }
void frame32_cameras(Cpu32 *c) { cameras = c->r[0]; own_cameras = 1; }
void frame32_timer(Cpu32 *c) { c->f32[0] *= f; }
int frame32_chase(Cpu32 *c) {
    if (f == 1) return 0;
    float *p = at(c->r[0]); uint32_t a = c->r[0];
    float v = p[14] + p[13] * f, d = p[1] - p[2], most = d * p[15];
    if (fabsf(v) > fabsf(most)) v = most, p[14] = most; else p[14] = v;
    // following most every step leaves (1 - k)^f of the way
    float x = p[2] + (v == most ? d * part(p[15]) : v * f), whole = p[1] - p[0];
    p[2] = x;
    if (whole != 0 && fabsf((x - p[0]) / whole) <= *at(MAIN + 0x9e5da4)) return 1;
    p[2] = p[3] = p[1]; p[10] = p[11] = 1; p[14] = 0; *(uint8_t *)undo32_at(a + 16, 1) = 1;
    return 1;
}
// The same for a point and a direction: +0x5C the gain of speed a step, +0x68 the speed (a point has three of each), +0x74
// the part of the way that is the most in a step. The game's code does it with these as they are for the frame.
static int chase(Cpu32 *c, uint32_t code, int n) {
    static _Thread_local int inside;
    if (f == 1 || inside) return 0;
    uint32_t a = c->r[0], lr = c->r[14]; float *p = at(a), gain[3], most = p[29];
    memcpy(gain, p + 23, sizeof gain);
    for (int i = 0; i < n; i++) p[23 + i] *= f * f, p[26 + i] *= f;
    p[29] = part(most);
    inside = 1; rt32_call(c, MAIN + code, a, 0, 0, 0); inside = 0;
    for (int i = 0; i < n; i++) p[23 + i] = gain[i], p[26 + i] /= f;
    p[29] = most;
    c->r[0] = a; c->r[14] = lr;
    return 1;
}
int frame32_chase_point(Cpu32 *c) { return chase(c, 0x9e5da8, 3); }
int frame32_chase_turn(Cpu32 *c) { return chase(c, 0x9e5f7c, 1); }
int frame32_filter_point(Cpu32 *c) {                // +0x38 and +0x50 the parts of the way in a step, +0x30 is there
    static _Thread_local int inside;
    if (f == 1 || inside) return 0;
    uint32_t a = c->r[0], lr = c->r[14]; float *p = at(a), shown = p[14], followed = p[20];
    p[14] = part(shown), p[20] = part(followed);
    inside = 1; rt32_call(c, MAIN + 0xa38114, a, 0, 0, 0); inside = 0;
    p[14] = shown; if (!ld_u8(a + 0x30)) p[20] = followed;
    c->r[0] = a; c->r[14] = lr;
    return 1;
}
int frame32_filter(Cpu32 *c) {                      // +0 from, +4 to, +8 shown, +0xC followed
    uint32_t a = c->r[0]; float *p = at(a);
    if (f == 1 || *(uint8_t *)(uintptr_t)(a + 16) || ld_u32(a + 0x14) != 2) return 0;
    float w = part(p[10]); w = w + (1 - w) * p[11];
    if (w > *at(MAIN + 0x9e6bcc)) w = 1;
    p[11] = w;
    float b = part(p[6]); b = b + (1 - b) * p[12];
    float y = p[9] * (1 - w) + p[1] * w;
    p[12] = b; p[3] = y; p[2] = p[0] * (1 - b) + y * b;
    if (b > *at(MAIN + 0x9e6bd0)) {
        p[2] = p[3] = p[1];
        p[10] = p[11] = 1;
        p[14] = 0;
        *(uint8_t *)undo32_at(a + 16, 1) = 1;
    }
    return 1;
}
// the same for directions: +0 from, +0xC to, +0x18 shown, +0x24 followed
int frame32_turn(Cpu32 *c) {
    uint32_t a = c->r[0], lr = c->r[14]; float *p = at(a);
    if (f == 1 || *(uint8_t *)(uintptr_t)(a + 0x30) || ld_u32(a + 0x34) != 2) return 0;
    float w = part(p[20]); w = w + (1 - w) * p[21];
    if (w > *at(MAIN + 0x9e6a60)) w = 1;
    p[21] = w;
    float b = part(p[14]); b = b + (1 - b) * p[22];
    c->f32[0] = w; rt32_call(c, MAIN + 0x9e5708, a + 0x24, a + 0x44, a + 0xc, 0);
    p[22] = b; c->f32[0] = b; rt32_call(c, MAIN + 0x9e5708, a + 0x18, a, a + 0x24, 0);
    if (b > *at(MAIN + 0x9e6a64)) {
        memcpy(p + 6, p + 3, 12); memcpy(p + 9, p + 3, 12); p[20] = p[21] = 1;
        rt32_call(c, MAIN + 0x9e5cb8, a, 0, 0, 0); *(uint8_t *)undo32_at(a + 0x30, 1) = 1;
    }
    c->r[0] = a; c->r[14] = lr;
    return 1;
}
// The water is simulated on the GPU, a step each time it is drawn.
int frame32_water(Cpu32 *c) { (void)c; return off; }
void frame32_physics(Cpu32 *c) {
    world = c->r[0]; own = 1;
    if (more && !off) compare(0);
    float dt = 1.0f / 30 * f; memcpy(undo32_at((world + 0x230), 16), &dt, 4);
}
// Creatures that touch are moved apart by a part of how far they are in each other (s4, s6, s8; never up or down, and not
// by walls or the ground). In full on every frame it threw a crowd about.
void frame32_contact(Cpu32 *c) { c->f32[4] *= f, c->f32[6] *= f, c->f32[8] *= f; }
// ---- creatures: poses and matrices on every frame
static uint32_t creatures;
static _Thread_local int moving;
void frame32_creatures(Cpu32 *c) { creatures = c->r[0]; }
int frame32_skip(Cpu32 *c) { (void)c; return off; }
// A creature's life gauge (+0x3b4) and carry number (+0x3c0) are drawn in the world at a place the creature tells them
// once a step. The other frames tell them only that place: the rest counts the carriers, which are counted once a step.
int frame32_marks(Cpu32 *c) {
    if (!off) return 0;
    uint32_t *o = (uint32_t *)(uintptr_t)c->r[0], how = o[0x510 / 4];
    const float *m = (const float *)(uintptr_t)o[0x4c0 / 4];
    if (!m || (how != 1 && how != 2)) return 1;
    float at[3];                                                 // of a 4x4 matrix by columns, or a 3x4 one by rows
    for (int i = 0; i < 3; i++) at[i] = how == 1 ? m[12 + i] : m[4 * i + 3];
    if (o[0x3b4 / 4]) memcpy(undo32_at((o[0x3b4 / 4] + 8), 16), at, 12);
    if (o[0x3c0 / 4]) memcpy(undo32_at((o[0x3c0 / 4] + 8), 16), at, 12);
    return 1;
}
void frame32_moves(Cpu32 *c) { (void)c; moving = 1; }
void frame32_moved(Cpu32 *c) { (void)c; moving = 0; }
void frame32_slew(Cpu32 *c) { if (moving) c->f32[6] *= f; }
// Layouts (menus, HUD): a whole step runs what they do and readies them; on the other frames those same layouts only
// animate on.
static struct { uint32_t a, info, flag; } layout[256]; static volatile int layouts;
// A layout's animation tells that it ended or came round (+0x2c, bits 0 to 2) until it is moved again, and the game
// looks once a step. What happens in a frame between two steps waits in bits 28 to 30 for the next step's own update.
enum { ENDED = 1, TOLD = 7, WAITS = 28 };
enum { BEFORE_STEP, AFTER_STEP, BEFORE_FRAME };
static void told(uint32_t a, int when, uint32_t before[256], int *k) {
    for (uint32_t p = ld_u32(a + 8); p != a + 4; p = ld_u32(p + 4)) {
        uint32_t *w = (uint32_t *)undo32_at(p + 0x28, 4);
        if (when == BEFORE_STEP) { if (*at(p + 0x20) != 0) *w &= ~((uint32_t)ENDED << WAITS); }   // started again since
        else if (when == AFTER_STEP) *w = (*w | (*w >> WAITS & TOLD)) & ~((uint32_t)TOLD << WAITS);
        else if (*k < 256) before[(*k)++] = *w & TOLD;
    }
    for (uint32_t p = ld_u32(a + 0x2c); p != a + 0x28; p = ld_u32(p + 4)) {
        uint32_t child = ld_u32(p + 8);
        if (ld_u32(ld_u32(child) + 0x2c) == MAIN + 0xfd4fc8) told(child, when, before, k);
    }
}
static void put_off(uint32_t a, const uint32_t before[256], int *k) {   // after a frame between: as the step left it
    for (uint32_t p = ld_u32(a + 8); p != a + 4; p = ld_u32(p + 4)) {
        uint32_t *w = (uint32_t *)undo32_at(p + 0x28, 4);
        if (*k < 256) *w = (*w & ~(uint32_t)TOLD) | (*w & TOLD) << WAITS | before[(*k)++];
    }
    for (uint32_t p = ld_u32(a + 0x2c); p != a + 0x28; p = ld_u32(p + 4)) {
        uint32_t child = ld_u32(p + 8);
        if (ld_u32(ld_u32(child) + 0x2c) == MAIN + 0xfd4fc8) put_off(child, before, k);
    }
}
static int tells(uint32_t a) { return ld_u32(ld_u32(a) + 0x2c) == MAIN + 0xfd4fc8; }
void frame32_animate(Cpu32 *c) {
    c->f32[0] = f;
    if (more && tells(c->r[4])) told(c->r[4], BEFORE_STEP, NULL, NULL);
}
void frame32_layout(Cpu32 *c) {
    if (!more) return;
    if (tells(c->r[4])) told(c->r[4], AFTER_STEP, NULL, NULL);
    int i = __atomic_fetch_add(&layouts, 1, __ATOMIC_RELAXED);
    if (i < 256) layout[i].a = c->r[4], layout[i].info = c->r[5], layout[i].flag = c->r[8];
}
static void lay_out(Cpu32 *c) {
    int k = layouts < 256 ? layouts : 256;
    for (int i = 0; i < k; i++) {
        uint32_t a = layout[i].a, v = ld_u32(a);
        uint32_t before[256]; int n1 = 0, n2 = 0, t = tells(a);
        if (t) told(a, BEFORE_FRAME, before, &n1);
        c->f32[0] = f; rt32_call(c, ld_u32(v + 0x2c), a, 0, 0, 0);
        if (t) put_off(a, before, &n2);
        rt32_call(c, ld_u32(v + 0x48), a, layout[i].info, layout[i].flag, 0);
        rt32_call(c, MAIN + 0x840c, 0, 0, 0, 0);
        memcpy(at(a + 0xa8), at(c->r[0] + 0x1c0), 8);   // drawn when it carries the number of the frame
    }
}
int frame32_pose(Cpu32 *c) {
    if (!off) return 0;
    rt32_call(c, MAIN + 0x966a28, c->r[4], 0, 0, 0);
    c->r[4] = ld_u32(c->r[13] + 8); c->r[13] += 16;
    return 1;
}
// ---- bones a creature's own code sets once its pose is worked out: the ring of the ship that turns, a head that looks at
// something, as Pikmin do at their leader. A frame between two steps works out the pose alone, so it does to each such
// bone what the step did: `by` is that change, seen from the bone as the pose has it. Which bones these are shows in what
// changed while that code ran, whatever code it was. Parts that turn steadily run their own code instead, by the frame's
// share (frame32_spin).
enum { BONES = 256, BENT = 16384 };
typedef struct { float m[4][3]; } Matrix;           // three axes and the place
static struct { uint32_t bone; Matrix by; } bent[BENT]; static volatile int bends;
static struct { uint32_t creature, bones; int first, n; } owns[4096]; static volatile int owners;
static _Thread_local struct { uint32_t creature, bones; int n; float was[BONES][16]; } placed;   // whose own code runs
static Matrix joined(const Matrix *a, const Matrix *b) {
    Matrix r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 3; j++)
            r.m[i][j] = a->m[0][j] * b->m[i][0] + a->m[1][j] * b->m[i][1] + a->m[2][j] * b->m[i][2] + (i == 3 ? a->m[3][j] : 0);
    return r;
}
static int inverse(const Matrix *a, Matrix *r) {
    const float (*m)[3] = a->m; float c[3][3], size = 0;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            int i1 = (i + 1) % 3, i2 = (i + 2) % 3, j1 = (j + 1) % 3, j2 = (j + 2) % 3;
            c[i][j] = m[i1][j1] * m[i2][j2] - m[i1][j2] * m[i2][j1];
        }
    for (int j = 0; j < 3; j++) size += m[0][j] * c[0][j];
    if (!(fabsf(size) > 1e-12f)) return 0;          // of no size: hidden
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) r->m[i][j] = c[j][i] / size;
    for (int j = 0; j < 3; j++) r->m[3][j] = -(m[3][0] * r->m[0][j] + m[3][1] * r->m[1][j] + m[3][2] * r->m[2][j]);
    return 1;
}
static Matrix matrix(const float *bone) {
    Matrix r;
    for (int i = 0; i < 4; i++) memcpy(r.m[i], bone + 4 * i, 12);
    return r;
}
void frame32_own_end(Cpu32 *c) {                    // r4: the creature
    if (!placed.creature || placed.creature != c->r[4]) return;
    placed.creature = 0;
    const float *now = at(placed.bones); int changed[BONES], n = 0;
    for (int i = 0; i < placed.n; i++) if (memcmp(now + 16 * i, placed.was[i], 64)) changed[n++] = i;
    if (!n) return;
    int o = __atomic_fetch_add(&owners, 1, __ATOMIC_RELAXED), k = __atomic_fetch_add(&bends, n, __ATOMIC_RELAXED);
    if (o >= 4096) return;
    owns[o].creature = c->r[4], owns[o].bones = placed.bones, owns[o].first = k, owns[o].n = 0;
    for (int i = 0; i < n && k + i < BENT; i++) {
        Matrix pose = matrix(placed.was[changed[i]]), set = matrix(now + 16 * changed[i]), back;
        if (!inverse(&pose, &back)) continue;
        int j = k + owns[o].n++;
        bent[j].bone = (uint32_t)changed[i], bent[j].by = joined(&back, &set);
    }
}
void frame32_spin(Cpu32 *c) { c->f32[0] *= f; }
static void bend(Cpu32 *c, uint32_t creature) {
    int o = 0, k = owners < 4096 ? owners : 4096;
    while (o < k && owns[o].creature != creature) o++;
    if (o == k) return;
    uint32_t own = ld_u32(ld_u32(creature) + 0x1b4);
    if (own == MAIN + 0x63f46c || own == MAIN + 0x348ec4) { rt32_call(c, own, creature, 0, 0, 0); return; }
    for (int i = owns[o].first; i < owns[o].first + owns[o].n; i++) {
        float *to = undo32_at(owns[o].bones + 64 * bent[i].bone, 64);
        Matrix pose = matrix(to), now = joined(&pose, &bent[i].by);
        for (int a = 0; a < 4; a++) memcpy(to + 4 * a, now.m[a], 12);
    }
}
int frame32_placed(Cpu32 *c) {
    if (!off) {
        uint32_t creature = c->r[4], model = more ? ld_u32(creature + 0x374) : 0;
        if (!model) return 0;
        rt32_call_aside(c, ld_u32(ld_u32(model) + 0x3c), model, 0, 0, 0);   // in a whole step, where frames lie between
        // the class with a skeleton (+0xe8); in bingo battles some are of the plain one, which ends before that
        uint32_t skeleton = c->r[0] && ld_u32(c->r[0] + 0x10) == MAIN + 0x16b5a4c ? ld_u32(c->r[0] + 0xe8) : 0;
        if (!skeleton) return 0;
        int n = ld_u16(skeleton + 0x28);
        placed.creature = creature, placed.bones = ld_u32(skeleton + 0x10), placed.n = n < BONES ? n : BONES;
        memcpy(placed.was, at(placed.bones), 64 * (size_t)placed.n);
        return 0;
    }
    bend(c, c->r[4]);
    uint32_t sp = c->r[13] + 0x40;
    for (int i = 0; i < 4; i++) c->r[4 + i] = ld_u32(sp + 4 * i);
    c->r[11] = ld_u32(sp + 16); c->r[13] = sp + 24;
    return 1;
}
// What an animation met on the frames between two steps, for the game's code to find at the next step.
static struct { uint32_t a, events, ends; } met[4096]; static volatile int mets;
// nn frame control: +4 frame, +8 speed, +0xC left to go, +0x14 start, +0x18 end, +0x1C at the end, +0x20 state
static void play(uint32_t a) {
    float *p = at(a); uint16_t *ends = (uint16_t *)undo32_at(a + 0x24, 2); *ends = 0;
    uint32_t state = ld_u32(a + 0x20), mode = ld_u32(a + 0x1c);
    if (state > 1) return;
    float v = p[2] * f;
    if (state == 1) {
        if (!(p[3] > 0)) return;
        if (p[3] - v < 0) p[1] += p[3], p[3] = 0;
        else p[3] -= fabsf(v), p[1] += v;
    } else p[1] += v;
    float lo = p[5], hi = p[6];
    if (p[2] == 0) p[1] = p[1] > hi ? hi : p[1] < lo ? lo : p[1];
    else if (p[2] > 0) {
        if (p[1] < hi) return;
        if (mode == 2) p[1] = hi - (p[1] - hi), p[2] = -p[2], *ends = 2;
        else if (mode == 1) p[1] = p[1] - hi + lo, *ends = 2;
        else if (mode == 0) p[1] = hi, *ends = 1;
    } else {
        if (!(p[1] < lo)) return;
        if (mode == 2) p[1] = lo + (lo - p[1]), p[2] = -p[2], *ends = 4;
        else if (mode == 1) p[1] = p[1] - lo + hi, *ends = 4;
        else if (mode == 0) p[1] = lo, *ends = 1;
    }
}
int frame32_animation(Cpu32 *c) {
    if (f == 1 || !moving) return 0;
    uint32_t a = c->r[0], lr = c->r[14], *events = (uint32_t *)undo32_at(a + 0x50, 4);
    uint16_t *ends = (uint16_t *)undo32_at(a + 0x4c, 2);
    uint32_t e = *events, d = *ends;
    play(a + 0x28);
    if (ld_u32(a + 0x20)) rt32_call(c, MAIN + 0xde4520, a, 0, 0, 0);
    if (off) {
        uint32_t ne = ld_u32(a + 0x20) ? *events : 0, nd = *ends;
        if (ne | nd) {
            int i = __atomic_fetch_add(&mets, 1, __ATOMIC_RELAXED);
            if (i < 4096) met[i].a = a, met[i].events = ne, met[i].ends = nd;
        }
        *events = e; *ends = (uint16_t)d;
    } else {
        for (int i = 0, k = mets < 4096 ? mets : 4096; i < k; i++)
            if (met[i].a == a) *events |= met[i].events, *ends |= (uint16_t)met[i].ends;
    }
    c->r[0] = 1; c->r[14] = lr;
    return 1;
}
static int listed(uint32_t head, uint32_t a) {
    for (uint32_t e = ld_u32(head + 4); e != head; e = ld_u32(e + 4)) if (ld_u32(e + 8) == a) return 1;
    return 0;
}
static void poses(Cpu32 *c) {
    uint32_t list = ld_u32(creatures + 0xe4), k = ld_u32(list + 8), *p = undo32_at(ld_u32(list + 4), 4 * k + 4), m = 0;
    for (uint32_t i = 0; i < k; i++)
        if (listed(creatures + 0xb0, p[i]) || listed(creatures + 0xbc, p[i])) p[m++] = p[i];
    *(uint32_t *)undo32_at(list + 8, 4) = m;
    rt32_call(c, MAIN + 0x9a01d8, creatures, 0, list, 0);
}
// ---- steering. A whole step decides where a creature goes and turns it by a part of the way; the other frames of the
// step steer on to the same goal, each by its share. A captain under the stick is steered by the stick as it is on that
// frame.
static struct { uint32_t control, body, creature, face; float to[3], gain; int gone, falls; } drive[4096];
static volatile int drives;
static struct { uint32_t state, creature; int gone; } walk[8]; static volatile int walks;
static _Thread_local int steering;                  // by one of the other frames
static int kept(volatile int *n, int most) { int k = *n; return k < most ? k : most; }
void frame32_walk(Cpu32 *c) {
    if (!more || steering) return;
    int i = __atomic_fetch_add(&walks, 1, __ATOMIC_RELAXED);
    if (i < 8) walk[i].state = c->r[0], walk[i].creature = c->r[1], walk[i].gone = 0;
}
void frame32_state_ends(Cpu32 *c) {
    for (int i = 0, k = kept(&walks, 8); i < k; i++) if (walk[i].state == c->r[7]) walk[i].gone = 1;
}
enum { DRIVE, FACE };
static void steered(Cpu32 *c, int face) {
    if (!more || steering) return;
    int i = __atomic_fetch_add(&drives, 1, __ATOMIC_RELAXED);
    if (i >= 4096) return;
    uint32_t body = ld_u32(c->r[0] + 0x98);
    drive[i].control = c->r[0];
    drive[i].body = body;
    drive[i].creature = body ? ld_u32(body + 0x160) : 0;
    drive[i].face = (uint32_t)face;
    memcpy(drive[i].to, at(c->r[1]), 12); drive[i].gain = c->f32[0]; drive[i].gone = !body;
    drive[i].falls = body && drive[i].to[1] == *at(body + 0x120);   // its height is left to the physics
}
void frame32_drive(Cpu32 *c) {
    uint32_t n, list = camera_list(&n);
    if (!steering && n) swarm32_push(c, ld_u32(list));
    steered(c, DRIVE);
}
void frame32_face(Cpu32 *c) { steered(c, FACE); }
void frame32_drive_turn(Cpu32 *c) { if (f != 1) c->f32[6] = part(c->f32[6]), c->f32[8] *= f; }
void frame32_drive_gain(Cpu32 *c) { if (f != 1) c->f32[6] = part(c->f32[6]); }
void frame32_face_turn(Cpu32 *c) {
    if (f != 1) c->f32[16] = c->f32[0] == c->f32[10] ? part(c->f32[16]) : c->f32[16] * f;
}
// set by other code (a jump, a blow): the steering before it is over
void frame32_velocity(Cpu32 *c) {
    if (!more || steering || c->r[14] == MAIN + 0xb1cc2c) return;
    for (int i = 0, k = kept(&drives, 4096); i < k; i++)
        if (drive[i].body == c->r[0] && drive[i].face != FACE) drive[i].gone = 1;
    for (int i = 0, k = kept(&walks, 8); i < k; i++) if (walk[i].creature == ld_u32(c->r[0] + 0x160)) walk[i].gone = 1;
}
static int lives(uint32_t a) { return listed(creatures + 0xb0, a) || listed(creatures + 0xbc, a); }
static void steer(Cpu32 *c) {
    int kd = kept(&drives, 4096), kw = kept(&walks, 8);
    steering = 1;
    for (int i = 0; i < kw; i++) {
        if (walk[i].gone || !(ld_u16(walk[i].state + 0x58) & 0x10) || !lives(walk[i].creature)) {
            walk[i].gone = 1;
            continue;
        }
        rt32_call(c, MAIN + 0xc4e3b8, walk[i].state, walk[i].creature, 0, 0);
    }
    c->r[13] -= 16;
    uint32_t alive = 0;
    for (int i = 0; i < kd; i++) {
        if (drive[i].gone) continue;
        int walked = 0;
        for (int j = 0; j < kw; j++) walked |= !walk[j].gone && walk[j].creature == drive[i].creature;
        if (walked) continue;
        if (drive[i].creature != alive && !lives(drive[i].creature)) { drive[i].gone = 1; continue; }
        alive = drive[i].creature;
        memcpy(at(c->r[13]), drive[i].to, 12);
        if (drive[i].face != FACE && drive[i].falls) *at(c->r[13] + 4) = *at(drive[i].body + 0x120);
        c->f32[0] = drive[i].gain;
        static const uint32_t how[] = {0xb1c86c, 0xb1c478};
        rt32_call(c, MAIN + how[drive[i].face], drive[i].control, c->r[13], 0, 0);
    }
    c->r[13] += 16;
    steering = 0;
}
// Bodies the game's code puts in their place at each step (held, carried, on the ground) stay there on the other frames
// too, where the physics would let them fall, and one whose velocity it sets gets it again. Of one that also goes by
// its velocity only the height is held. Which these are shows in what changed between the physics of two steps,
// whatever code did it.
typedef struct { uint32_t body; float at[3], v[3]; } Body;
static Body before[4096]; static int befores;
static struct { uint32_t body, creature, set, sets; float to[3], v[3]; int after; } place[4096]; static int places;
static void remember(void) {
    befores = 0;
    if (!world) return;
    uint32_t list = ld_u32(world + 0x218), k = ld_u32(list + 8), p = ld_u32(list + 4);
    befores = k < 4096 ? (int)k : 4096;
    for (int i = 0; i < befores; i++) {
        uint32_t b = ld_u32(p + 4 * (uint32_t)i);
        before[i].body = b;
        memcpy(before[i].at, at(b + 0x104), 12);
        memcpy(before[i].v, at(b + 0x11c), 12);
    }
}
static void compare(int after) {
    uint32_t list = ld_u32(world + 0x218), k = ld_u32(list + 8), p = ld_u32(list + 4);
    for (uint32_t i = 0, j = 0; i < k && places < 4096; i++) {
        uint32_t b = ld_u32(p + 4 * i), set = 0, sets = 0;
        if (j >= (uint32_t)befores || before[j].body != b)
            for (j = 0; j < (uint32_t)befores && before[j].body != b; j++) {
        }
        if (j >= (uint32_t)befores) continue;       // new
        const float *to = at(b + 0x104), *v = at(b + 0x11c);
        for (int m = 0; m < 3; m++)
            set |= (uint32_t)(to[m] != before[j].at[m]) << m, sets |= (uint32_t)(v[m] != before[j].v[m]) << m;
        j++;
        if (!(set | sets)) continue;
        place[places].body = b;
        place[places].creature = ld_u32(b + 0x160);
        place[places].set = set;
        place[places].sets = sets;
        place[places].after = after;
        memcpy(place[places].to, to, 12); memcpy(place[places++].v, v, 12);
    }
}
void frame32_simulated(Cpu32 *c) { (void)c; if (more && !off && world) remember(); }
static int again;                                   // not the first of the frames between two steps
static int steers(uint32_t body) {                  // and goes on from the speed the frame before gave it
    uint32_t creature = ld_u32(body + 0x160);
    for (int i = 0, k = kept(&walks, 8); i < k; i++) if (!walk[i].gone && walk[i].creature == creature) return 1;
    for (int i = 0, k = kept(&drives, 4096); i < k; i++)
        if (!drive[i].gone && drive[i].face != FACE && drive[i].body == body) return 1;
    return 0;
}
static void put(Cpu32 *c, int after) {
    steering = 1;
    c->r[13] -= 16;
    for (int i = 0; i < places; i++) {
        if ((after && !place[i].after) || !lives(place[i].creature)) continue;
        uint32_t b = place[i].body; const float *was = at(b + 0x104); float *v = at(b + 0x11c), *to = at(c->r[13]);
        if (!again || !steers(b)) for (int j = 0; j < 3; j++) if (place[i].sets >> j & 1) v[j] = place[i].v[j];
        int goes = fabsf(v[0]) + fabsf(v[2]) > 1;
        if (!place[i].set) continue;
        for (int j = 0; j < 3; j++) to[j] = place[i].set >> j & 1 && (j == 1 || !goes) ? place[i].to[j] : was[j];
        rt32_call(c, MAIN + 0xe8e17c, b, c->r[13], 0, 0);
    }
    c->r[13] += 16;
    steering = 0;
}
// Working the poses out moves some bodies, which the creatures' own code then puts right at a whole step.
static void poses_only(Cpu32 *c) {
    static struct { uint32_t body; uint8_t state[0x34]; } was[4096];
    uint32_t list = ld_u32(world + 0x218), k = ld_u32(list + 8), p = ld_u32(list + 4);
    if (k > 4096) k = 4096;
    for (uint32_t i = 0; i < k; i++)
        was[i].body = ld_u32(p + 4 * i), memcpy(was[i].state, at(was[i].body + 0x104), sizeof was[i].state);
    poses(c);
    for (uint32_t i = 0; i < k; i++) memcpy(at(was[i].body + 0x104), was[i].state, sizeof was[i].state);
}
// the players' pads (+0x210 the sticks) copy a controller's, whose number is at +0x254
static void sticks(void) {
    if (kern32_lockstep && sync32_player() < 0) return;
    uint32_t table = ld_u32(MAIN + 0x189de18);
    for (uint32_t i = 0; table && i < 2; i++) {
        uint32_t pad = table + 0x10 + 0x4f0 * i, from = ld_u32(pad + 0x238);
        if (!from || !ld_u8(pad + 0x23c) || memcmp(at(pad + 0x210), at(from + 0x210), 16)) continue;
        uint32_t id = ld_u32(from + 0x254); int32_t was[4], now[4]; if (id > 1) continue;
        // online the frames go where the next step will: what the stick does now counts some steps later
        if (!kern32_lockstep) input32_sticks((int)id, was, now);
        else if (!sync32_next_sticks((int)id, was, now)) continue;
        for (int k = 0; k < 4; k++) if (now[k] != was[k]) at(pad + 0x210)[k] = (float)now[k] / 32767;
    }
}
void frame32_effects(Cpu32 *c) {
    c->f32[0] *= f;
}
// An effect may keep a particle on show by adding one a step that lives a step. The glow of an idle Pikmin is one the
// game asks for at each step. A step is seldom a whole number of frames, so a particle is born at the time it was due,
// which lies between two frames, and not at the frame that adds it. Then the old one ends on the frame that brings the new one, without a gap or both at once.
// TIE is less than the times of two frames can differ by: what falls due on a frame but for rounding does so.
#define TIE 0.01f
static int fine(void) { return more && (off || !kern32_lockstep); }   // a step in lockstep is the game's own
void frame32_birth_due(Cpu32 *c) { if (fine() && fabsf(c->f32[0] - c->f32[2]) < TIE) c->f32[0] = c->f32[2]; }
// A light of an effect may be a particle that lives one step, with a new one each step: the light under the ship is. The
// game shows each at its birth only, as frames between two steps would not: its size and brightness go on with its age.
// Such an emitter makes a whole step on every frame, and `ahead` is how far that has put its time before the true one,
// which its curves go by. Not one that fades out (r3, +0x424) or that is asked for its particles (+0xa of its set).
static struct { uint32_t emitter, id; float ahead, shown; } fast[1024];
static int each_step(Cpu32 *c) {
    uint32_t e = c->r[4], what = ld_u32(e + 0x88);
    if (ld_u32(what + 0x8b8) != 1 || ld_u32(what + 0x8bc) || ld_u32(what + 0x808) || ld_u8(what + 0x7f0)) return 0;
    return !c->r[3] && !ld_u8(e + 0x424) && !ld_u8(ld_u32(e + 0x74) + 0xa) && fabsf(c->f32[16] / f - 1) < 0.001f;
}
void frame32_emitter_curve(Cpu32 *c) {              // s0: the time of the emitter r4
    uint32_t e = c->r[4], i = e / 0x5d0 % 1024;     // the size of one
    if (more && fast[i].emitter == e && fast[i].id == ld_u32(e + 0x14)) c->f32[0] -= fast[i].shown;
}
// An emitter's time (+0x44) is that of the end of its last frame (+0x48 its length), and the picture shows the start.
// After a whole step the next picture is not a step later but by its own length.
void frame32_emitter(Cpu32 *c) {
    if (more) {
        uint32_t e = c->r[4], i = e / 0x5d0 % 1024; int now = each_step(c), mine = fast[i].emitter == e && fast[i].id == ld_u32(e + 0x14);
        if (now && !mine) fast[i].emitter = e, fast[i].id = ld_u32(e + 0x14), fast[i].ahead = 0, mine = 1;
        // in lockstep a step is whole, and the frames after it are undone
        if (mine) fast[i].shown = !kern32_lockstep ? fast[i].ahead : now && off ? 1 - f : 0;
        if (now) fast[i].ahead += 1 - f, c->f32[16] = 1;
    }
    if (off && kern32_lockstep) { float *e = at(c->r[4] + 0x44); e[0] += c->f32[16] - e[1]; }
}
static _Thread_local float birth_frame;             // emitter: +0x44 its time, +0x48 the length of its frame
static void birth(uint32_t emitter, float over) {
    float *time = at(emitter + 0x44);
    birth_frame = *time;
    if (fine()) *time -= over + TIE / 2;
}
void frame32_birth(Cpu32 *c) { birth(c->r[9], c->f32[18]); }
void frame32_born(Cpu32 *c) { *at(c->r[9] + 0x44) = birth_frame; }
void frame32_birth_asked(Cpu32 *c) { birth(c->r[4], late); }
void frame32_born_asked(Cpu32 *c) { *at(c->r[4] + 0x44) = birth_frame; }
// This way of drawing asks for the age at the end of the frame, the others and the shaders for the one at its start.
void frame32_particle_age(Cpu32 *c) { if (fine()) c->f32[2] -= *at(c->r[4] + 0x48); }
// ---- the throw cursor. The stick moves a place that keeps its way from the captain (+4 of the aim, from the captain
// at +0); the game lays it on the ground (+0x10), casts a ray at it to what the captain points at, and finds that on
// the screen (+0xBC of the cursor). The other frames do the same with their captain and camera. What the cursor counts
// or remembers stays as the whole step left it.
static struct { uint32_t aim, gyro, on, cursor, view, proj, a, b; int seen, free, shown; } aims[4]; static int aimed;
static uint32_t cursor;
// The mouse points, as the gyro of a controller does: its way moves the place itself, seen from the camera, on every
// frame, as far as the captain throws. It turns the camera (frame32_look) while B_LOOK is held, or as mouse_aim and
// B_MOUSE say.
//
// The game also lets the stick that walks push the cursor, ahead of the captain. Once the mouse has moved, the cursor is
// the mouse's alone, until a gamepad is used: it goes along with the captain and stays where it is on the screen, so it
// turns with the camera. Who never touches the mouse aims by walking, as with a gamepad.
#define POINT_UNITS 0.35f                           // of the world for a count of the mouse
//
// Online the mouse's way is part of what the players exchange for each step, and both machines move both cursors by it.
// The frames between two steps go the way of the next one, and what they did is forgotten with them (`ahead`).
// the cursor a mouse has, where the camera looked then, and its way from the captain
typedef struct { uint32_t aim, step; float x, z, tilt, way[2]; } Held;
static Held held[2], ahead[2];
static uint32_t whole_steps;
static int again;
enum { MOUSE_TURNS, MOUSE_AIMS, MOUSE_VIEW };       // mouse_aim in alph.ini: the camera, the cursor, both as one
int frame32_pointing(void) {
    static int is, once, presses;
    static unsigned seen;
    if (!once || seen != cfg_version()) {
        const char *v = cfg_get("TOTK_MOUSE_AIM");
        int now = !v || !*v ? MOUSE_AIMS : atoi(v);
        if (!once || now != is) presses = input_mouse_presses();   // a new setting counts as it is written
        once = 1, seen = cfg_version(), is = now;
    }
    if (!(input_mouse_presses() - presses & 1)) return is;
    return is == MOUSE_AIMS ? MOUSE_VIEW : MOUSE_AIMS;
}
static int between(void) { return off && kern32_lockstep; }
// The mouse turns the camera itself, not by way of the right stick, which has a dead zone, a speed limit and a camera
// that follows it late: each count is an angle, whole on the frame that has it.
//
// The camera object (+0xE74 of the camera) keeps the direction from what it looks at to its eye several times, as it
// follows its target: +0 from, +0xC to, +0x18 shown, +0x24 and +0x44 followed, +0x3C0 and +0x3CC the last two results.
// Turning them all by one angle turns the picture by it and leaves whatever the camera is doing as it was. The game has
// no such state for the angle up and down, only a fixed one for each distance: `tilt` is what the mouse adds to it.
#define LOOK_TURN 0.0013962634f                     // radians a count: 0.08 degrees
#define LOWEST 0.21f                                // of the eye above what it looks at, in radians: 12 degrees
#define HIGHEST 1.48f                               // and 85; straight down it would not know which way is up
static struct { uint32_t camera; float tilt; } tilted[2], tilted_ahead[2];
// Sine and cosine from the tangent of half the angle, by sums and products alone: both machines need the same bits.
static void angle(float a, float *co, float *si) {
    float h = a / 2, q = h * h, t = h * (1 + q * (1 / 3.0f + q * (2 / 15.0f + q * (17 / 315.0f)))), n = 1 + t * t;
    *co = (1 - t * t) / n, *si = 2 * t / n;
}
static int camera_of(uint32_t camera) {             // the player with this camera and a mouse for it, or -1
    uint32_t n, list = camera_list(&n);
    for (int i = 0; i <= (sync32_player() >= 0) && (uint32_t)i < n; i++)
        if (ld_u32(list + 0x28 * (uint32_t)i) == camera) return i;
    return -1;
}
void frame32_look(Cpu32 *c) {
    uint32_t camera = c->r[4], dir = ld_u32(camera + 0xe74);
    int who = camera_of(camera), me = sync32_player() >= 0 ? sync32_player() : 0;
    if (who < 0) return;
    // +0xC of its state: 0 where the eye goes by direction and angle. A mission opens with a view of its own, which the
    // game keeps until the right stick is used: there the mouse is that stick, and turns the camera from then on.
    int led = swarm32_controls(who), mine = led && !ld_u32(ld_u32(camera + 0x13d4) + 0xc);
    if (tilted[who].camera != camera) tilted[who].camera = camera, tilted[who].tilt = 0;
    tilted_ahead[who] = between() && tilted_ahead[who].camera == camera && again ? tilted_ahead[who] : tilted[who];
    if (who == me && led) input_look_want(frame32_pointing() != MOUSE_AIMS, !mine);
    if (!mine) return;
    float way[2];
    if (sync32_player() >= 0) sync32_look(who, way);
    else if (!kern32_lockstep) input_look_take(way);
    else return;
    float share = between() ? f : 1;
    (between() ? tilted_ahead : tilted)[who].tilt += way[1] * share * LOOK_TURN;
    if (way[0] == 0 || !dir) return;
    float co, si;
    angle(way[0] * share * LOOK_TURN, &co, &si);
    static const uint16_t kept_at[] = {0, 0xc, 0x18, 0x24, 0x44, 0x3c0, 0x3cc};
    for (size_t i = 0; i < sizeof kept_at / sizeof *kept_at; i++) {
        float *v = at(dir + kept_at[i]), x = v[0], z = v[2];
        v[0] = x * co - z * si, v[2] = z * co + x * si;
    }
}
void frame32_tilt(Cpu32 *c) {
    int who = camera_of(c->r[4]);
    if (who < 0 || tilted[who].camera != c->r[4]) return;
    float *tilt = &(between() ? tilted_ahead : tilted)[who].tilt, own_angle = c->f32[16];
    if (*tilt == 0) return;
    float low = fminf(LOWEST, own_angle), high = fmaxf(HIGHEST, own_angle), sum = own_angle + *tilt;
    c->f32[16] = sum < low ? low : sum > high ? high : sum;
    *tilt = c->f32[16] - own_angle;                 // so that the way back starts at once
}
// The cursor keeps its place in the view while the mouse tilts it: the ground there is farther from the captain, who is
// about in the middle, the flatter the camera looks. way: from the captain, ahead and across; sn, cs: of the camera's
// angle; far: from its eye to the captain; from: the angle's change since the cursor was put there.
#define REACH 400.0f                                // the game's own limit
static float ground(float sn, float cs, float far, float up) {   // how far ahead the view meets it, up from the middle
    float n = sn - up * cs;
    return n * REACH > up * far ? up * far / n : REACH;
}
static void tilt_way(float way[2], float sn, float cs, float far, float from) {
    float co, si;
    angle(from, &co, &si);
    float was_sn = sn * co - cs * si, was_cs = cs * co + sn * si, was = far + way[0] * was_cs;
    if (was < far * 0.1f) return;
    way[0] = ground(sn, cs, far, way[0] * was_sn / was);
    way[1] *= (far + way[0] * cs) / was;
}
// Where the view keeps the cursor when the mouse only turns it: this far above the middle of the picture, as a tangent.
#define VIEW_UP 0.09f
#define VIEW_TAKES 0.3f                             // of the way there in a step, after it was elsewhere
void frame32_aim_speed(Cpu32 *c) {                  // r4 the aim; s16, s18, s20 the stick's way, s22 its speed
    c->f32[22] *= f;
    float *a = at(c->r[4]), way[2];
    uint32_t leader = ld_u32(c->r[4]);
    int online = sync32_player() >= 0, me = online ? sync32_player() : 0, who = swarm32_player_of(leader);
    uint32_t n, list = camera_list(&n);
    if (who < 0 || who > online || (uint32_t)who >= n) return;
    Held *h = between() ? &ahead[who] : &held[who];
    if (who == me && frame32_pointing()) input_pointer_want();
    int mouse;
    if (online) mouse = sync32_point(who, way);
    else if ((mouse = kern32_lockstep ? 0 : frame32_pointing())) input_pointer_take(way), mouse = input_kbm_last() ? mouse : 0;
    if (!mouse) { h->aim = 0; if (!between()) ahead[who] = *h; return; }
    uint32_t camera = ld_u32(list + 0x28 * (uint32_t)who);
    const float *eye = at(camera + 0x6c), *to = at(camera + 0x78);
    float x = to[0] - eye[0], z = to[2] - eye[2], l = sqrtf(x * x + z * z);   // no hypotf: both machines need the same bits
    float share = between() ? f : 1, ahead_by = -way[1] * share * POINT_UNITS, across = way[0] * share * POINT_UNITS;
    if (!(l > 0)) return;
    x /= l, z /= l;
    int moved = way[0] != 0 || way[1] != 0;
    if (moved || h->aim || mouse == MOUSE_VIEW) {
        float y = eye[1] - to[1], far = sqrtf(l * l + y * y), tilt = (between() ? tilted_ahead : tilted)[who].tilt;
        if (h->aim == c->r[4] && whole_steps - h->step < 4) {
            // not where the game has it: the button for the camera behind the leader throws it as far as it goes
            float same = h->x * x + h->z * z, turned = h->x * z - h->z * x, ax = h->way[0], az = h->way[1];
            a[1] = ax * same - az * turned, a[3] = ax * turned + az * same;
        } else h->tilt = tilt;
        if (tilt != h->tilt || mouse == MOUSE_VIEW) {
            float at_now[2] = {a[1] * x + a[3] * z, a[3] * x - a[1] * z};
            if (tilt != h->tilt) tilt_way(at_now, y / far, l / far, far, tilt - h->tilt);
            if (mouse == MOUSE_VIEW) {
                float k = part(VIEW_TAKES);
                at_now[0] += (ground(y / far, l / far, far, VIEW_UP) - at_now[0]) * k, at_now[1] -= at_now[1] * k;
            }
            a[1] = x * at_now[0] - z * at_now[1], a[3] = z * at_now[0] + x * at_now[1];
        }
        h->aim = c->r[4], h->step = whole_steps, h->x = x, h->z = z, h->tilt = tilt;
        c->f32[22] = 0;
    }
    if (moved) a[1] += x * ahead_by - z * across, a[3] += z * ahead_by + x * across;
    float way_long = sqrtf(a[1] * a[1] + a[3] * a[3]);
    if (h->aim && way_long > REACH) a[1] *= REACH / way_long, a[3] *= REACH / way_long;
    h->way[0] = a[1], h->way[1] = a[3];
    if (!between()) ahead[who] = *h;
}
// Walking halves the reach, which would pull the cursor in, but not for who aims with motion controls (r0). Nor here.
void frame32_aim_reach(Cpu32 *c) {
    for (int i = 0; i < 2; i++) if (c->r[4] && (between() ? ahead : held)[i].aim == c->r[4]) c->r[0] = 1;
}
void frame32_aim(Cpu32 *c) {
    if (off || !more || aimed == 4) return;
    memset(&aims[aimed], 0, sizeof *aims);
    aims[aimed].aim = c->r[0], aims[aimed].gyro = c->r[1], aims[aimed].on = c->r[2]; aimed++;
}
void frame32_aim_seen(Cpu32 *c) {
    if (!off && aimed && c->r[0] + 0x700 == aims[aimed - 1].aim) aims[aimed - 1].seen = 1;
}
void frame32_aim_screen(Cpu32 *c) {
    if (off || !aimed || c->r[14] != MAIN + 0xcaae18) return;
    uint32_t *s = (uint32_t *)(uintptr_t)c->r[13]; int i = aimed - 1;
    if (c->r[4] + 0x700 != aims[i].aim) return;
    aims[i].free = 1, aims[i].cursor = c->r[8], aims[i].view = c->r[3];
    aims[i].proj = s[0], aims[i].a = s[1], aims[i].b = s[2];
}
void frame32_cursor(Cpu32 *c) {
    if (!cursor) cursor = c->r[0];
    if (!off) for (int i = 0; i < aimed; i++) if (aims[i].cursor == c->r[0]) aims[i].shown = 1;
}
static void aim(Cpu32 *c) {
    for (int i = 0; i < aimed; i++) {
        if (!aims[i].free || !aims[i].shown) continue;
        uint32_t cur = aims[i].cursor, sp = c->r[13]; static uint8_t was[0x3d4];
        rt32_call(c, MAIN + 0xcab504, aims[i].aim, aims[i].gyro, aims[i].on, 0);
        memcpy(was, at(cur), sizeof was);
        c->r[13] = sp - 48;
        float *p = at(sp - 32); uint32_t *s = (uint32_t *)undo32_at(sp - 48, 48);
        uint32_t control = aims[i].aim - 0x700;
        memcpy(p, at(aims[i].aim + 0x10), 12);
        // what the captain points at (+4): forgotten and found again
        rt32_call(c, MAIN + 0xc9d2b8, control + 4, 0, 0, 0);
        rt32_call(c, MAIN + 0xca8950, control, sp - 32, 0, 0);
        if (aims[i].seen) rt32_call(c, MAIN + 0xca9008, control, sp - 32, 0, 0);
        s[0] = aims[i].proj, s[1] = aims[i].a, s[2] = aims[i].b;
        rt32_call(c, MAIN + 0xca5ae4, cur + 0xbc, 0, sp - 32, aims[i].view);
        c->r[13] = sp;
        rt32_call(c, MAIN + 0xa8f688, 0, ld_u32(cur + 0x10c), 0, 0);
        uint8_t *now = undo32_at(cur, 0x3d4);                // of all this, keep only where the cursor lies
        memcpy(was + 0xc8, now + 0xc8, 12), memcpy(was + 0x110, now + 0x110, 24), memcpy(was + 0x350, now + 0x350, 48);
        memcpy(now, was, sizeof was);
    }
}
// Lockstep: a step comes every thirtieth of a second and a frame between when its own time has come, as many of them as
// the machine can show. cost[0] is what the frame of a step takes without waiting, cost[1] one between.
static uint64_t idle_ns;
void frame32_idle(uint64_t ns) { __atomic_fetch_add(&idle_ns, ns, __ATOMIC_RELAXED); }
#define STEP_NS 33333333ull
static int undone_frame(double *due) {
    static uint64_t step_at, last, idle; static double cost[2]; static int kind, all = -1;
    uint64_t now = plat_now_ns(), waited = __atomic_load_n(&idle_ns, __ATOMIC_RELAXED);
    double ms = (double)(int64_t)(now - last - (waited - idle)) / 1e6;
    if (last && ms > 0 && ms < 200) cost[kind] += (ms - cost[kind]) * (cost[kind] ? 0.1 : 1);
    double fit = cost[1] > 0 ? (STEP_NS / 1e6 * 0.94 - cost[0]) / cost[1] : 1;
    if (all < 0) all = getenv("ALPH_ALL_FRAMES") != NULL;   // tests: every frame of the rate, in slow motion if need be
    length = all ? 30 / frame32_rate() : fmax(30 / frame32_rate(), 1 / (1 + fmax(fit, 0)));
    if (!step_at || all) step_at = now;
    int is = *due < 1 - length * (all ? 1e-6 : 0.5);
    if (is && now > step_at + STEP_NS) is = 0, *due = 1;                // no time for it
    if (!is && !undo32_now()) cost[1] *= 0.98;                          // none was shown: try again some time
    if (is && !undo32_now() && !undo32_begin()) is = 0, *due = 1;       // a level loads
    if (!is && undo32_now()) undo32_end();
    uint64_t when = step_at + (is ? (uint64_t)(fmin(*due, 1) * STEP_NS) : STEP_NS);
    now = plat_now_ns();
    if (!all && when > now) plat_sleep_ns(when - now), now = plat_now_ns();
    if (!is) step_at = now > when + STEP_NS ? now : when, *due = 1;
    last = now, idle = __atomic_load_n(&idle_ns, __ATOMIC_RELAXED), kind = is;
    return is;
}
// Without lockstep: how much of a step the next frame is. At the rate asked for, always the same. A machine that cannot
// show that many gets longer frames, as long as they take, so that the game keeps its speed; only below 30 a second does
// it slow down, as on the console. `behind` is what the clock is ahead of the game, in steps.
static double frame_length(void) {
    static uint64_t last; static double usual, behind; static int all = -1;
    double least = 30 / frame32_rate();
    if (all < 0) all = getenv("ALPH_ALL_FRAMES") != NULL;
    uint64_t now = plat_now_ns(); double took = (double)(now - last) / STEP_NS;
    int first = !last;
    last = now;
    if (all || first || took > 6) { usual = least, behind = 0; return least; }   // it loaded something
    usual += (fmin(took, 2) - usual) * 0.1;
    behind = fmin(fmax(behind + took - length, -0.5), 1);
    if (usual < least * 1.03 && behind < least) return least;
    return fmin(fmax(usual + behind * 0.1, least), 1);
}
int frame32_calc(Cpu32 *c) {
    static double due; static int64_t steps; static int first;
    if (!length) {
        double hz = frame32_rate();
        more = hz > 0;
        length = more ? 30 / hz : 1;
        f = (float)length;
        due = 1;
    }
    // A level that ends takes its physics, creatures and cameras with it, and their memory goes to the next one.
    if (world && ld_u32(THE_WORLD) != world) world = creatures = 0, own = own_cameras = 0, befores = places = 0;
    // a whole step whenever a thirtieth of a second is full: at 144 frames a second after 4 frames or 5
    if (more && kern32_lockstep) off = undone_frame(&due), f = off ? (float)length : 1;
    else {
        if (more) length = frame_length(), f = (float)length;
        off = more && due < 1 - 1e-6;
    }
    if (!off) whole_steps++;
    if (!off) due -= 1, first = 1, late = (float)due;
    due += length;
    if (!off && more && !kern32_lockstep) input_script_step(steps++);
    again = off && !first;
    if (off && first) { first = 0; mets = 0; if (own && world) compare(1); }
    if (!off) {
        swarm32_step();
        remember();
        own = 0;
        own_cameras = 0;
        layouts = 0;
        aimed = 0;
        drives = walks = places = bends = owners = 0;
        if (more) world = 0;
        return 0;
    }
    uint32_t r0 = c->r[0];
    sticks();
    if (own_cameras && ld_u32(THE_CAMERAS) == cameras) rt32_call(c, MAIN + 0xd63c4c, cameras, 0, 0, 0);
    if (own && creatures) put(c, 0), steer(c);
    if (own && world && creatures) poses_only(c);
    if (own && world) { rt32_call(c, MAIN + 0xe99784, world, 0, 0, 0); if (creatures) put(c, 1); }
    // what the game readies of each creature for the picture: whether it is seen, and the matrices effects follow
    if (own && creatures) rt32_call(c, MAIN + 0x9a0820, creatures, 0, 0, 0);
    if (own && creatures) aim(c);
    lay_out(c);
    c->r[0] = r0;
    return 1;
}

// The squad pushed about, as with the C stick in Pikmin 1 and 2; Pikmin 3 has nothing of the kind. While a leader is under
// control the bindings SQUAD_LEFT.. (by default a finger on the touchpad, or the arrow keys) push the Pikmin that follow
// them, seen from the camera, up to REACH from the leader; let go, they come back as they always do. While SQUAD is held
// (the right stick pressed in, G) the right stick and the mouse do it, and with squad_stick = 1 in alph.ini the right
// stick does unless SQUAD is held.
//
// It is taken before the game reads the controller. Each step the game tells which Pikmin follow whom
// (swarm32_follower) and which pad a leader has (swarm32_leader); where such a Pikmin wants to go is then replaced as it
// is handed to its body (swarm32_push).
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "input.h"
#include "runtime32.h"
#include "services32.h"
#include "undo32.h"

enum { STICK_R_WAYS = 15 << 20, MOST = 256 };
#define REACH 180.0f                                       // a squad of 100 is about 60 across
#define SPEED 170.0f                                       // a little faster than a leader walks (150)
#define PAD_TABLE (0x02000000u + 0x189de18)
static float *at(uint32_t a) { return (float *)(uintptr_t)a; }

static int by_stick(void) {
    static int is, once;
    static unsigned seen;
    if (!once || seen != cfg_version()) {
        const char *v = cfg_get("TOTK_SQUAD_STICK");
        once = 1, seen = cfg_version(), is = v && atoi(v);
    }
    return is;
}
static struct { float x, y; uint32_t leader; int age; } player[2] = {{.age = 100}, {.age = 100}};   // age: steps since the game last had them lead
static struct { uint32_t pikmin, leader; } follow[2][MOST];          // of this step and the one before
static volatile int follows[2]; static int now;

// Who controls a leader, also while it whistles, throws or falls, when the game does not ask for its pad; else -1.
int swarm32_player_of(uint32_t leader) {
    int who = -1;
    for (int i = 0; i < 2; i++)
        if (leader && player[i].leader == leader && (who < 0 || player[i].age < player[who].age)) who = i;
    return who;
}

// s: left x, y, right x, y
void swarm32_input(int who, uint64_t *buttons, int32_t s[4]) {
    float way[2];
    int held = input_squad(who, way), mouse = !who && input_kbm_last();
    player[who].x = player[who].y = 0;
    if (kern32_lockstep || player[who].age > 4) {          // no squad to push, or both machines would have to agree on
        if (way[0] != 0 || way[1] != 0)                    // it: another right stick, for a map or the camera
            s[2] = (int32_t)(way[0] * 32767), s[3] = (int32_t)(way[1] * 32767);
        return;
    }
    if (mouse ? held : held != by_stick()) {
        float x = (float)s[2] / 32767, y = (float)s[3] / 32767;
        if (hypotf(x, y) > hypotf(way[0], way[1])) way[0] = x, way[1] = y;
        s[2] = s[3] = 0;
        *buttons &= ~(uint64_t)STICK_R_WAYS;
    }
    player[who].x = way[0], player[who].y = way[1];
}
void swarm32_step(void) {
    now ^= 1;
    follows[now] = 0;
    for (int i = 0; i < 2; i++) if (player[i].age < 100) player[i].age++;
}
void swarm32_leader(Cpu32 *c) {                            // r11 the pad, r10 where the leader is kept
    uint32_t table = ld_u32(PAD_TABLE), i = table ? (c->r[11] - table - 0x10) / 0x4f0 : 9;
    if (undo32_now()) return;                              // a frame of this machine alone
    if (i < 2) player[i].leader = ld_u32(c->r[10]), player[i].age = 0;
}
int swarm32_controls(int i) { return player[i].leader && player[i].age <= 2; }
void swarm32_follower(Cpu32 *c) {                          // r5 a Pikmin of a squad, r0 its leader
    if (!c->r[0] || kern32_lockstep) return;
    int i = __atomic_fetch_add(&follows[now], 1, __ATOMIC_RELAXED);
    if (i < MOST) follow[now][i].pikmin = c->r[5], follow[now][i].leader = c->r[0];
}
int swarm32_push(Cpu32 *c, uint32_t camera) {               // r0 steers a body (+0x98), r1 the velocity it is to have
    uint32_t body = ld_u32(c->r[0] + 0x98), own = c->r[0] + 0x88;
    if (kern32_lockstep || !body || !camera) return 0;
    uint32_t who = ld_u32(body + 0x160), leader = 0;
    for (int h = 0; h < 2 && !leader; h++)
        for (int i = 0, k = follows[h] < MOST ? follows[h] : MOST; i < k && !leader; i++)
            if (follow[h][i].pikmin == who) leader = follow[h][i].leader;
    if (!leader) return 0;
    for (int i = 0; i < 2; i++) {
        if (player[i].leader != leader || player[i].age > 2) continue;
        float x = player[i].x, y = player[i].y, tilt = hypotf(x, y);
        if (tilt < 0.15f) return 0;
        const float *eye = at(camera + 0x6c), *to = at(camera + 0x78);
        float fx = to[0] - eye[0], fz = to[2] - eye[2], l = hypotf(fx, fz);
        if (!(l > 0)) return 0;
        fx /= l, fz /= l;
        float vx = (fx * y - fz * x) * SPEED, vz = (fz * y + fx * x) * SPEED;
        uint32_t lead = ld_u32(leader + 0x4c0);            // the leader's matrix, by columns (+0x510: 1) or rows (2)
        const float *m = lead ? at(lead) : 0, *p = at(body + 0x104);
        if (!m) return 0;
        int rows = ld_u32(leader + 0x510) == 2;
        float dx = p[0] - (rows ? m[3] : m[12]), dz = p[2] - (rows ? m[11] : m[14]);
        float d = hypotf(dx, dz), out = d > 0 ? (vx * dx + vz * dz) / d : 0;
        if (d > REACH && out > 0) vx -= out * dx / d, vz -= out * dz / d;   // along the edge, not over it
        // what r1 points at may be shared; +0x88 is this one's copy of it
        float up = at(c->r[1])[1];
        at(own)[0] = vx, at(own)[1] = up, at(own)[2] = vz;
        c->r[1] = own;
        return 1;
    }
    return 0;
}

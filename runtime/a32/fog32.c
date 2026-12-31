// The map of the ground explored so far, in lockstep. The game lets the GPU draw it, a round brush at each captain in
// every frame, copies the picture back, and shows what stands on a cleared spot. Two makes of GPU do not round alike, and
// one spot that only one machine takes for cleared makes the two games differ. So in lockstep the game reads a map that is
// computed here, from the same places; the GPU's is the one that is seen.
//
// The map object (recomp/a32/screen.py lists the places in the code that use it): the ground it covers +0xB8 (x0 x1 z0 z1,
// each pair in either order), its size in dots +0x128, a flag to clear it +0x890, the colour of that +0x8E8, the brush's
// width +0xA00. Its buffer holds rows from z1 up to z0 of 4 bytes a dot, of which the game reads the first: 255 is fog.
#include <math.h>
#include <string.h>

#include "platform/platform.h"
#include "runtime32.h"
#include "services32.h"
#include "undo32.h"

#define FOG_ADDR 0x64000000u                               // after the movies' (movie32.c), where the guest's code can read
#define FOG_MAX (1u << 20)                                 // dots
// The brush clears all within CLEAR of its middle and nothing beyond EDGE, in parts of its width.
#define CLEAR (355.0f / 1200)
#define EDGE (575.0f / 1200)

static uint32_t map, buffer;                               // whose map this is: the game has one at a time
static float last[2];

static uint8_t *dots(void) { return (uint8_t *)(uintptr_t)FOG_ADDR; }
static float number(uint32_t at) {
    float f;
    memcpy(&f, (void *)(uintptr_t)at, 4);
    return f;
}
static uint32_t size_of(uint32_t m, uint32_t *w, uint32_t *h) {
    *w = ld_u32(m + 0x128), *h = ld_u32(m + 0x12C);
    return *w && *h && *w <= FOG_MAX / *h ? *w * *h : 0;
}

static int take(uint32_t m) {                              // starts a map; 0 if it is of a size that cannot be
    uint32_t w, h, n = size_of(m, &w, &h);
    static int reserved;
    if (!n) return 0;
    if (!reserved) {
        if (!plat_mem_reserve(FOG_ADDR, FOG_MAX * 4, 0) || !plat_mem_commit(FOG_ADDR, FOG_MAX * 4))
            rt32_fatal("lockstep: the map's addresses are taken");
        reserved = 1;
    }
    map = m, last[0] = last[1] = NAN;
    return 1;
}
void fog32_buffer(Cpu32 *c) { buffer = c->r[0] + c->r[6]; }
void fog32_loaded(Cpu32 *c) {
    uint32_t w, h;
    if (!kern32_lockstep || !take(c->r[8])) return;
    memcpy(dots(), (void *)(uintptr_t)buffer, size_of(map, &w, &h) * 4);
}

void fog32_brush(Cpu32 *c) {
    uint32_t m = c->r[0], w, h;
    if (!kern32_lockstep || undo32_now() || !size_of(m, &w, &h)) return;
    if (m != map || *(uint8_t *)(uintptr_t)(m + 0x890)) {
        if (!take(m)) return;
        memset(dots(), number(m + 0x8E8) >= 0.5f ? 255 : 0, w * h * 4);
    }
    float x = number(c->r[2]), z = number(c->r[2] + 4), wide = number(m + 0xA00);
    float x0 = fminf(number(m + 0xB8), number(m + 0xBC)), x1 = fmaxf(number(m + 0xB8), number(m + 0xBC));
    float z0 = fminf(number(m + 0xC0), number(m + 0xC4)), z1 = fmaxf(number(m + 0xC0), number(m + 0xC4));
    if ((x == last[0] && z == last[1]) || !(x1 > x0) || !(z1 > z0) || !(wide > 0)) return;
    last[0] = x, last[1] = z;
    float dx = (x1 - x0) / (float)w, dz = (z1 - z0) / (float)h, reach = wide * EDGE;
    int left = (int)fmaxf(0, (x - reach - x0) / dx), right = (int)fminf((float)w - 1, (x + reach - x0) / dx);
    int low = (int)fmaxf(0, (z - reach - z0) / dz), high = (int)fminf((float)h - 1, (z + reach - z0) / dz);
    for (int j = low; j <= high; j++) {
        uint8_t *row = dots() + (size_t)w * (h - 1 - (uint32_t)j) * 4;
        for (int i = left; i <= right; i++) {
            float a = x0 + ((float)i + 0.5f) * dx - x, b = z0 + ((float)j + 0.5f) * dz - z;
            float t = (sqrtf(a * a + b * b) / wide - CLEAR) / (EDGE - CLEAR);
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            uint8_t fog = (uint8_t)(255 * t * t * (3 - 2 * t) + 0.5f);
            if (fog < row[4 * i]) row[4 * i] = fog;
        }
    }
}

// The game adds the offset register to r0.
static void instead(Cpu32 *c, uint32_t m, int offset) {
    if (kern32_lockstep && m == map && map) c->r[0] = FOG_ADDR - c->r[offset];
}
void fog32_read_r5(Cpu32 *c) { instead(c, c->r[4] + 0x130, 5); }
void fog32_read_r6(Cpu32 *c) { instead(c, c->r[4], 6); }
void fog32_save(Cpu32 *c) { instead(c, c->r[6], 5); }

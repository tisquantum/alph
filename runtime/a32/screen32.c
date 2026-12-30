// The shape of the picture. The game composes everything for 1280x720; recomp/a32/screen.py lists where its code holds
// that size. Another aspect ratio gets a wider or taller picture of the same scale: the camera then shows more of the
// world, and the layouts, which are placed from the middle of the picture, keep their size.
//
// Two places need more than another number. Layout files hold panes that cover the whole 1280x720, backdrops and fades,
// which are stretched when the game builds a layout. Movies are 16:9 and go to the middle.
//
// aspect_ratio in alph.ini: auto (default, the shape of the display), or a ratio such as 21:9, 2.4:1 or 3440x1440.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cfg.h"
#include "platform/platform.h"
#include "runtime32.h"
#include "services32.h"

uint32_t rt32_screen[17];
static int width = 1280, height = 720;

static double wanted(void) {
    const char *s = cfg_get("TOTK_ASPECT_RATIO");
    double a, b;
    if (s && *s && strcmp(s, "auto")) {
        if (!strcmp(s, "21:9")) return 3440.0 / 1440;               // what is sold under that name
        if (sscanf(s, "%lf%*[:x/]%lf", &a, &b) == 2 && a > 0 && b > 0) return a / b;
        rt32_log("screen: aspect_ratio = %s is not a ratio", s);
    }
    int w, h;
    return plat_screen_size(&w, &h) && h > 0 ? (double)w / h : 16.0 / 9;
}

void screen32_start(int shaped) {
    double ratio = shaped ? wanted() : 16.0 / 9;
    int w = 1280, h = 720;
    ratio = ratio < 4.0 / 3 ? 4.0 / 3 : ratio > 32.0 / 9 ? 32.0 / 9 : ratio;
    // The code forms the sizes as floats from their upper 16 bits: the width goes in steps of 16, the height of 8.
    if (rt32_screen_literals[0].addr) {
        if (ratio > 16.0 / 9 * 1.01) w = (int)lround(720 * ratio / 16) * 16;
        else if (ratio < 16.0 / 9 / 1.01) h = (int)lround(1280 / ratio / 8) * 8;
    }
    float f[9] = {w, h, w / 2.0f, h / 2.0f, -w, -h, -w / 2.0f, -h / 2.0f, (float)w / h};
    if (w == 1280 && h == 720) f[8] = 16.0f / 9;
    memcpy(rt32_screen, f, sizeof f);
    rt32_screen[9] = w, rt32_screen[10] = h, rt32_screen[11] = w / 2, rt32_screen[12] = h / 2;
    rt32_screen[13] = rt32_screen[0] - rt32_screen[1];
    double more = w * h / (1280.0 * 720);
    rt32_screen[14] = (uint32_t)(0x2F8 * more) << 16, rt32_screen[15] = (uint32_t)(0x240 * more) << 16;
    rt32_screen[16] = (uint32_t)ceil(0x300 * more) << 16;
    width = w, height = h;
    if (w == 1280 && h == 720) return;
    int n = 0;
    for (const Rt32Literal *l = rt32_screen_literals; l->addr; l++, n++) memcpy((void *)(uintptr_t)l->addr, &rt32_screen[l->kind], 4);
    rt32_log("screen: the picture is %dx%d (%.3f:1); %d literals rewritten", w, h, (double)w / h, n);
}

// A .bflyt file: a header {"FLYT", byte order, header size +6, version, file size +12, sections +16, unused +18}, then
// sections {kind, size}. A pane starts with flags +8, origin +9, name +12 (24 bytes), position +44, rotation +56, scale
// +68, size +76.
static int covers(float size, float at, float full) { return size >= full - 10 && size <= full + 60 && fabsf(at) <= 60; }

void screen32_layout(Cpu32 *c) {
    uint8_t *file = (uint8_t *)(uintptr_t)c->r[3];
    if (width == 1280 && height == 720) return;
    uint16_t header, sections, seen;
    uint32_t size;
    memcpy(&header, file + 6, 2), memcpy(&size, file + 12, 4), memcpy(&sections, file + 16, 2), memcpy(&seen, file + 18, 2);
    if (memcmp(file, "FLYT", 4) || seen == 0x5A5A) return;     // a file is built more than once
    seen = 0x5A5A;
    memcpy(file + 18, &seen, 2);
    for (uint32_t at = header, n = 0, step; n < sections && at + 8 <= size; n++, at += step) {
        uint8_t *p = file + at;
        memcpy(&step, p + 4, 4);
        if (step < 8) return;
        if (!memcmp(p, "lyt1", 4) && step >= 20) {
            // The layout's own size, 1280x720 or 640x720 for half a split screen. The game divides the screen's size by
            // it to place what it draws itself at a pane, such as the health in the ring of a captain's icon.
            float own[2];
            memcpy(own, p + 12, 8);
            if ((own[0] == 1280 || own[0] == 640) && own[1] == 720) own[0] *= width / 1280.0f, own[1] *= height / 720.0f;
            memcpy(p + 12, own, 8);
        }
        if ((memcmp(p, "pic1", 4) && memcmp(p, "wnd1", 4)) || step < 84) continue;
        if (!memcmp(p + 12, "P_Area", 6)) continue;             // pieces of the area map, which has buttons on it
        float pos[2], wh[2];
        memcpy(pos, p + 44, 8), memcpy(wh, p + 76, 8);
        if (covers(wh[0], pos[0], 1280)) wh[0] *= width / 1280.0f;
        if (covers(wh[1], pos[1], 720)) wh[1] *= height / 720.0f;
        memcpy(p + 76, wh, 8);
    }
}

// sead::LogicalFrameBuffer: its class, the size drawn in +4, and the box of the target that shows it, x0 y0 x1 y1, +12.
static _Thread_local int clear;
void screen32_movie(Cpu32 *c) {
    float *fb = (float *)(uintptr_t)c->r[8];
    if ((width == 1280 && height == 720) || fb[1] != 1280 || fb[2] != 720) return;
    fb[3] = (width - 1280) / 2, fb[4] = (height - 720) / 2;
    fb[5] = fb[3] + 1280, fb[6] = fb[4] + 720;
    clear = 1;
}
int screen32_take_clear(void) {
    int was = clear;
    clear = 0;
    return was;
}

// Cameras, those of the layouts too, hold a vertical angle and an aspect ratio. In a picture taller than 16:9 the angle
// grows, so that as much fits from side to side as at 16:9. Cameras of another shape, such as those that draw a model
// into a texture of its own, stay; those of half a split screen count as the picture's.
static void widen(uint32_t *half, uint32_t aspect_bits) {
    float a, aspect, full = (float)width / height;
    if (height == 720) return;
    memcpy(&aspect, &aspect_bits, 4);
    if (fabsf(aspect - full) > 0.01f && fabsf(aspect - full * 2) > 0.01f && fabsf(aspect - full / 2) > 0.01f) return;
    memcpy(&a, half, 4);
    a = atanf(tanf(a) * height / 720);
    memcpy(half, &a, 4);
}
void screen32_fov_r0(Cpu32 *c) { widen(&c->u32[16], *(uint32_t *)(uintptr_t)(c->r[0] + 0xAC)); }
void screen32_fov_r4(Cpu32 *c) { widen(&c->u32[16], *(uint32_t *)(uintptr_t)(c->r[4] + 0xAC)); }
void screen32_fov_new(Cpu32 *c) { widen(&c->u32[18], c->u32[3]); }

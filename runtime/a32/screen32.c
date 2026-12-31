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
#include "gfx32.h"
#include "platform/platform.h"
#include "runtime32.h"
#include "services32.h"
#include "undo32.h"

uint32_t rt32_screen[17];
static int width = 1280, height = 720;
static int view, player;                                   // online: the width of one player's view, and whose is shown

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

// The code forms the sizes as floats from their upper 16 bits: the width goes in steps of 16, the height of 8.
static void size_for(double ratio, double most, int *w, int *h) {
    ratio = ratio < 4.0 / 3 ? 4.0 / 3 : ratio > most ? most : ratio;
    *w = 1280, *h = 720;
    if (!rt32_screen_literals[0].addr) return;
    if (ratio > 16.0 / 9 * 1.01) *w = (int)lround(720 * ratio / 16) * 16;
    else if (ratio < 16.0 / 9 / 1.01) *h = (int)lround(1280 / ratio / 8) * 8;
}

// Online each player has a screen to themselves, though the game splits one between two: it gets a picture of twice the
// width, whose halves are then two whole views, and each machine shows its player's. What the game draws across the
// middle of the picture, menus and cutscenes, both show from the middle.
void screen32_view(uint32_t *w, uint32_t *h) {
    int a, b;
    size_for(wanted(), 2.4, &a, &b);
    *w = (uint32_t)a, *h = (uint32_t)b;
}
void screen32_online(uint32_t w, uint32_t h, int who) {
    if (!rt32_screen_literals[0].addr) rt32_fatal("online: this version of the game keeps its 16:9 picture");
    if (w < 1280 || w > 1728 || w % 16 || h < 720 || h > 960 || h % 8) rt32_fatal("online: a view of %ux%u", w, h);
    view = (int)w, height = (int)h, player = who;
}
// The game draws each player's half in a target of its own, player 1's as wide as where player 2's begins on the screen,
// and joins them. So a frame that is split has many viewports of that width.
static struct { int w, n; } widths[8];
void screen32_viewport(int x, int y, int w, int h) {
    if (x || y || h != height || w < view || w >= width) return;
    for (int i = 0; i < 8; i++) {
        if (widths[i].n && widths[i].w != w) continue;
        widths[i].w = w, widths[i].n++;
        return;
    }
}
static int split_at(void) {                                // 0: not split
    int best = 0;
    for (int i = 1; i < 8; i++)
        if (widths[i].n > widths[best].n) best = i;
    int at = widths[best].n >= 8 ? widths[best].w : 0;
    memset(widths, 0, sizeof widths);
    return at;
}
static double opened;                                      // 0: one view for both, 1: a whole view each
enum { UNPLACED = 255 };
static uint8_t openings;                                   // counts its changes, never UNPLACED
static int shown[4];
const int *screen32_shown(void) { return view ? shown : NULL; }
int screen32_crop(int crop[4]) {
    if (!view) return 0;
    // While the halves slide apart the view goes along with its player.
    static int was = -1;
    int split = split_at();
    if (!split != !was) rt32_log("screen: %s", split ? "each player has a view" : "both players have one view");
    was = split;
    double open = split ? (double)(width - split) / view : 0;
    if (open != opened) opened = open, openings = (uint8_t)((openings + 1) % UNPLACED);
    crop[0] = (int)(view / 2 + (player ? 1 : -1) * open * view / 2), crop[1] = 0, crop[2] = view, crop[3] = height;
    memcpy(shown, crop, sizeof shown);
    return 1;
}

void screen32_start(int shaped) {
    int w, h;
    size_for(shaped ? wanted() : 16.0 / 9, 32.0 / 9, &w, &h);
    if (shaped && view) w = 2 * view, h = height;
    float f[9] = {w, h, w / 2.0f, h / 2.0f, -w, -h, -w / 2.0f, -h / 2.0f, (float)w / h};
    if (w == 1280 && h == 720) f[8] = 16.0f / 9;
    memcpy(rt32_screen, f, sizeof f);
    rt32_screen[9] = w, rt32_screen[10] = h, rt32_screen[11] = w / 2, rt32_screen[12] = h / 2;
    rt32_screen[13] = rt32_screen[0] - rt32_screen[1];
    double more = w * h / (1280.0 * 720);
    rt32_screen[14] = (uint32_t)(0x2F8 * more) << 16, rt32_screen[15] = (uint32_t)(0x240 * more) << 16;
    rt32_screen[16] = (uint32_t)ceil(0x300 * more) << 16;
    width = w, height = h;
    if (shaped) gfx32_picture(w, h);
    if (w == 1280 && h == 720) return;
    int n = 0;
    for (const Rt32Literal *l = rt32_screen_literals; l->addr; l++, n++) memcpy((void *)(uintptr_t)l->addr, &rt32_screen[l->kind], 4);
    rt32_log("screen: the picture is %dx%d (%.3f:1); %d literals rewritten", w, h, (double)w / h, n);
}

// While each player has a view, what the layouts show has to go along. The game places a player's things for half of a
// 1280 wide picture, on both sides of its middle: those at the outer edge of that half go to the edge of the view, those
// in its middle to the middle of the view. What it shows once for both, such as the time of day, each machine moves to
// the middle of its player's view.
//
// The panes to move are marked in their user data, which no layout of the game uses: {mark, `openings` when it was last
// placed}. A pane takes a copy of it from the file up to the first 0. All but the distance a SHARED layout moves is the
// same on both machines.
enum { SHARED = 1, OWN, GROUP };
enum { PANE_PARENT = 0x0C, PANE_CHILDREN = 0x10, PANE_FLAGS = 0x40, PANE_MATRIX = 0x50, PANE_NAME = 0x88, PANE_USER = 0xA1 };
static const struct { const char *name; int mark; } known[] = {
    {"HUD", OWN}, {"HUD_VS_", OWN}, {"BingoSheetLeft", OWN}, {"BingoSheetRight", OWN}, {"Roulette", OWN},
    // They stay where they are, like the parts of other layouts: what is shown at a place in the world or at a pane, and what the
    // game puts into each half.
    {"ActionMarker", 0}, {"Cursor", 0}, {"PlayerNum", 0}, {"PlayerDown", 0}, {"PikminRuin", 0}, {"RadarIcon", 0},
    {"HUDBtn", 0}, {"Win_", 0},
    // The whole picture, on both sides of the middle.
    {"BlackFade", 0}, {"Wipe", 0}, {"GameMovie", 0},
};
static int mark_of(const char *layout) {
    if (layout[0] == 'P' && layout[1] == 'a' && layout[2] >= 'A' && layout[2] <= 'Z') return 0;    // PaNormalBtn_00
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) {
        size_t n = strlen(known[i].name);
        if (!strncmp(layout, known[i].name, n) && (strcmp(known[i].name, "HUD") || !layout[n])) return known[i].mark;
    }
    return SHARED;
}
static int is_frame(const char *pane) {                    // only holds a layout's groups, and is the same for both players
    static const char *const names[] = {"RootPane", "N_All_00", "N_Hide_00", "N_Pause_00", "N_LT_00", "N_LD_00", "N_RD_00", "N_RD_01"};
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        if (!strcmp(pane, names[i])) return 1;
    return 0;
}

#define PANE(p, field) ((uint8_t *)undo32_at((p) + (field), 16))
static uint32_t word(const uint8_t *at) {
    uint32_t v;
    memcpy(&v, at, 4);
    return v;
}
static void place(uint32_t pane) {                         // a pane is only placed again if its flags ask for it
    if (PANE(pane, PANE_USER)[0]) *PANE(pane, PANE_FLAGS) |= 0x10;
    uint32_t end = pane + PANE_CHILDREN;
    if (PANE(pane, PANE_USER)[0] == GROUP) return;
    for (uint32_t link = word(PANE(pane, PANE_CHILDREN + 4)); link != end; link = word(PANE(link, 4)))
        if (is_frame((char *)PANE(link - 4, PANE_NAME)) || PANE(link - 4, PANE_USER)[0]) place(link - 4);
}
void screen32_place(Cpu32 *c) {
    uint32_t root = view ? word(PANE(c->r[0], 0x0C)) : 0;
    if (!root || !PANE(root, PANE_USER)[0] || PANE(root, PANE_USER)[1] == openings) return;
    PANE(root, PANE_USER)[1] = openings;
    if (PANE(root, PANE_USER)[0] == SHARED) *PANE(root, PANE_FLAGS) |= 0x10;
    else place(root);
}
void screen32_pane(Cpu32 *c) {
    if (!view || opened == 0) return;
    int mark = PANE(c->r[8], PANE_USER)[0];
    float x;
    if (mark != SHARED && mark != GROUP) return;
    memcpy(&x, PANE(c->r[8], PANE_MATRIX + 12), 4);
    if (mark == SHARED) x += (float)((player ? 1 : -1) * opened * view / 2);
    else {
        float out = (fabsf(x) - 160) / 320;
        out = out < 0 ? 0 : out > 1 ? 1 : out;
        x += copysignf((float)(out * opened * (view - 640)), x);
    }
    memcpy(PANE(c->r[8], PANE_MATRIX + 12), &x, 4);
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
    int mark = 0, below = 0, last_frame = 0;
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
            if (view && step > 28) mark = mark_of((char *)p + 28);
        }
        if (mark && step >= 84 && (!memcmp(p, "pan1", 4) || !memcmp(p, "pic1", 4) || !memcmp(p, "wnd1", 4) || !memcmp(p, "txt1", 4) ||
                                   !memcmp(p, "prt1", 4))) {
            // A group is the first pane below the frames.
            if (!strcmp((char *)p + 12, "RootPane")) p[36] = (uint8_t)mark, p[37] = UNPLACED, below = 0;
            else if (mark == OWN && !below && !is_frame((char *)p + 12)) p[36] = GROUP, p[37] = UNPLACED;
            last_frame = is_frame((char *)p + 12);
        }
        if (mark && !memcmp(p, "pas1", 4) && (below || !last_frame)) below++;
        if (mark && !memcmp(p, "pae1", 4) && below) below--;
        if ((memcmp(p, "pic1", 4) && memcmp(p, "wnd1", 4)) || step < 84) continue;
        if (!memcmp(p + 12, "P_Area", 6)) continue;             // pieces of the area map, which has buttons on it
        if (!memcmp(p + 12, "P_TextCapture", 13)) continue;     // the glow of a level's name: a picture of the text, not a backdrop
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
    if (width == 1280 && height == 720) return;
    if (fb[1] == 640 && fb[2] == 360) {                    // one that a layout shows, through a target half the picture's size
        fb[5] = width / 2, fb[6] = height / 2;
        return;
    }
    if (fb[1] != 1280 || fb[2] != 720) return;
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
// The camera of an animated scene (the title, cutscenes) is given by its angle from side to side: the wider the picture,
// the nearer it comes, and the title's letters leave the picture. Wider than 16:9 it keeps the height it has at 16:9 and
// shows more at the sides. s20 is the scene's shape divided by the view's, whose corners are at r9 + 4; r0 says that the
// screen is split, each half with the height of the whole.
void screen32_scene(Cpu32 *c) {
    const float *view_at = (const float *)(uintptr_t)(c->r[9] + 4);
    float shape = (view_at[2] - view_at[0]) / (view_at[3] - view_at[1]), most = c->r[0] ? 8.0f / 9 : 16.0f / 9;
    if (shape > most * 1.01f) c->f32[20] *= shape / most;
}
void screen32_fov_r0(Cpu32 *c) { widen(&c->u32[16], *(uint32_t *)(uintptr_t)(c->r[0] + 0xAC)); }
void screen32_fov_r4(Cpu32 *c) { widen(&c->u32[16], *(uint32_t *)(uintptr_t)(c->r[4] + 0xAC)); }
void screen32_fov_new(Cpu32 *c) { widen(&c->u32[18], c->u32[3]); }

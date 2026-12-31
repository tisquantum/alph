// Button prompts for the device in use. The game writes every button as a character of two small picture fonts
// (picture_font and picture_font_S of USEng/system/font.szs), each one sheet of BC3 texels laid out as a grid of cells.
// The sheet's texture sits on the font file's own bytes in memory, so it is known by the file header in front of it.
// When the player changes device or bindings, the button cells are made anew in place: a gamepad's buttons from the
// game's own cells where their labels fit (Xbox letters), and drawn here otherwise (LB, PlayStation shapes, keys and
// the mouse), in the look of the game's. The other cells (items, characters) stay as they are.
#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include "text32.h"
#endif

#include "cfg.h"
#include "input.h"
#include "input_map.h"
#include "nvn_api.h"
#include "platform/platform.h"
#define CPU32_STATE_ONLY
#include "services32.h"

// The cells by their place in the grid, which is the fonts' character order from ' '.
enum {
    CELL_A = 0, CELL_ARROW_UP, CELL_ARROW_DOWN, CELL_ARROW_RIGHT, CELL_ARROW_LEFT, CELL_A2 = 8, CELL_B, CELL_X, CELL_Y,
    CELL_ZL, CELL_ZR, CELL_L, CELL_R, CELL_RSTICK, CELL_PLUS, CELL_MINUS, CELL_STICK = 21,
    CELL_FACE_X, CELL_FACE_A, CELL_FACE_B, CELL_FACE_Y, CELL_LSTICK,          // the four face buttons, one lit
    CELL_DPAD, CELL_DPAD_UP, CELL_DPAD_DOWN, CELL_DPAD_LEFT, CELL_DPAD_RIGHT, CELL_DPAD_SIDES, CELL_COUNT
};
static const struct { uint8_t cell, action; } buttons[] = {
    {CELL_A, B_A}, {CELL_A2, B_A}, {CELL_B, B_B}, {CELL_X, B_X}, {CELL_Y, B_Y}, {CELL_ZL, B_ZL}, {CELL_ZR, B_ZR},
    {CELL_L, B_L}, {CELL_R, B_R}, {CELL_PLUS, B_PLUS}, {CELL_MINUS, B_MINUS}, {CELL_FACE_A, B_A}, {CELL_FACE_B, B_B},
    {CELL_FACE_X, B_X}, {CELL_FACE_Y, B_Y}, {CELL_DPAD_UP, B_UP}, {CELL_DPAD_DOWN, B_DOWN}, {CELL_DPAD_LEFT, B_LEFT},
    {CELL_DPAD_RIGHT, B_RIGHT}, {CELL_ARROW_UP, B_UP}, {CELL_ARROW_DOWN, B_DOWN}, {CELL_ARROW_LEFT, B_LEFT},
    {CELL_ARROW_RIGHT, B_RIGHT}};

typedef struct {
    uint8_t *mem;                                          // the texture's bytes, in the font file
    int w, h, cw, ch, cols;                                // texels: the sheet and one cell with its border
    uint8_t *blocks, *rgba;                                // the game's sheet: BC3 blocks in rows, and decoded
    uint8_t *ready;                                        // the sheet to show next, laid out as the texture
    float scale, cx, cy;                                   // the A button's size (1 in picture_font) and middle in its cell
} Sheet;
static Sheet sheets[4];
static int nsheets;
static PlatMutex lock = PLAT_MUTEX_INIT;

// ---- BC3 and the block linear layout: 16 GOBs (64 bytes by 8 rows of blocks) to a block row
static size_t block_at(const Sheet *s, int bx, int by) {
    size_t x = (size_t)bx * 16, gobs = ((size_t)s->w * 4 + 63) / 64;
    return (size_t)(by / 128) * gobs * 8192 + x / 64 * 8192 + (size_t)(by % 128 / 8) * 512 +
           ((x % 64 / 32) << 8 | (size_t)(by % 8 / 2) << 6 | (x % 32 / 16) << 5 | (size_t)(by % 2) << 4);
}

static void palette(const uint8_t *b, uint8_t alpha[8], uint8_t rgb[4][3]) {
    alpha[0] = b[0], alpha[1] = b[1];
    if (b[0] > b[1]) for (int i = 1; i < 7; i++) alpha[i + 1] = (uint8_t)(((7 - i) * b[0] + i * b[1]) / 7);
    else {
        for (int i = 1; i < 5; i++) alpha[i + 1] = (uint8_t)(((5 - i) * b[0] + i * b[1]) / 5);
        alpha[6] = 0, alpha[7] = 255;
    }
    for (int k = 0; k < 2; k++) {
        int c = b[8 + 2 * k] | b[9 + 2 * k] << 8;
        rgb[k][0] = (uint8_t)((c >> 11) * 255 / 31), rgb[k][1] = (uint8_t)((c >> 5 & 63) * 255 / 63);
        rgb[k][2] = (uint8_t)((c & 31) * 255 / 31);
    }
    for (int i = 0; i < 3; i++) {
        rgb[2][i] = (uint8_t)((2 * rgb[0][i] + rgb[1][i]) / 3);
        rgb[3][i] = (uint8_t)((rgb[0][i] + 2 * rgb[1][i]) / 3);
    }
}

static void decode(const uint8_t *b, uint8_t *out, int stride) {
    uint8_t alpha[8], rgb[4][3];
    uint64_t ai = 0;
    uint32_t ci;
    palette(b, alpha, rgb);
    memcpy(&ai, b + 2, 6);
    memcpy(&ci, b + 12, 4);
    for (int i = 0; i < 16; i++) {
        uint8_t *p = out + i / 4 * stride + i % 4 * 4;
        memcpy(p, rgb[ci >> 2 * i & 3], 3);
        p[3] = alpha[ai >> 3 * i & 7];
    }
}

static int apart(const uint8_t *a, const uint8_t *b) {
    int d = 0;
    for (int i = 0; i < 3; i++) d += (a[i] - b[i]) * (a[i] - b[i]);
    return d;
}

static void encode(const uint8_t *in, int stride, uint8_t *b) {   // the endpoints are the two colours furthest apart
    const uint8_t *t[16];
    int best = -1, e0 = 0, e1 = 0, lo = 255, hi = 0;
    for (int i = 0; i < 16; i++) {
        t[i] = in + i / 4 * stride + i % 4 * 4;
        lo = t[i][3] < lo ? t[i][3] : lo, hi = t[i][3] > hi ? t[i][3] : hi;
        for (int j = 0; j < i; j++) {
            int d = apart(t[i], t[j]);
            if (d > best) best = d, e0 = i, e1 = j;
        }
    }
    b[0] = (uint8_t)hi, b[1] = (uint8_t)lo;
    for (int k = 0; k < 2; k++) {
        const uint8_t *c = t[k ? e1 : e0];
        int v = (c[0] * 31 + 127) / 255 << 11 | (c[1] * 63 + 127) / 255 << 5 | (c[2] * 31 + 127) / 255;
        b[8 + 2 * k] = (uint8_t)v, b[9 + 2 * k] = (uint8_t)(v >> 8);
    }
    uint8_t alpha[8], rgb[4][3];
    palette(b, alpha, rgb);
    uint64_t ai = 0;
    uint32_t ci = 0;
    for (int i = 0; i < 16; i++) {
        int a = 0, c = 0;
        for (int k = 1; k < 8; k++) if (abs(alpha[k] - t[i][3]) < abs(alpha[a] - t[i][3])) a = k;
        for (int k = 1; k < 4; k++) if (apart(rgb[k], t[i]) < apart(rgb[c], t[i])) c = k;
        ai |= (uint64_t)a << 3 * i;
        ci |= (uint32_t)c << 2 * i;
    }
    memcpy(b + 2, &ai, 6);
    memcpy(b + 12, &ci, 4);
}

// The first row of texels of cell i: the sheet is stored upside down, so its rows go up from there.
static uint8_t *cell_row(const Sheet *s, uint8_t *rgba, int i, int y) {
    return rgba + ((s->h - 1 - i / s->cols * s->ch - y) * s->w + i % s->cols * s->cw) * 4;
}

// ---- drawing. Lengths are picture_font's texels from the middle of the button, y down; OVER samples each way a texel.
#define OVER 4
typedef struct { float r, g, b, a; } Colour;
static const Colour SHADOW = {0, 4, 24, .42f}, NAVY = {10, 42, 68, 1}, WHITE = {250, 253, 255, 1}, INK = {0, 24, 48, 1};
typedef struct { const Sheet *s; int w, h; Colour *px; } Canvas;

static void blend(Colour *p, Colour c, float cover) {
    float a = c.a * cover, out = a + p->a * (1 - a);
    if (out <= 0) return;
    p->r = (c.r * a + p->r * p->a * (1 - a)) / out;
    p->g = (c.g * a + p->g * p->a * (1 - a)) / out;
    p->b = (c.b * a + p->b * p->a * (1 - a)) / out;
    p->a = out;
}

typedef struct { float x, y, hw, hh, r; } Box;             // the middle, half the size, the corners' radius
static float outside(const Box *b, float x, float y) {     // signed distance from the edge
    float qx = fabsf(x - b->x) - b->hw + b->r, qy = fabsf(y - b->y) - b->hh + b->r;
    return hypotf(fmaxf(qx, 0), fmaxf(qy, 0)) + fminf(fmaxf(qx, qy), 0) - b->r;
}

#define EACH_SAMPLE(c, x, y, p)                                                                                     \
    for (int iy = 0; iy < (c)->h; iy++)                                                                             \
        for (int ix = 0; ix < (c)->w; ix++)                                                                         \
            for (float x = ((ix + .5f) / OVER - (c)->s->cx) / (c)->s->scale,                                        \
                       y = ((iy + .5f) / OVER - (c)->s->cy) / (c)->s->scale, *once = &x; once; once = NULL)         \
                for (Colour *p = &(c)->px[iy * (c)->w + ix]; p; p = NULL)

static void body(Canvas *c, Box b, float line) {           // a button of the game's: shadow, navy, white line, blue glass
    EACH_SAMPLE(c, x, y, p) {
        float d = outside(&b, x, y);
        if (d > line * 1.4f) continue;
        if (d > 0) blend(p, SHADOW, 1);
        else if (d > -line) blend(p, NAVY, 1);
        else if (d > -line * 1.6f) blend(p, WHITE, 1);
        else {
            float t = fminf(1, (-d - line * 1.6f) / 14), low = fmaxf(0, (y - b.y) / b.hh);
            t = t * t * (3 - 2 * t) * (1 - .35f * low);
            blend(p, (Colour){122 + 122 * t, 170 + 80 * t, 190 + 62 * t, 1}, 1);
        }
    }
}

static void fill(Canvas *c, Box b, Colour colour) {
    EACH_SAMPLE(c, x, y, p) if (outside(&b, x, y) <= 0) blend(p, colour, 1);
}
static void ring(Canvas *c, Box b, float width, Colour colour) {   // centred on the edge
    EACH_SAMPLE(c, x, y, p) if (fabsf(outside(&b, x, y)) <= width / 2) blend(p, colour, 1);
}
static void stroke(Canvas *c, float x0, float y0, float x1, float y1, float width, Colour colour) {
    float dx = x1 - x0, dy = y1 - y0, n = dx * dx + dy * dy;
    EACH_SAMPLE(c, x, y, p) {
        float t = n > 0 ? fmaxf(0, fminf(1, ((x - x0) * dx + (y - y0) * dy) / n)) : 0;
        if (hypotf(x - x0 - t * dx, y - y0 - t * dy) <= width / 2) blend(p, colour, 1);
    }
}
static void arrow(Canvas *c, float cx, float cy, int dx, int dy, float size) {   // a filled triangle
    EACH_SAMPLE(c, x, y, p) {
        float along = (x - cx) * dx + (y - cy) * dy, across = fabsf((x - cx) * dy + (y - cy) * dx);
        if (along > -size * .6f && across < (size * .8f - along) * .7f) blend(p, INK, 1);
    }
}

#ifdef _WIN32
// Text from Windows, at most `room` wide.
static void text(Canvas *c, const char *t, float cx, float cy, float height, float room) {
    HDC dc = CreateCompatibleDC(NULL);
    BITMAPINFO bi = {{.biSize = sizeof bi.bmiHeader, .biWidth = c->w, .biHeight = -c->h, .biPlanes = 1, .biBitCount = 32}};
    void *bits = NULL;
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    float unit = c->s->scale * OVER;
    if (dc && bm && bits) {
        HGDIOBJ old = SelectObject(dc, bm);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        SetTextAlign(dc, TA_BASELINE | TA_CENTER);
        int n = (int)strlen(t);
        for (int pass = 0; pass < 2; pass++) {
            HFONT f = CreateFontA(-(int)(height * unit), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                                  CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY, VARIABLE_PITCH | FF_SWISS, "Arial");
            HGDIOBJ was = SelectObject(dc, f);
            SIZE size = {0};
            GetTextExtentPoint32A(dc, t, n, &size);
            if (!pass && (float)size.cx > room * unit) height *= room * unit / (float)size.cx;
            else {                                         // Arial's capitals are .716 of its height
                TextOutA(dc, (int)((cx * c->s->scale + c->s->cx) * OVER),
                         (int)(((cy + height * .358f) * c->s->scale + c->s->cy) * OVER), t, n);
                pass = 2;
            }
            SelectObject(dc, was);
            DeleteObject(f);
        }
        GdiFlush();
        for (int i = 0; i < c->w * c->h; i++) if (((const uint32_t *)bits)[i] & 0xFFFFFF) blend(&c->px[i], INK, 1);
        SelectObject(dc, old);
    }
    if (bm) DeleteObject(bm);
    if (dc) DeleteDC(dc);
}
#else
static void text(Canvas *c, const char *t, float cx, float cy, float height, float room) {   // the same in the font of text32.c
    float unit = c->s->scale * OVER, wide = text32_width(t, height * unit);
    if (wide > room * unit) height *= room * unit / wide, wide = room * unit;
    uint8_t *cover = calloc((size_t)c->w * c->h, 1);
    if (!cover) return;
    text32_draw(cover, c->w, c->h, t, (cx * c->s->scale + c->s->cx) * OVER - wide / 2,
                ((cy + height * .358f) * c->s->scale + c->s->cy) * OVER, height * unit);
    for (int i = 0; i < c->w * c->h; i++) if (cover[i] >= 128) blend(&c->px[i], INK, 1);
    free(cover);
}
#endif

static void mouse(Canvas *c, int key) {                    // the button of `key` lit; KEY_NONE: arrows, the mouse moved
    static const Colour LIT = {228, 0, 143, 1};
    Box b = {0, 0, key ? 23 : 19, key ? 32 : 26, key ? 22 : 18};
    body(c, b, 3.2f);
    if (key == KEY_MOUSE_L || key == KEY_MOUSE_R)
        EACH_SAMPLE(c, x, y, p)
            if (y < -5 && (key == KEY_MOUSE_L ? x < 0 : x > 0) && outside(&b, x, y) < -3.2f) blend(p, LIT, 1);
    stroke(c, -b.hw + 3, -5, b.hw - 3, -5, 2.4f, NAVY);
    stroke(c, 0, -b.hh + 3, 0, -5, 2.4f, NAVY);
    Box wheel = {0, -b.hh * .5f, 4.5f, 8, 4.5f};
    fill(c, wheel, key == KEY_MOUSE_M ? LIT : WHITE);
    ring(c, wheel, 2.4f, NAVY);
    if (key == KEY_MOUSE_X1 || key == KEY_MOUSE_X2) text(c, key == KEY_MOUSE_X1 ? "4" : "5", 0, 12, 26, 30);
    if (!key) arrow(c, -27, 0, -1, 0, 9), arrow(c, 27, 0, 1, 0, 9);
}

static const char *key_label(int key, char out[8]) {
    static const struct { uint8_t key; const char *label; } named[] = {
        {KEY_SPACE, "Space"}, {KEY_TAB, "Tab"}, {KEY_LSHIFT, "Shift"}, {KEY_RSHIFT, "Shift"}, {KEY_LCTRL, "Ctrl"},
        {KEY_RCTRL, "Ctrl"}, {KEY_LALT, "Alt"}, {KEY_ENTER, "Enter"}, {KEY_BACKSPACE, "Back"}, {KEY_CAPSLOCK, "Caps"},
        {KEY_INSERT, "Ins"}, {KEY_DELETE, "Del"}, {KEY_HOME, "Home"}, {KEY_END, "End"}, {KEY_PAGEUP, "PgUp"},
        {KEY_PAGEDOWN, "PgDn"}, {KEY_F9, "F9"}, {KEY_F12, "F12"}, {KEY_NUM_ADD, "Num+"}, {KEY_NUM_SUB, "Num-"},
        {KEY_NUM_MUL, "Num*"}, {KEY_NUM_DIV, "Num/"}, {KEY_NUM_DECIMAL, "Num."}, {KEY_MINUS, "-"}, {KEY_EQUALS, "="},
        {KEY_LBRACKET, "["}, {KEY_RBRACKET, "]"}, {KEY_SEMICOLON, ";"}, {KEY_APOSTROPHE, "'"}, {KEY_COMMA, ","},
        {KEY_PERIOD, "."}, {KEY_SLASH, "/"}, {KEY_BACKSLASH, "\\"}, {KEY_GRAVE, "`"}};
    for (size_t i = 0; i < sizeof named / sizeof *named; i++)
        if (named[i].key == key) return named[i].label;
    out[1] = out[2] = 0;
    if (key >= KEY_A && key <= KEY_Z) out[0] = (char)('A' + key - KEY_A);
    else if (key >= KEY_0 && key <= KEY_9) out[0] = (char)('0' + key - KEY_0);
    else if (key >= KEY_F2 && key <= KEY_F7) out[0] = 'F', out[1] = (char)('2' + key - KEY_F2);
    else if (key >= KEY_NUM0 && key <= KEY_NUM9) return memcpy(out, (char[]){'N', 'u', 'm', (char)('0' + key - KEY_NUM0), 0}, 5);
    else return "?";
    return out;
}

static void cap(Canvas *c, int key, float cx, float cy, float half) {   // a key, `half` its half height
    char buffer[8];
    static const struct { uint8_t key; int8_t x, y; } arrows[] = {
        {KEY_UP, 0, -1}, {KEY_DOWN, 0, 1}, {KEY_LEFT, -1, 0}, {KEY_RIGHT, 1, 0}};
    const char *label = key ? key_label(key, buffer) : "-";
    int is_arrow = 0;
    for (int i = 0; i < 4; i++) is_arrow |= arrows[i].key == key;
    float wide = !is_arrow && strlen(label) > 2 ? half * 1.45f : half;
    body(c, (Box){cx, cy, wide, half, half * .3f}, half * .11f);
    for (int i = 0; i < 4; i++)
        if (arrows[i].key == key) arrow(c, cx, cy, arrows[i].x, arrows[i].y, half * .62f);
    if (!is_arrow) text(c, label, cx, cy, half * 1.35f, wide * 1.55f);
}

static int first_key(const InputMap *m, int action) {
    for (int i = 0; i < m->nkeys; i++)
        if (m->keys[i].action == action) return m->keys[i].key;
    return KEY_NONE;
}
static int first_pad(const InputMap *m, int layout, int action) {
    for (int i = 0; i < m->npads[layout]; i++)
        if (m->pads[layout][i].action == action && m->pads[layout][i].pad < PAD_COUNT) return m->pads[layout][i].pad;
    return PAD_NONE;
}

static void draw_key(Canvas *c, int key) {
    if (key >= KEY_MOUSE_L && key <= KEY_MOUSE_X2) mouse(c, key);
    else cap(c, key, 0, 0, 30);
}
static void draw_four(Canvas *c, const InputMap *m, int left, int up, int right, int down) {   // keys, laid out as arrows
    cap(c, first_key(m, up), 0, -16, 15);
    cap(c, first_key(m, left), -33, 17, 15);
    cap(c, first_key(m, down), 0, 17, 15);
    cap(c, first_key(m, right), 33, 17, 15);
}

static void draw_pad(Canvas *c, int pad, int style) {
    static const Box round = {0, 0, 31, 31, 31}, shoulder = {0, 0, 33, 25, 9}, trigger = {0, 0, 31, 29, 15};
    static const Colour ps[4] = {{40, 110, 215, 1}, {215, 45, 70, 1}, {200, 70, 160, 1}, {0, 150, 125, 1}};
    int playstation = style == PROMPTS_PLAYSTATION;
    const char *t = NULL;
    switch (pad) {
    case PAD_L: t = playstation ? "L1" : "LB"; break;
    case PAD_R: t = playstation ? "R1" : "RB"; break;
    case PAD_ZL: t = playstation ? "L2" : "LT"; break;
    case PAD_ZR: t = playstation ? "R2" : "RT"; break;
    case PAD_LPADDLE1: t = "P3"; break;                    // an Elite pad's numbers, as SDL maps them
    case PAD_RPADDLE1: t = "P1"; break;
    case PAD_LPADDLE2: t = "P4"; break;
    case PAD_RPADDLE2: t = "P2"; break;
    case PAD_LSTICK: t = "L3"; break;
    case PAD_RSTICK: t = "R3"; break;
    case PAD_TOUCHPAD: t = "Pad"; break;
    }
    if (t) {
        body(c, pad == PAD_ZL || pad == PAD_ZR ? trigger : shoulder, 3.4f);
        text(c, t, 0, 0, 36, 50);
        return;
    }
    body(c, round, 3.4f);
    switch (pad) {
    case PAD_SOUTH: stroke(c, -11, -11, 11, 11, 6, ps[0]), stroke(c, -11, 11, 11, -11, 6, ps[0]); break;
    case PAD_EAST: ring(c, (Box){0, 0, 13, 13, 13}, 6, ps[1]); break;
    case PAD_WEST: ring(c, (Box){0, 0, 12, 12, 1}, 5.5f, ps[2]); break;
    case PAD_NORTH:
        stroke(c, 0, -15, 14, 9, 5.5f, ps[3]), stroke(c, 14, 9, -14, 9, 5.5f, ps[3]), stroke(c, -14, 9, 0, -15, 5.5f, ps[3]);
        break;
    case PAD_START:                                        // Menu and Options: three lines
        for (int i = -1; i < 2; i++) stroke(c, -12, (float)i * 9, 12, (float)i * 9, 4.5f, INK);
        break;
    case PAD_BACK:
        if (playstation) {                                 // Create: a stroke with one leaning away on each side
            stroke(c, 0, -13, 0, 5, 4.5f, INK), stroke(c, -14, -7, -8, 6, 4.5f, INK), stroke(c, 14, -7, 8, 6, 4.5f, INK);
        } else {                                           // View: two windows, one in front
            ring(c, (Box){-4, -4, 9, 8, 2}, 3.6f, INK);
            fill(c, (Box){5, 5, 11, 10, 3}, WHITE);
            ring(c, (Box){5, 5, 9, 8, 2}, 3.6f, INK);
        }
        break;
    }
}

// The game's own cell that shows a gamepad button in this style, -1 when there is none. The four-dots cells and the
// d-pad show where a button is, which is the same on every pad.
static int own_cell(int cell, int pad, int style) {
    static const int8_t dots[] = {[PAD_SOUTH] = CELL_FACE_B, CELL_FACE_A, CELL_FACE_Y, CELL_FACE_X};
    static const int8_t nintendo[PAD_COUNT] = {
        [PAD_SOUTH] = CELL_B, CELL_A, CELL_Y, CELL_X, -1, -1, CELL_L, CELL_R, CELL_PLUS, CELL_MINUS,
        [PAD_ZL] = CELL_ZL, CELL_ZR, -1, -1, -1, -1, -1};
    static const int8_t xbox[] = {[PAD_SOUTH] = CELL_A, CELL_B, CELL_X, CELL_Y};
    if (pad == PAD_NONE) return cell;
    if (pad >= PAD_DPAD_LEFT && pad <= PAD_DPAD_DOWN)
        return (const int8_t[]){CELL_DPAD_LEFT, CELL_DPAD_UP, CELL_DPAD_RIGHT, CELL_DPAD_DOWN}[pad - PAD_DPAD_LEFT];
    if (cell >= CELL_FACE_X && cell <= CELL_FACE_Y && pad <= PAD_NORTH) return dots[pad];
    if (style == PROMPTS_NINTENDO) return nintendo[pad];
    return style == PROMPTS_XBOX && pad <= PAD_NORTH ? xbox[pad] : -1;
}

static void canvas_clear(Canvas *c) {
    for (int i = 0; i < c->w * c->h; i++) c->px[i] = (Colour){0, 8, 30, 0};
}
static void canvas_put(const Canvas *c, uint8_t *rgba, int cell) {
    for (int y = 0; y < c->s->ch; y++) {
        uint8_t *out = cell_row(c->s, rgba, cell, y);
        for (int x = 0; x < c->s->cw; x++, out += 4) {
            Colour sum = {0};
            for (int k = 0; k < OVER * OVER; k++) {
                const Colour *p = &c->px[(y * OVER + k / OVER) * c->w + x * OVER + k % OVER];
                sum.r += p->r * p->a, sum.g += p->g * p->a, sum.b += p->b * p->a, sum.a += p->a;
            }
            if (sum.a > 0) {
                out[0] = (uint8_t)(sum.r / sum.a + .5f), out[1] = (uint8_t)(sum.g / sum.a + .5f);
                out[2] = (uint8_t)(sum.b / sum.a + .5f);
            } else out[0] = 0, out[1] = 8, out[2] = 30;
            out[3] = (uint8_t)(sum.a * 255 / (OVER * OVER) + .5f);
        }
    }
}

static void redraw(const Sheet *s, const InputMap *m, int style, int layout) {
    size_t bytes = (size_t)s->w * s->h * 4;
    uint8_t *rgba = malloc(bytes);
    Canvas c = {s, s->cw * OVER, s->ch * OVER, NULL};
    c.px = malloc((size_t)c.w * c.h * sizeof *c.px);
    if (!rgba || !c.px) goto out;
    memcpy(rgba, s->rgba, bytes);
    int pc = style == PROMPTS_PC;
    for (size_t i = 0; i < sizeof buttons / sizeof *buttons; i++) {
        int cell = buttons[i].cell, pad = pc ? 0 : first_pad(m, layout, buttons[i].action);
        int key = pc ? first_key(m, buttons[i].action) : 0, own = pc ? (key ? -1 : cell) : own_cell(cell, pad, style);
        if (own >= 0) {
            for (int y = 0; y < s->ch && own != cell; y++)
                memcpy(cell_row(s, rgba, cell, y), cell_row(s, s->rgba, own, y), (size_t)s->cw * 4);
            continue;
        }
        canvas_clear(&c);
        if (pc) draw_key(&c, key);
        else draw_pad(&c, pad, style);
        canvas_put(&c, rgba, cell);
    }
    if (pc) {
        static const uint8_t four[] = {CELL_LSTICK, CELL_STICK, CELL_DPAD};
        for (int i = 0; i < 3; i++) {
            canvas_clear(&c);
            if (four[i] == CELL_DPAD) draw_four(&c, m, B_LEFT, B_UP, B_RIGHT, B_DOWN);
            else draw_four(&c, m, B_SL_LEFT, B_SL_UP, B_SL_RIGHT, B_SL_DOWN);
            canvas_put(&c, rgba, four[i]);
        }
        canvas_clear(&c);
        cap(&c, first_key(m, B_LEFT), -23, 0, 21);
        cap(&c, first_key(m, B_RIGHT), 23, 0, 21);
        canvas_put(&c, rgba, CELL_DPAD_SIDES);
        canvas_clear(&c);
        if (cfg_double("TOTK_MOUSE_SENS") > 0) mouse(&c, KEY_NONE);
        else draw_four(&c, m, B_SR_LEFT, B_SR_UP, B_SR_RIGHT, B_SR_DOWN);
        canvas_put(&c, rgba, CELL_RSTICK);
    }
    for (int by = 0; by < s->h / 4; by++)
        for (int bx = 0; bx < s->w / 4; bx++) {
            size_t at = ((size_t)by * s->w * 4 + bx * 4) * 4;
            int same = 1;
            for (int y = 0; y < 4; y++) same &= !memcmp(rgba + at + y * s->w * 4, s->rgba + at + y * s->w * 4, 16);
            uint8_t b[16];
            if (same) memcpy(b, s->blocks + (by * (s->w / 4) + bx) * 16, 16);
            else encode(rgba + at, s->w * 4, b);
            memcpy(s->ready + block_at(s, bx, by), b, 16);
        }
out:
    free(rgba);
    free(c.px);
}

// ---- the sheets
enum { FONT_HEADER = 0x2000, TGLP = 0x34 };                // from the file's start to its texels; to the sheet's description

static int is_font(const uint8_t *mem) {
    const uint8_t *f = mem - FONT_HEADER;
    return !memcmp(f, "FFNT", 4) && !memcmp(f + TGLP, "TGLP", 4) && !memcmp(mem - 16, "BRTD", 4);
}

void glyphs32_texture(uint32_t mem, uint32_t w, uint32_t h, uint32_t size) {   // each texture the game sets up
    if (w * h != size || (w != 1024 && w != 512) || h != 1024 || mem < FONT_HEADER + 0x10000) return;
    uint8_t *p = (uint8_t *)(uintptr_t)mem;
    if (!plat_mem_readable(mem - FONT_HEADER, FONT_HEADER) || !is_font(p)) return;
    const uint8_t *t = p - FONT_HEADER + TGLP + 8;         // cell width, cell height, sheets, ... at 12 columns, rows
    int cols = t[12] | t[13] << 8, rows = t[14] | t[15] << 8;
    if (t[2] != 1 || !cols || (cols != 9 && cols != 6)) return;   // the text fonts have other grids
    Sheet s = {p, (int)w, (int)h, t[0] + 1, t[1] + 1, cols};
    if (cols * s.cw > s.w || rows * s.ch > s.h || cols * rows <= CELL_COUNT) return;
    plat_mutex_lock(&lock);
    int known = nsheets == (int)(sizeof sheets / sizeof *sheets);
    for (int i = 0; i < nsheets; i++) known |= sheets[i].mem == p;
    if (!known && (s.blocks = malloc(size)) && (s.ready = malloc(size)) && (s.rgba = malloc((size_t)size * 4))) {
        for (int by = 0; by < s.h / 4; by++)
            for (int bx = 0; bx < s.w / 4; bx++) {
                uint8_t *b = s.blocks + (by * (s.w / 4) + bx) * 16;
                memcpy(b, p + block_at(&s, bx, by), 16);
                decode(b, s.rgba + ((size_t)by * s.w * 4 + bx * 4) * 4, s.w * 4);
            }
        int x0 = s.cw, x1 = -1, y0 = s.ch, y1 = -1;
        for (int y = 0; y < s.ch; y++)
            for (int x = 0; x < s.cw; x++)
                if (cell_row(&s, s.rgba, CELL_A, y)[4 * x + 3] > 40)
                    x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1, y0 = y < y0 ? y : y0, y1 = y > y1 ? y : y1;
        if (x1 > x0) {
            s.scale = (float)(x1 - x0 + 1) / 70;
            s.cx = (float)(x0 + x1 + 1) / 2, s.cy = (float)(y0 + y1 + 1) / 2;
            sheets[nsheets] = s;
            __atomic_store_n(&nsheets, nsheets + 1, __ATOMIC_RELEASE);
            rt32_log("glyphs: button font %dx%d at %#x", s.w, s.h, mem);
        }
    }
    plat_mutex_unlock(&lock);
}

// The sheets are drawn on a thread of their own, a tenth of a second at most, and copied over the game's at a present.
enum { IDLE, DRAWING, READY };
static struct { int state, count, style, layout; InputMap map; } job;
static void draw_main(void *arg) {
    (void)arg;
    for (int i = 0; i < job.count; i++) redraw(&sheets[i], &job.map, job.style, job.layout);
    __atomic_store_n(&job.state, READY, __ATOMIC_RELEASE);
}

void glyphs32_frame(void) {                                // before each present
    static uint32_t shown;
    static int drawn, shown_style = -1;
    int n = __atomic_load_n(&nsheets, __ATOMIC_ACQUIRE), state = __atomic_load_n(&job.state, __ATOMIC_ACQUIRE);
    if (!n || state == DRAWING) return;
    if (state == READY) {
        static const char *const names[] = {"Nintendo", "Xbox", "PlayStation", "keyboard and mouse"};
        for (int i = 0; i < job.count; i++) {
            size_t size = (size_t)sheets[i].w * sheets[i].h;
            if (!is_font(sheets[i].mem)) continue;
            memcpy(sheets[i].mem, sheets[i].ready, size);
            nvn_guest_written((uintptr_t)sheets[i].mem, size);
        }
        rt32_log("glyphs: %s prompts", names[job.style & 3]);
        job.state = IDLE;
    }
    // prompts = nintendo, xbox, playstation or pc; else the device in use
    const char *want = cfg_value("TOTK_PROMPTS");
    int style = want && *want && strcasecmp(want, "live") && strcasecmp(want, "auto") ? input_prompts_pick(want, NULL)
                                                                                      : input_prompts_active_style();
    uint32_t now = input_prompts_generation();
    if (now == shown && n == drawn && style == shown_style) return;
    job.count = n;
    job.style = style;
    job.layout = input_prompts_pad_layout();
    job.map = input_map;
    job.state = DRAWING;
    shown = now, drawn = n, shown_style = style;
    if (!plat_thread_spawn(draw_main, NULL, "button prompts", 0)) job.state = IDLE;
}

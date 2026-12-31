// See draw32.h.
#include <math.h>
#include <stdlib.h>

#include "draw32.h"
#include "text32.h"

static struct { uint8_t *pixels; int w, h, pitch; } to;
static float unit = 1, left, top;

static void blend(int x, int y, uint32_t color, int a) {   // a: 0 to 255
    if (x < 0 || y < 0 || x >= to.w || y >= to.h) return;
    uint32_t *p = (uint32_t *)(to.pixels + (size_t)y * (size_t)to.pitch) + x, was = *p, out = 0;
    for (int s = 0; s < 24; s += 8) {
        int from = was >> s & 255, want = color >> s & 255;
        out |= (uint32_t)(from + (want - from) * a / 255) << s;
    }
    *p = out;
}
void draw32_to(void *pixels, int w, int h, int pitch) {
    to.pixels = pixels, to.w = w, to.h = h, to.pitch = pitch;
    unit = fminf((float)w / W, (float)h / H);
    left = ((float)w - W * unit) / 2, top = ((float)h - H * unit) / 2;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) ((uint32_t *)(to.pixels + (size_t)y * (size_t)pitch))[x] = BACK;
}
void draw32_point(float x, float y, float *ux, float *uy) { *ux = (x - left) / unit, *uy = (y - top) / unit; }

void draw32_box(float x, float y, float w, float h, float round, uint32_t color) {
    x = left + x * unit, y = top + y * unit, w *= unit, h *= unit, round *= unit;
    int in = (int)ceilf(round) + 1, x0 = (int)x + in, x1 = (int)(x + w) - in;   // from x0 to x1 only the upper and lower edges are soft
    if (x0 < 0) x0 = 0;
    if (x1 > to.w) x1 = to.w;
    for (int j = (int)y; j < (int)(y + h + 1); j++)
        for (int i = (int)x; i < (int)(x + w + 1); i++) {
            if (i == x0 && x1 > x0 && j >= 0 && j < to.h && (float)j >= y + 1 && (float)j + 2 <= y + h) {
                uint32_t *row = (uint32_t *)(to.pixels + (size_t)j * (size_t)to.pitch);
                for (; i < x1; i++) row[i] = color;
            }
            float dx = fabsf((float)i + .5f - x - w / 2) - w / 2 + round, dy = fabsf((float)j + .5f - y - h / 2) - h / 2 + round;
            float d = hypotf(dx > 0 ? dx : 0, dy > 0 ? dy : 0) + fminf(fmaxf(dx, dy), 0) - round;
            if (d < .5f) blend(i, j, color, d < -.5f ? 255 : (int)(255 * (.5f - d)));
        }
}
float draw32_wide(const char *s, float size) { return text32_width(s, size * unit) / unit; }
void draw32_words(float x, float y, float size, uint32_t color, int align, const char *s) {
    size *= unit;
    float wide = text32_width(s, size);
    x = left + x * unit - wide * (float)align / 2, y = top + y * unit;
    int x0 = (int)x - 2, w = (int)wide + 6, h = (int)(size * 1.4f), y0 = (int)(y - size);
    uint8_t *cover = calloc((size_t)w * (size_t)h + 1, 1);
    if (!cover) return;
    text32_draw(cover, w, h, s, x - (float)x0, y - (float)y0, size);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            if (cover[j * w + i]) blend(x0 + i, y0 + j, color, cover[j * w + i]);
    free(cover);
}
void draw32_head(const char *title) {
    draw32_words(60, 78, 34, WHITE, 0, title);
    draw32_box(60, 94, 46, 4, 2, LEAF);
}

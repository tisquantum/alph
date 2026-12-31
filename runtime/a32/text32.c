// See text32.h. The font has Latin, Greek and Cyrillic letters; others, as in a file's name, show as boxes.
#include <math.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wc23-extensions"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "third_party/imgui/imstb_truetype.h"

#include "text32.h"

static const unsigned char roboto[] = {
#embed "../ui/fonts/Roboto-Medium.ttf"
};
static stbtt_fontinfo font;
__attribute__((constructor)) static void open_font(void) { stbtt_InitFont(&font, roboto, 0); }
static float scale_for(float size) { return stbtt_ScaleForMappingEmToPixels(&font, size); }
static int next(const char **t) {                          // a character of UTF-8, 0 at the end
    const unsigned char *s = (const unsigned char *)*t;
    int more = *s >= 0xf0 ? 3 : *s >= 0xe0 ? 2 : *s >= 0xc0 ? 1 : 0, c = more ? *s & (0x3f >> more) : *s;
    if (!*s) return 0;
    for (s++; more && (*s & 0xc0) == 0x80; more--) c = c << 6 | (*s++ & 0x3f);
    *t = (const char *)s;
    return c;
}
static float step(int c, const char *rest, float scale) {  // from this character to the next
    int advance, bearing, after = next(&rest);
    stbtt_GetCodepointHMetrics(&font, c, &advance, &bearing);
    return scale * (float)(advance + (after ? stbtt_GetCodepointKernAdvance(&font, c, after) : 0));
}

float text32_width(const char *t, float size) {
    float scale = scale_for(size), x = 0;
    for (int c; (c = next(&t));) x += step(c, t, scale);
    return x;
}

void text32_draw(uint8_t *cover, int w, int h, const char *t, float x, float baseline, float size) {
    float scale = scale_for(size);
    for (int c; (c = next(&t)); x += step(c, t, scale)) {
        int gw, gh, left, top;
        unsigned char *g = stbtt_GetCodepointBitmapSubpixel(&font, scale, scale, x - floorf(x), 0, c, &gw, &gh, &left, &top);
        if (!g) continue;                                  // a space
        left += (int)floorf(x), top += (int)lroundf(baseline);
        for (int j = 0; j < gh; j++)
            for (int i = 0; i < gw; i++) {
                int px = left + i, py = top + j;
                if (px >= 0 && py >= 0 && px < w && py < h && g[j * gw + i] > cover[py * w + px]) cover[py * w + px] = g[j * gw + i];
            }
        stbtt_FreeBitmap(g, NULL);
    }
}

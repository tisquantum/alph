// See text32.h. ASCII only: names of keys, and the notices of online play.
#ifndef _WIN32
#include <math.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wc23-extensions"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "third_party/imgui/imstb_truetype.h"

#include "platform/platform.h"
#include "text32.h"

static const unsigned char roboto[] = {
#embed "../ui/fonts/Roboto-Medium.ttf"
};
static stbtt_fontinfo font;
static void open_font(void *arg) {
    (void)arg;
    stbtt_InitFont(&font, roboto, 0);
}
static float scale_for(float size) {
    static PlatOnce once = PLAT_ONCE_INIT;
    plat_once(&once, open_font, NULL);
    return stbtt_ScaleForMappingEmToPixels(&font, size);
}
static float step(const char *t, float scale) {            // from this character to the next
    int advance, bearing;
    stbtt_GetCodepointHMetrics(&font, (unsigned char)*t, &advance, &bearing);
    return scale * (float)(advance + (t[1] ? stbtt_GetCodepointKernAdvance(&font, (unsigned char)*t, (unsigned char)t[1]) : 0));
}

float text32_width(const char *t, float size) {
    float scale = scale_for(size), x = 0;
    for (; *t; t++) x += step(t, scale);
    return x;
}

void text32_draw(uint8_t *cover, int w, int h, const char *t, float x, float baseline, float size) {
    float scale = scale_for(size);
    for (; *t; x += step(t, scale), t++) {
        int gw, gh, left, top;
        unsigned char *g = stbtt_GetCodepointBitmapSubpixel(&font, scale, scale, x - floorf(x), 0, (unsigned char)*t, &gw, &gh, &left, &top);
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
#else
typedef int text32_unused;
#endif

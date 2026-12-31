// The look of Alph's own windows: rounded boxes and text on a picture of 32 bits a pixel, laid out in units that fit any size
// of window. The start screen (start32.c) and the setup of a release (alph/launcher.c) are drawn with it. Needs nothing of the system.
#pragma once
#include <stdint.h>

enum { BACK = 0x10213a, PANEL = 0x183a5c, CHOSEN = 0x25557f, UNDER = 0x1d4468, LEAF = 0x80d060, WHITE = 0xf4f7fa, GREY = 0x9fb4c8,
       FAINT = 0x5f7893, WARN = 0xffb870, GRASS = 0x2f6b46, GRASS_LIT = 0x3b8557 };
enum { W = 960, H = 540 };                                 // the units

void draw32_to(void *pixels, int w, int h, int pitch);     // starts a picture: all of it BACK. pitch: bytes from row to row
void draw32_point(float x, float y, float *ux, float *uy); // pixels to units
void draw32_box(float x, float y, float w, float h, float round, uint32_t color);
void draw32_words(float x, float y, float size, uint32_t color, int align, const char *s);   // align: 0 from x on, 1 around it, 2 up to it
float draw32_wide(const char *s, float size);
void draw32_head(const char *title);

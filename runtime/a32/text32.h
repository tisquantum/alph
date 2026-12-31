// Text without the system's help: for the start screen, and for all else on hosts other than Windows (text32.c): Roboto, UTF-8, one byte of coverage a pixel.
#pragma once
#include <stdint.h>

float text32_width(const char *t, float size);             // size: of the font's em, in pixels
void text32_draw(uint8_t *cover, int w, int h, const char *t, float x, float baseline, float size);   // from x on, clipped

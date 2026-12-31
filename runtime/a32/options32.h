// The settings page (options32.c): shown by the start screen (start32.c) and over the running game (overlay32.c). It draws
// with draw32.h into the picture begun by whoever shows it, and is told what the player does.
#pragma once

enum { OPT_NONE, OPT_UP, OPT_DOWN, OPT_LEFT, OPT_RIGHT, OPT_ENTER, OPT_BACK, OPT_ERASE, OPT_PREV, OPT_NEXT };

void options32_open(int in_game);
int options32_act(int what);                               // 0: the player leaves the page
int options32_click(float x, float y);                     // in draw32.h's units; the same
void options32_hover(float x, float y);                    // -1, -1: the mouse is not in use
int options32_waiting(void);                               // the page waits for a key (1) or a gamepad input (2) to bind
void options32_got(int key, int pad);                      // KEY_ and PAD_ of input_map.h; both 0: given up
int options32_tick(void);                                  // now and then: saves; 1: the page looks different now
void options32_save(void);                                 // when the page is left
void options32_draw(int by_pad, int pad_kind);             // pad_kind: PAD_KIND_ of input_map.h

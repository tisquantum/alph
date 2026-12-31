// The screen before the game (start32.c): play alone, or with somebody online.
#pragma once
#include "net32.h"

// Shows the menu until the player has chosen. 1: go on, with `o` as it was for a game alone, or filled in for one online;
// 0: the player closes Alph. `said`: a line to show first, NULL for none.
int start32(Net32Options *o, const char *version, const char *said);
void start32_close(void);
void start32_code(char room[16]);                          // a new invite code
int start32_code_read(const char *typed, char room[16]);   // as a player types it: any case, with spaces or without
const char *start32_code_show(const char *room);           // in two halves, to read out
const char *start32_relay(void);

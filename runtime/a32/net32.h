// Online co-op's connection (net32.c). The session is what the host decides: sync32.c packs and reads it.
#pragma once
#include <stdint.h>

#define NET32_PROTOCOL 5                                   // raise it whenever two versions would compute different things
#define NET32_PORT 35100
#define NET32_RELAY_PORT 35101

// stick: left x, y, right x, y. mouse: 1 it moves the throw cursor, 2 the camera with the cursor in its view; point: its way there, in counts times NET32_POINT; look:
// the same of its way for the camera
typedef struct { uint64_t buttons; int32_t stick[4]; int16_t point[2], look[2]; int mouse; } NetInput;
#define NET32_POINT 16
#define NET32_RELAY "piks3.fly.dev"                        // unless `relay` in alph.ini names another: relay/README.md

enum { NET32_CONNECTING, NET32_OPEN, NET32_LOADING };      // reaching the other side; a player can join; getting the host's save
// host, or join an address; either through a relay. tick: called many times a second until both are ready; not 0 gives up.
typedef struct Net32Options { int host; const char *join, *relay, *room; uint16_t port; int (*tick)(int state);
                              const char *name, *version; int wants; } Net32Options;   // name: the relay lists the host's game under it

// The games on the relay's list. net32_list: called often while the list is open; how many there are, or -1 with no news.
enum { NET32_GAMES = 24 };
enum { WANTS_ANY, WANTS_STORY, WANTS_MISSION, WANTS_BINGO, WANTS_N };
typedef struct { char room[16], name[17], version[9]; int wants, minutes, total; } Net32Game;
int net32_list_open(const char *relay);                    // 0: there is no computer of that name
int net32_list(const Net32Game **games);
void net32_list_close(void);

// Connects, and returns 1 when both are ready. id: what both must have the same of. The joiner gets the host's session.
// 0, with `tick` alone: it did not come about, and net32_trouble says why ("" when tick gave up).
int net32_start(const Net32Options *o, const uint8_t id[32], const uint8_t *session, uint32_t size, uint8_t **got, uint32_t *got_size);
const char *net32_trouble(void);
void net32_exchange(uint32_t step, const NetInput *local, NetInput both[2]);           // both players' input for the step
int net32_peek(uint32_t step, int player, NetInput *in);   // the input of a step to come; 0 if it is not known yet
void net32_check(uint32_t step, uint64_t check);           // a checksum of the simulation before the step
int net32_me(void);                                        // 0 player 1, the host; 1 player 2
void net32_stop(void);

// sync32.c: agrees on the session, and returns the save folder to play with, or NULL as net32_start does. course and progress: the host's.
const char *sync32_online(const Net32Options *o, const uint8_t id[32], const char *save, char course[8], int *progress);

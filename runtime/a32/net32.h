// Online co-op's connection (net32.c). The session is what the host decides: sync32.c packs and reads it.
#pragma once
#include <stdint.h>

#define NET32_PROTOCOL 2                                   // raise it whenever two versions would compute different things
#define NET32_PORT 35100
#define NET32_RELAY_PORT 35101

typedef struct { uint64_t buttons; int32_t stick[4]; } NetInput;                      // left x, y, right x, y
typedef struct Net32Options { int host; const char *join, *relay, *room; uint16_t port; } Net32Options;   // host, or join an address; either through a relay

// Connects, and returns when both are ready. id: what both must have the same of. The joiner gets the host's session.
uint8_t *net32_start(const Net32Options *o, const uint8_t id[32], const uint8_t *session, uint32_t size, uint32_t *got);
void net32_exchange(uint32_t step, const NetInput *local, NetInput both[2]);           // both players' input for the step
int net32_peek(uint32_t step, int player, NetInput *in);   // the input of a step to come; 0 if it is not known yet
void net32_check(uint32_t step, uint64_t check);           // a checksum of the simulation before the step
int net32_me(void);                                        // 0 player 1, the host; 1 player 2
void net32_stop(void);

// sync32.c: agrees on the session, and returns the save folder to play with. course and progress: the host's.
const char *sync32_online(const Net32Options *o, const uint8_t id[32], const char *save, char course[8], int *progress);

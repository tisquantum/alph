// Frames that leave no trace in the game: undo32.c.
#pragma once
#include <stdint.h>

void undo32_start(void);                   // before the guest's memory is written
int undo32_begin(void);                    // what follows will be undone; 0: not possible now
void undo32_end(void);                     // back to there
int undo32_now(void);                      // between the two
void *undo32_at(uint32_t a, uint32_t n);   // guest memory that the host may be about to write
void undo32_gone(uint32_t a, uint32_t n);  // guest memory that was given back

// fs32.c and movie32.c: their parts
void fs32_undo(int end);
int movie32_open(void);
void movie32_undo(void);
// kernel32.c: its part of begin and end
int kern32_mark(void);
int kern32_undo(void);
void kern32_settle(void);                  // the other threads go on until all of them wait

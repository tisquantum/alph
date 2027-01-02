// Host versions of SDK functions. rt32_override replaces a guest function wherever it is reached through its address,
// which is how every import and every call between SDK objects goes.
#pragma once
#include "kernel32.h"

#define RESULT(module, description) ((module) | (description) << 9)

void rt32_override(const char *symbol, Fn32 fn);           // stops when no module defines the symbol
uint32_t rt32_symbol(const char *name);                    // 0 when none defines it

A32_INL uint32_t arg_stack(const Cpu32 *c, int i) { return ld_u32(c->r[13] + 4 * (uint32_t)i); }
A32_INL uint64_t arg_pair(const Cpu32 *c, int reg) { return (uint64_t)c->r[reg + 1] << 32 | c->r[reg]; }
A32_INL const char *guest_str(uint32_t a) { return a ? (const char *)(uintptr_t)a : ""; }

void host32_return_0(Cpu32 *c);
void host32_return_1(Cpu32 *c);

void services32_bind(void);
void devices32_bind(void);
void input32_bind(void);
void frame32_idle(uint64_t ns);                    // this machine waited so long for its display or the other player
int sync32_point(int player, float way[2]);         // online: of their mouse for the throw cursor, 0 if it has none
int sync32_next_sticks(int player, int32_t was[4], int32_t now[4]);   // online: of this step and the next, 0 if not known
int sync32_look(int player, float way[2]);          // online: the same of the way their mouse turns the camera
int frame32_pointing(void);                        // frame32.c: 1 the mouse moves the throw cursor, 2 it turns the view with it
double frame32_rate(void);                         // frame32.c: frames shown a second, 0 for the game's own 30
void swarm32_input(int player, uint64_t *buttons, int32_t sticks[4]);   // swarm32.c: takes the right stick
void swarm32_step(void);
int swarm32_player_of(uint32_t leader);                 // -1: nobody
int swarm32_push(struct Cpu32 *c, uint32_t camera);
int swarm32_controls(int player);                       // 0 in a menu, a cutscene, while the game is paused
void input32_sticks(int player, int32_t was[4], int32_t now[4]);   // as the game last read them, and as they are
void glyphs32_texture(uint32_t mem, uint32_t w, uint32_t h, uint32_t size);   // glyphs32.c: a texture was set up
void glyphs32_frame(void);
void screen32_view(uint32_t *w, uint32_t *h);      // the shape alph.ini asks for, as a size
void screen32_online(uint32_t w, uint32_t h, int player);   // two such views side by side, of which this machine shows one
void screen32_viewport(int x, int y, int w, int h);
int screen32_crop(int crop[4]);       // once a frame: the part of the picture to show, 0 for all of it
int screen32_take_clear(void);        // 1 once after a movie moved to the middle of a picture of another shape
void settings32_start(void);                               // settings32.c: alph.ini
void settings32_frame(void);
void movie32_bind(void);
void movie32_frame(Cpu32 *c);                             // before each present: hands over the pictures that are due
// Makes the SystemEventType at event one that the host signals through the returned handle.
uint32_t host32_system_event(Cpu32 *c, uint32_t event, uint32_t clear_mode);
void nvn32_bind(void);
void notice32(const char *text, double seconds);          // a line above the game (notice32.c); 0 s: until the next, NULL: none
_Noreturn void notice32_fatal(const char *text);           // shows it for a moment, then stops the game
uint64_t nvn32_presents(void);       // frames the game has shown
void nvn32_report(void);
extern int nvn32_interval;
void sync32_start(void);              // sync32.c, ALPH_SYNC
void sync32_step(void);
int sync32_input(int player, uint64_t *buttons, int32_t stick[4]);   // online: the step's input of player 0 or 1
int sync32_player(void);              // online: which player plays at this machine, else -1
int sync32_on(void);
uint64_t sync32_time(void);           // the date while sync32_on, in seconds since 1970
void test32_frame(void);             // boot32.c, --progress
void prof32_start(const char *file, uint64_t after_ms);   // prof32.c, --profile
void prof32_write(void);
const char *save32_open(const char *dir);   // save32.c: the folder the game works in, a copy of dir
void save32_changed(const char *path);
int save32_commit(void);                    // 1 on success
void fs32_bind(const char *romfs, const char *save);

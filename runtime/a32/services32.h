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
void glyphs32_texture(uint32_t mem, uint32_t w, uint32_t h, uint32_t size);   // glyphs32.c: a texture was set up
void glyphs32_frame(void);
int screen32_take_clear(void);        // 1 once after a movie moved to the middle of a picture of another shape
void settings32_start(void);                               // settings32.c: alph.ini
void settings32_frame(void);
void movie32_bind(void);
void movie32_frame(Cpu32 *c);                             // before each present: hands over the pictures that are due
// Makes the SystemEventType at event one that the host signals through the returned handle.
uint32_t host32_system_event(Cpu32 *c, uint32_t event, uint32_t clear_mode);
void nvn32_bind(void);
uint64_t nvn32_presents(void);       // frames the game has shown
void nvn32_report(void);
extern int nvn32_interval;
void test32_frame(void);             // boot32.c, --progress
void prof32_start(const char *file, uint64_t after_ms);   // prof32.c, --profile
void prof32_write(void);
const char *save32_open(const char *dir);   // save32.c: the folder the game works in, a copy of dir
void save32_changed(const char *path);
int save32_commit(void);                    // 1 on success
void fs32_bind(const char *romfs, const char *save);

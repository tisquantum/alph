// The 32-bit runtime around lifted code: module table, dispatch, guest threads' entry and logging.
#pragma once
#include "cpu32.h"

typedef struct { uint32_t addr; Fn32 fn; } Rt32Fn;

typedef struct {
    const char *name;
    uint32_t base, size, text_size, rodata, data, init, fini;   // rodata and data are offsets, init and fini addresses
    const Rt32Fn *fns;
    const uint32_t *fn_count;
} Rt32Module;

extern const Rt32Module rt32_modules[];
extern const int rt32_module_count;

// The size of the game's picture in the forms its code holds it, in the order of recomp/a32/screen.py KINDS (screen32.c),
// and the literals of that size in its memory, ended by address 0 (generated screen.c).
typedef struct { uint32_t addr, kind; } Rt32Literal;
extern const Rt32Literal rt32_screen_literals[];
void screen32_start(int shaped);   // after load_images: 0 for 1280x720, 1 for the shape aspect_ratio asks for

__attribute__((noreturn, format(printf, 1, 2))) void rt32_fatal(const char *fmt, ...);
__attribute__((format(printf, 1, 2))) void rt32_log(const char *fmt, ...);
void rt32_backtrace(const Cpu32 *c, int max);                      // return addresses found on the guest stack
const char *rt32_describe(uint32_t addr, char *buf, size_t n);      // module+offset and the nearest export

// Calls the guest function at addr with up to four arguments; returns R0.
uint32_t rt32_call(Cpu32 *c, uint32_t addr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);
uint32_t rt32_call_aside(Cpu32 *c, uint32_t addr, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);   // not counted in the thread's turn
// The guest address of a host function: guest code reaches it through a pointer or a patched import.
uint32_t rt32_host_function(const char *name, Fn32 fn);

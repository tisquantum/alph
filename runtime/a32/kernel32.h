// The 32-bit kernel's interface to the rest of the runtime, and the guest address space it manages.
#pragma once
#include <stdio.h>

#include "platform/platform.h"
#include "runtime32.h"

// All below 4 GiB and above what Windows places there; the modules start at 0x02000000 (recomp/a32/gen.py).
#define TLS_ADDR 0x01800000u
#define TLS_REGION_SIZE 0x20000u
#define STACK_ADDR 0x01C00000u        // the main thread's
#define STACK_SIZE 0x00200000u        // main.npdm asks for 1 MiB
#define STACK_REGION 0x40000000u      // where the SDK maps thread stacks
#define STACK_REGION_SIZE 0x20000000u
#define HEAP_ADDR 0x80000000u          // Windows owns the page at 0x7FFE0000
uint64_t kern32_heap_size(void);
extern int kern32_lockstep;            // the guest depends on its input alone; set before the first guest thread starts
uint64_t kern32_now_ns(void);          // the time that waits are measured in: virtual with lockstep
uint64_t kern32_read_clock(void);
void kern32_start_clock(uint64_t ns);  // moves the start of the virtual time
void kern32_sleep_until(uint64_t ns);
void kern32_timer(uint64_t period_ns, void (*fn)(void *), void *arg);   // lockstep: called while no guest thread runs
void kern32_timer_stop(void (*fn)(void *), void *arg);
#define HEAP_MAX 0x70000000u           // the game takes 0x60900000 and 0x3400000 at once
#define MEMORY_TOTAL (HEAP_MAX + MEMORY_FIXED)   // the game makes all of it but the used part its heap
#define MEMORY_FIXED 0x06000000ull    // code, stacks and thread-local storage counted as used

extern int rt32_trace_svc;
extern int kern32_no_services;         // a connection to an OS service ends the run

void kern32_run_main(void (*fn)(Cpu32 *c), uint32_t sp);   // fn becomes the guest's main thread; returns when it ends
uint32_t kern32_main_handle(void);
void sync32_turn(const Cpu32 *c, uint32_t thread);         // sync32.c: for its record
Cpu32 *kern32_cpu(void);                                   // the calling guest thread's, NULL on a host thread
uint64_t kern32_svc_count(void);
void kern32_report(void);
int kernel32_test(void);                                   // kernel32_test.c; 0 when everything passed
void kern32_name_thread(uint32_t handle, const char *name);

// Around host work that may block: the thread gives up its virtual core meanwhile.
void kern32_away(void);
void kern32_back(void);

void kern32_event_new(uint32_t *writable, uint32_t *readable);
void kern32_event_signal(uint32_t handle);                 // from any thread
uint32_t kern32_event_readable(uint32_t writable);
uint32_t kern32_object_new(int kind, void *object);        // gfx32.h describes these
void *kern32_object_get(uint32_t handle, int kind);
void kern32_close(uint32_t handle);

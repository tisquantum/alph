// Between the 32-bit runtime and the graphics and audio code it shares with the 64-bit one. Free of both sides' headers,
// whose names overlap.
#pragma once
#include <stddef.h>
#include <stdint.h>

#define GFX32_HEAP 0x80000000ull       // kernel32.h HEAP_ADDR, HEAP_MAX
#define GFX32_HEAP_END 0xF0000000ull

void gfx32_start(const char *gpu);                         // gpu: NULL for Vulkan, "null" for no drawing
// Ends the run at that frame, saving its picture if path; with every, saves one every so many frames instead.
void gfx32_shot(const char *path, uint64_t frame, uint64_t every, uint64_t from);
double frame32_rate(void);                                 // frames shown a second, 0 for the game's own 30

__attribute__((noreturn, format(printf, 1, 2))) void rt32_fatal(const char *fmt, ...);
__attribute__((format(printf, 1, 2))) void rt32_log(const char *fmt, ...);
uint64_t rt32_counter(void);
void gfx32_picture(int w, int h);      // the size the game draws its picture at: internal_resolution enlarges it
const int *screen32_shown(void);      // the part of the picture last presented (x, y, w, h), NULL for all of it
void kern32_away(void);
void kern32_back(void);
const char *rt32_describe(uint32_t addr, char *buf, size_t n);
void kern32_event_new(uint32_t *writable, uint32_t *readable);
uint32_t kern32_event_readable(uint32_t writable);
void kern32_event_signal(uint32_t handle);
uint32_t kern32_object_new(int kind, void *object);        // a handle to an object of ipc.c: a session, transfer memory
void *kern32_object_get(uint32_t handle, int kind);        // NULL when the handle is something else
void kern32_close(uint32_t handle);

// The SVCs of ipc.c: CreateTransferMemory, ConnectToNamedPort and the two SendSyncRequests, on r0-r3.
void ipc32_svc(uint32_t r[4], uint32_t n, uint32_t message_buffer);
void ipc_handle_closed(int kind, void *object);

// audio_mixer.c: a second source of sound (audren.h).
extern int (*audren_clock)(uint64_t period_ns, void (*tick)(void *), void *renderer);
extern void (*volatile audren_extra)(float *stereo, int frames);

// The renderer's shader and pipeline caches (vk_pipeline.c)
void vk_pipeline_async_enable(void);
void vk_pipeline_prewarm(void);
void vk_pipeline_save(void);
int vk_pipeline_prepare_shaders(void);
int vk_pipeline_warm_shaders(void);

// NVN for 32-bit guests without drawing: objects keep the state the game reads back, memory pools and buffers map to
// guest memory, command buffers record nothing and windows hand out their textures at 60 Hz. It lets the game run its
// logic and loading until the Vulkan renderer is connected to this ABI.
//
// size_t, ptrdiff_t and pointers are 32 bits here; GPU addresses, texture handles and command handles are 64. The GPU
// address of a byte is its guest address. Object storage belongs to the game, so the structs below stay small.
#include <string.h>

#include "nvn_tex.h"
#include "services32.h"

typedef struct { uint32_t mem, size, flags; } Pool;                          // MemoryPoolBuilder and MemoryPool
typedef struct { uint32_t pool, offset, size; } Buffer;                      // BufferBuilder and Buffer
typedef struct { uint16_t w, h, d, levels, format, target; uint32_t flags, samples, stride, pool, offset; } Tex;   // both
typedef struct { uint32_t memory, size; } QueueBuilder;
typedef struct { uint32_t count, next, active, interval; uint32_t tex[4]; } Window;   // WindowBuilder and Window
typedef struct { uint32_t callback, data, command_size, control_size, recording; } Command;
_Static_assert(sizeof(Tex) <= 0x40 && sizeof(Window) <= 0x40, "NVN objects of the game are at least this large");

#define OBJ(T) ((T *)(uintptr_t)c->r[0])
#define COPY_INIT(T) (memcpy(OBJ(T), (const void *)(uintptr_t)c->r[1], sizeof(T)), c->r[0] = 1)
#define CLEAR(T) memset(OBJ(T), 0, sizeof(T))

static void ret64(Cpu32 *c, uint64_t v) { c->r[0] = (uint32_t)v; c->r[1] = (uint32_t)(v >> 32); }
static void ret_true(Cpu32 *c) { c->r[0] = 1; }
static void nothing(Cpu32 *c) { (void)c; }

// ---- device
// Tegra X1 limits by NVNdeviceInfo, the values of devinfo in runtime/nvn_api_core.c. The first two are the API version:
// the game goes on without graphics, silently, unless it is 53 with a minor of at least 312.
static const int devinfo[] = {
    53, 312, 14, 65536, 256, 8, 16, 4, 16, 32, 16, 4, 4, 4, 16, 32, 32, 256, 256, 4, 8, 512, 256, 2, 256, 4096, 131072, 16,
    1536, 1024, 64, 1536, 65535, 65535, 65535, 8, 1048576, 4096, 16, 4096, 1, 1, 1, 262144, 15, 2048, 1, 1, 14, 5, 1, 8,
    8, 4, 32, 128, 32, 128, 65536, 1, 4, 16384, 134217728, 2048, 16384, 16384, 1, 1, 1, 1, 5, 1, 1, 1, 1, 1, 1, 16, 1024,
    32, 4096, 65536, 65536, 256, 16384, 262144, 4096, 1, 4, 2, 0, 4096, 16384, 4096, 128, 4096,
};
static void device_integer(Cpu32 *c) {
    if (c->r[1] >= sizeof devinfo / sizeof *devinfo) rt32_fatal("nvn: unknown device property %#x", c->r[1]);
    st_u32(c->r[2], (uint32_t)devinfo[c->r[1]]);
}
static void texture_handle(Cpu32 *c) { ret64(c, (uint64_t)c->r[2] << 20 | c->r[1]); }   // (device, texture, sampler)
static void image_handle(Cpu32 *c) { ret64(c, c->r[1]); }
static void timestamp(Cpu32 *c) { ret64(c, plat_now_ns()); }
static void counter_time(Cpu32 *c) { ret64(c, ld_u64(c->r[1] + 8)); }      // (device, const NVNcounterData *): value, time

// ---- pools and buffers
static void pool_clear(Cpu32 *c) { CLEAR(Pool); }
static void pool_storage(Cpu32 *c) { OBJ(Pool)->mem = c->r[1]; OBJ(Pool)->size = c->r[2]; }
static void pool_flags(Cpu32 *c) { OBJ(Pool)->flags = c->r[1]; }
static void pool_init(Cpu32 *c) { COPY_INIT(Pool); }
static void pool_map(Cpu32 *c) { c->r[0] = OBJ(Pool)->mem; }
static void pool_address(Cpu32 *c) { ret64(c, OBJ(Pool)->mem); }
static void pool_get_flags(Cpu32 *c) { c->r[0] = OBJ(Pool)->flags; }
static void pool_get_size(Cpu32 *c) { c->r[0] = OBJ(Pool)->size; }

static uint32_t in_pool(uint32_t pool, uint32_t offset) { return pool ? ((Pool *)(uintptr_t)pool)->mem + offset : 0; }
static void buffer_clear(Cpu32 *c) { CLEAR(Buffer); }
static void buffer_storage(Cpu32 *c) { *OBJ(Buffer) = (Buffer){c->r[1], c->r[2], c->r[3]}; }
static void buffer_init(Cpu32 *c) { COPY_INIT(Buffer); }
static void buffer_map(Cpu32 *c) { c->r[0] = in_pool(OBJ(Buffer)->pool, OBJ(Buffer)->offset); }
static void buffer_address(Cpu32 *c) { ret64(c, in_pool(OBJ(Buffer)->pool, OBJ(Buffer)->offset)); }
static void buffer_get_size(Cpu32 *c) { c->r[0] = OBJ(Buffer)->size; }
static void buffer_get_pool(Cpu32 *c) { c->r[0] = OBJ(Buffer)->pool; }
static void buffer_get_offset(Cpu32 *c) { c->r[0] = OBJ(Buffer)->offset; }

// ---- textures
static nvn_texdesc desc(const Tex *t) {
    nvn_texdesc d;
    memset(&d, 0, sizeof d);
    d.width = t->w; d.height = t->h; d.depth = t->d; d.levels = t->levels;
    d.format = t->format; d.target = t->target; d.flags = (int)t->flags; d.samples = t->samples; d.stride = t->stride;
    return d;
}
static nvn_texlayout layout(const Tex *t) {
    nvn_texdesc d = desc(t);
    nvn_texlayout l;
    nvn_tex_layout(&d, &l);
    return l;
}
static void tex_clear(Cpu32 *c) { CLEAR(Tex); OBJ(Tex)->w = OBJ(Tex)->h = OBJ(Tex)->d = OBJ(Tex)->levels = 1; }
static void tex_size1(Cpu32 *c) { OBJ(Tex)->w = (uint16_t)c->r[1]; OBJ(Tex)->h = OBJ(Tex)->d = 1; }
static void tex_size2(Cpu32 *c) { OBJ(Tex)->w = (uint16_t)c->r[1]; OBJ(Tex)->h = (uint16_t)c->r[2]; OBJ(Tex)->d = 1; }
static void tex_size3(Cpu32 *c) { tex_size2(c); OBJ(Tex)->d = (uint16_t)c->r[3]; }
static void tex_storage(Cpu32 *c) { OBJ(Tex)->pool = c->r[1]; OBJ(Tex)->offset = c->r[2]; }
static void tex_init(Cpu32 *c) { COPY_INIT(Tex); }
static void tex_storage_size(Cpu32 *c) { c->r[0] = (uint32_t)layout(OBJ(Tex)).size; }
static void tex_alignment(Cpu32 *c) { c->r[0] = layout(OBJ(Tex)).align; }
static void tex_address(Cpu32 *c) { ret64(c, in_pool(OBJ(Tex)->pool, OBJ(Tex)->offset)); }
#define FIELD(name, field)                                                    \
    static void set_##name(Cpu32 *c) { OBJ(Tex)->field = c->r[1]; }           \
    static void get_##name(Cpu32 *c) { c->r[0] = OBJ(Tex)->field; }
FIELD(width, w) FIELD(height, h) FIELD(depth, d) FIELD(levels, levels) FIELD(format, format) FIELD(target, target)
FIELD(flags, flags) FIELD(samples, samples) FIELD(stride, stride)
static void get_tex_pool(Cpu32 *c) { c->r[0] = OBJ(Tex)->pool; }
static void get_tex_offset(Cpu32 *c) { c->r[0] = OBJ(Tex)->offset; }

// ---- queues, syncs and command buffers: all work is done as soon as it is submitted
static void queue_memory_size(Cpu32 *c) { c->r[0] = 0x10000; }
static void sync_wait(Cpu32 *c) { c->r[0] = 0; }                             // NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED
static void event_clear(Cpu32 *c) { memset(OBJ(uint8_t), 0, 8); }
static void event_storage(Cpu32 *c) { st_u32(c->r[0], c->r[1]); st_u32(c->r[0] + 4, c->r[2]); }
static void event_init(Cpu32 *c) { memcpy(OBJ(uint8_t), (void *)(uintptr_t)c->r[1], 8); c->r[0] = 1; }
static void event_value(Cpu32 *c) { c->r[0] = ld_u32(in_pool(ld_u32(c->r[0]), ld_u32(c->r[0] + 4))); }
static void event_signal(Cpu32 *c) { st_u32(in_pool(ld_u32(c->r[0]), ld_u32(c->r[0] + 4)), c->r[1]); }
static void cmd_event(Cpu32 *c) { st_u32(in_pool(ld_u32(c->r[1]), ld_u32(c->r[1] + 4)), c->r[2]); }

static void cmd_init(Cpu32 *c) { CLEAR(Command); c->r[0] = 1; }
static void cmd_memory(Cpu32 *c) { OBJ(Command)->command_size = c->r[3]; }   // (cmd, pool, offset, size)
static void cmd_control(Cpu32 *c) { OBJ(Command)->control_size = c->r[2]; }  // (cmd, memory, size)
static void cmd_callback(Cpu32 *c) { OBJ(Command)->callback = c->r[1]; }
static void cmd_callback_data(Cpu32 *c) { OBJ(Command)->data = c->r[1]; }
static void cmd_get_callback(Cpu32 *c) { c->r[0] = OBJ(Command)->callback; }
static void cmd_get_data(Cpu32 *c) { c->r[0] = OBJ(Command)->data; }
static void cmd_begin(Cpu32 *c) { OBJ(Command)->recording = 1; }
static void cmd_end(Cpu32 *c) {
    static uint32_t handles;
    OBJ(Command)->recording = 0;
    ret64(c, __atomic_add_fetch(&handles, 1, __ATOMIC_RELAXED));
}
static void cmd_recording(Cpu32 *c) { c->r[0] = OBJ(Command)->recording; }
static void cmd_size(Cpu32 *c) { c->r[0] = OBJ(Command)->command_size; }
static void cmd_control_size(Cpu32 *c) { c->r[0] = OBJ(Command)->control_size; }
static void zero(Cpu32 *c) { c->r[0] = 0; }

// ---- windows
static void window_clear(Cpu32 *c) { CLEAR(Window); OBJ(Window)->interval = 1; }
static void window_textures(Cpu32 *c) {                                      // (builder, count, NVNtexture *const *)
    Window *w = OBJ(Window);
    if (c->r[1] > 4) rt32_fatal("nvn: a window of %u textures", c->r[1]);
    w->count = w->active = c->r[1];
    for (uint32_t i = 0; i < w->count; i++) w->tex[i] = ld_u32(c->r[2] + 4 * i);
}
static void window_init(Cpu32 *c) { COPY_INIT(Window); }
static void window_interval(Cpu32 *c) { OBJ(Window)->interval = c->r[1]; }
static void window_get_interval(Cpu32 *c) { c->r[0] = OBJ(Window)->interval; }
static void window_active(Cpu32 *c) { OBJ(Window)->active = c->r[1]; }
static void window_get_active(Cpu32 *c) { c->r[0] = OBJ(Window)->active; }
static uint32_t next_texture(Window *w) {
    uint32_t n = w->active ? w->active : w->count;
    if (!n) rt32_fatal("nvn: a window without textures");
    uint32_t i = w->next % n;
    w->next = (i + 1) % n;
    return i;
}
static void window_acquire(Cpu32 *c) { st_u32(c->r[2], next_texture(OBJ(Window))); c->r[0] = 0; }   // (window, sync, int *)
static void queue_acquire(Cpu32 *c) {                                        // (queue, window, int *)
    st_u32(c->r[2], next_texture((Window *)(uintptr_t)c->r[1]));
    c->r[0] = 0;
}

static uint64_t presents;
uint64_t nvn32_presents(void) { return __atomic_load_n(&presents, __ATOMIC_RELAXED); }

static void present(Cpu32 *c) {                                              // (queue, window, index)
    static uint64_t due;
    uint32_t interval = ((Window *)(uintptr_t)c->r[1])->interval;
    uint64_t now = plat_now_ns(), step = 16666667ull * interval;
    due = due + step > now ? due + step : now;
    kern32_away();
    if (due > now) plat_sleep_ns(due - now);
    kern32_back();
    __atomic_add_fetch(&presents, 1, __ATOMIC_RELAXED);
}

// ---- names to functions
#define TEX_GET_SET(name, field) {"nvnTextureBuilderSet" name, set_##field}, {"nvnTextureBuilderGet" name, get_##field}, \
                                 {"nvnTextureGet" name, get_##field}
static const struct { const char *name; Fn32 fn; } known[] = {
    {"nvnDeviceInitialize", ret_true}, {"nvnDeviceGetInteger", device_integer},
    {"nvnDeviceGetTextureHandle", texture_handle}, {"nvnDeviceGetTexelFetchHandle", image_handle},
    {"nvnDeviceGetImageHandle", image_handle}, {"nvnDeviceGetSeparateTextureHandle", image_handle},
    {"nvnDeviceGetSeparateSamplerHandle", image_handle}, {"nvnDeviceGetCurrentTimestampInNanoseconds", timestamp},
    {"nvnDeviceGetTimestampInNanoseconds", counter_time},
    {"nvnMemoryPoolBuilderSetDefaults", pool_clear}, {"nvnMemoryPoolBuilderSetStorage", pool_storage},
    {"nvnMemoryPoolBuilderSetFlags", pool_flags}, {"nvnMemoryPoolBuilderGetFlags", pool_get_flags},
    {"nvnMemoryPoolBuilderGetSize", pool_get_size}, {"nvnMemoryPoolBuilderGetMemory", pool_map},
    {"nvnMemoryPoolInitialize", pool_init}, {"nvnMemoryPoolMap", pool_map}, {"nvnMemoryPoolGetFlags", pool_get_flags},
    {"nvnMemoryPoolGetSize", pool_get_size}, {"nvnMemoryPoolGetBufferAddress", pool_address},
    {"nvnBufferBuilderSetDefaults", buffer_clear}, {"nvnBufferBuilderSetStorage", buffer_storage},
    {"nvnBufferInitialize", buffer_init}, {"nvnBufferMap", buffer_map}, {"nvnBufferGetAddress", buffer_address},
    {"nvnBufferGetSize", buffer_get_size}, {"nvnBufferGetMemoryPool", buffer_get_pool},
    {"nvnBufferGetMemoryOffset", buffer_get_offset},
    {"nvnTextureBuilderSetDefaults", tex_clear}, {"nvnTextureBuilderSetSize1D", tex_size1},
    {"nvnTextureBuilderSetSize2D", tex_size2}, {"nvnTextureBuilderSetSize3D", tex_size3},
    {"nvnTextureBuilderSetStorage", tex_storage}, {"nvnTextureBuilderGetStorageSize", tex_storage_size},
    {"nvnTextureBuilderGetStorageAlignment", tex_alignment}, {"nvnTextureInitialize", tex_init},
    {"nvnTextureGetStorageSize", tex_storage_size}, {"nvnTextureGetTextureAddress", tex_address},
    {"nvnTextureGetMemoryPool", get_tex_pool}, {"nvnTextureGetMemoryOffset", get_tex_offset},
    {"nvnTextureBuilderGetStorageClass", ret_true}, {"nvnTextureGetStorageClass", ret_true},
    TEX_GET_SET("Width", width), TEX_GET_SET("Height", height), TEX_GET_SET("Depth", depth), TEX_GET_SET("Levels", levels),
    TEX_GET_SET("Format", format), TEX_GET_SET("Target", target), TEX_GET_SET("Flags", flags),
    TEX_GET_SET("Samples", samples), TEX_GET_SET("Stride", stride),
    {"nvnSamplerInitialize", ret_true}, {"nvnSamplerPoolInitialize", ret_true}, {"nvnTexturePoolInitialize", ret_true},
    {"nvnProgramInitialize", ret_true}, {"nvnProgramSetShaders", ret_true}, {"nvnProgramSetShadersExt", ret_true},
    {"nvnQueueInitialize", ret_true}, {"nvnQueueGetError", zero}, {"nvnQueueBuilderGetQueueMemorySize", queue_memory_size},
    {"nvnQueueBuilderGetMemorySize", queue_memory_size}, {"nvnSyncInitialize", ret_true}, {"nvnSyncWait", sync_wait},
    {"nvnQueueWaitSync", ret_true},
    {"nvnEventBuilderSetDefaults", event_clear}, {"nvnEventBuilderSetStorage", event_storage},
    {"nvnEventInitialize", event_init}, {"nvnEventGetValue", event_value}, {"nvnEventSignal", event_signal},
    {"nvnCommandBufferSignalEvent", cmd_event},
    {"nvnCommandBufferInitialize", cmd_init}, {"nvnCommandBufferAddCommandMemory", cmd_memory},
    {"nvnCommandBufferAddControlMemory", cmd_control}, {"nvnCommandBufferSetMemoryCallback", cmd_callback},
    {"nvnCommandBufferSetMemoryCallbackData", cmd_callback_data}, {"nvnCommandBufferGetMemoryCallback", cmd_get_callback},
    {"nvnCommandBufferGetMemoryCallbackData", cmd_get_data}, {"nvnCommandBufferBeginRecording", cmd_begin},
    {"nvnCommandBufferEndRecording", cmd_end}, {"nvnCommandBufferIsRecording", cmd_recording},
    {"nvnCommandBufferGetCommandMemorySize", cmd_size}, {"nvnCommandBufferGetCommandMemoryFree", cmd_size},
    {"nvnCommandBufferGetControlMemorySize", cmd_control_size}, {"nvnCommandBufferGetControlMemoryFree", cmd_control_size},
    {"nvnCommandBufferGetCommandMemoryUsed", zero}, {"nvnCommandBufferGetControlMemoryUsed", zero},
    {"nvnWindowBuilderSetDefaults", window_clear}, {"nvnWindowBuilderSetTextures", window_textures},
    {"nvnWindowBuilderSetPresentInterval", window_interval}, {"nvnWindowBuilderSetNumActiveTextures", window_active},
    {"nvnWindowInitialize", window_init}, {"nvnWindowSetPresentInterval", window_interval},
    {"nvnWindowGetPresentInterval", window_get_interval}, {"nvnWindowSetNumActiveTextures", window_active},
    {"nvnWindowGetNumActiveTextures", window_get_active}, {"nvnWindowAcquireTexture", window_acquire},
    {"nvnQueueAcquireTexture", queue_acquire}, {"nvnQueuePresentTexture", present},
};

// Calls whose results nobody reads (state, draws, debug labels) and getters not written yet end here. The first call of
// each is logged; a getter among them needs a function above.
static struct { const char *name; uint32_t address; int called; } procs[640];
static int nprocs;
static PlatMutex procs_lock = PLAT_MUTEX_INIT;

static void unwritten(Cpu32 *c) {
    for (int i = 0; i < nprocs; i++)
        if (procs[i].address == c->r[15]) {
            if (!__atomic_exchange_n(&procs[i].called, 1, __ATOMIC_RELAXED)
                && (strstr(procs[i].name, "Get") || !strncmp(procs[i].name, "nvnDevice", 9)))
                rt32_log("nvn: %s is not written yet", procs[i].name);
            break;
        }
    c->r[0] = 0;
}

static uint32_t proc(const char *name);
static void get_proc(Cpu32 *c) { c->r[0] = proc(guest_str(c->r[1])); }       // (device, name)
static void bootstrap(Cpu32 *c) { c->r[0] = proc(guest_str(c->r[0])); }      // (name)

static uint32_t proc(const char *name) {
    uint32_t a = 0;
    plat_mutex_lock(&procs_lock);
    for (int i = 0; i < nprocs && !a; i++)
        if (!strcmp(procs[i].name, name)) a = procs[i].address;
    if (!a && !strncmp(name, "nvn", 3) && nprocs < (int)(sizeof procs / sizeof *procs)) {
        Fn32 fn = unwritten;
        if (!strcmp(name, "nvnDeviceGetProcAddress")) fn = get_proc;
        for (size_t i = 0; i < sizeof known / sizeof *known; i++)
            if (!strcmp(known[i].name, name)) fn = known[i].fn;
        procs[nprocs].name = name;                                           // a constant of the game's module
        a = procs[nprocs].address = rt32_host_function(name, fn);
        nprocs++;
    }
    plat_mutex_unlock(&procs_lock);
    return a;
}

void nvn32_bind(void) {
    rt32_override("nvnBootstrapLoader", bootstrap);
    rt32_override("_ZN2nv18InitializeGraphicsEPvj", nothing);
    rt32_override("_ZN2nv20SetGraphicsAllocatorEPFPvjjS0_EPFvS0_S0_EPFS0_S0_jS0_ES0_", nothing);
    rt32_override("_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvjjS0_EPFvS0_S0_EPFS0_S0_jS0_ES0_", nothing);
}

// runtime/nvn_tex.c reads one debugging setting of the 64-bit runtime (cfg.c), which this build does not have.
const char *cfg_get(const char *name) { (void)name; return NULL; }

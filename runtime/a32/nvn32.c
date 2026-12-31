// NVN for 32-bit guests: hands the game's calls to the 64-bit runtime's front end (runtime/nvn_api_*.c), which records
// them for the back ends behind runtime/gfx.h.
//
// The front end keeps its objects inside the memory the caller gives it and stores 64-bit pointers there. A 32-bit
// game's NVN objects are smaller, so each of them has its host object in a table here. The game's object holds two
// words: the host object's place in the table and a check value made from the game object's address and kind. The game
// sets up textures in a temporary and copies them to where they stay, so a copy names the same host object, and every
// Initialize takes a new one. It finalizes the temporary too, which on the console leaves the copy intact, so a finalized
// object is kept for a long while and comes back to life when a copy is used. Builders have no Finalize: a builder's host
// object belongs to its address, and a copied builder gets one of its own when it is next used, because builders change
// after a copy. State objects and texture views are plain bits of the same size in both ABIs.
//
// tools/gen_nvn32.py writes one adapter per call from the prototypes; the macros below are its vocabulary.
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "nvn_api.h"
#define CPU32_STATE_ONLY              // both processors have helpers of the same names
#include "services32.h"
#include "undo32.h"

// ---- objects
#define KINDS(X)                                                                                                    \
    X(device, dev_t_, 0) X(deviceBuilder, dev_builder_t, 1) X(queue, queue_t, 0) X(queueBuilder, queue_builder_t, 1) \
    X(memoryPool, pool_t, 0) X(memoryPoolBuilder, pool_builder_t, 1) X(texturePool, dpool_t, 0)                     \
    X(samplerPool, dpool_t, 0) X(buffer, NVNbuffer, 0) X(bufferBuilder, NVNbufferBuilder, 1) X(texture, tex_t, 0)    \
    X(textureBuilder, tex_builder_t, 1) X(sampler, samp_t, 0) X(samplerBuilder, samp_builder_t, 1)                  \
    X(program, prog_t, 0) X(sync, sync_t, 0) X(event, ev_t, 0) X(eventBuilder, ev_builder_t, 1) X(window, win_t, 0)  \
    X(windowBuilder, win_builder_t, 1) X(commandBuffer, cmd_t, 0)
#define KIND_NAME(name, type, builder) K_##name,
enum { K_NONE, KINDS(KIND_NAME) K_COUNT };
#define KIND_ROW(name, type, builder) {#name, sizeof(type), builder},
static const struct { const char *name; uint32_t size; int builder; } kinds[] = {{"none", 0, 0}, KINDS(KIND_ROW)};

enum { FREED = 1, QUEUED = 2, AGAIN = 4 };                                   // Head.state
typedef struct { uint32_t guest, next; uint8_t kind, state, use; } Head;     // before each host object; use: times reused
_Static_assert(sizeof(Head) <= 16, "host objects are 16 byte aligned");
#define TABLE_BYTES (256u << 20)
#define BUCKETS 65536u
static uint8_t *table;
static uint32_t table_used = 16, buckets[BUCKETS];
static PlatMutex table_lock = PLAT_MUTEX_INIT;

static Head *head(uint32_t at) { return (Head *)(table + at); }
static void *body(uint32_t at) { return table + at + 16; }
static uint32_t check(uint32_t guest, int kind) { return guest ^ (0x4E560000u + (uint32_t)kind * 0x01010101u); }

// The game object's first word: place / 16 below, the low 8 bits of the use count above.
static void name(uint32_t guest, uint32_t at) {
    st_u32(guest, at >> 4 | (uint32_t)head(at)->use << 24);
    st_u32(guest + 4, check(guest, head(at)->kind));
}
static uint32_t named(uint32_t guest, int kind, uint32_t *owner) {           // 0 when the memory names no object of the kind
    uint32_t w = ld_u32(guest), at = (w & 0xFFFFFF) << 4;
    *owner = check(ld_u32(guest + 4), kind);
    if (!at || at >= __atomic_load_n(&table_used, __ATOMIC_ACQUIRE)) return 0;
    const Head *h = head(at);
    return h->kind == kind && h->use == w >> 24 && h->guest == *owner ? at : 0;
}

static uint32_t take(uint32_t guest, int kind) {                             // holding table_lock, as the four below
    uint32_t at = table_used, end = at + ((16 + kinds[kind].size + 15) & ~15u);
    if (end > TABLE_BYTES) rt32_fatal("nvn: more than %u MiB of objects", TABLE_BYTES >> 20);
    *head(at) = (Head){.guest = guest, .kind = (uint8_t)kind};
    __atomic_store_n(&table_used, end, __ATOMIC_RELEASE);
    return at;
}

// Finalized objects stand in line behind this many others of their kind before they are used again. Until then a copy of
// the game object, or commands the GPU has yet to run, may still use them.
#define KEEP_FREED 32768
static struct { uint32_t first, last, count, made; } line[K_COUNT];
static void line_add(uint32_t at) {
    int k = head(at)->kind;
    head(at)->next = 0;
    if (line[k].count++) head(line[k].last)->next = at;
    else line[k].first = at;
    line[k].last = at;
}
static uint32_t line_take(int k) {
    while (line[k].count > KEEP_FREED) {
        uint32_t at = line[k].first;
        Head *h = head(at);
        line[k].first = h->next;
        line[k].count--;
        if (h->state == (FREED | QUEUED)) return at;
        if (h->state & FREED) line_add(at);                                  // freed anew while it stood in line
        else h->state &= ~QUEUED;
        h->state &= ~AGAIN;
    }
    return 0;
}
static void release(uint32_t at) {
    Head *h = head(at);
    if (h->state & FREED) return;
    h->state |= FREED | (h->state & QUEUED ? AGAIN : 0);
    if (h->state & QUEUED) return;
    h->state |= QUEUED;
    line_add(at);
}

static void *host_new(uint32_t guest, int kind) {                            // at Initialize, or for a builder
    uint32_t owner, at;
    plat_mutex_lock(&table_lock);
    if (kinds[kind].builder) {
        uint32_t *b = &buckets[(guest >> 2 ^ guest >> 18 ^ (uint32_t)kind << 11) % BUCKETS];
        for (at = *b; at && (head(at)->guest != guest || head(at)->kind != kind);) at = head(at)->next;
        if (!at) {
            at = take(guest, kind);
            head(at)->next = *b;
            *b = at;
        }
    } else {
        at = named(guest, kind, &owner);
        if (at && owner == guest) release(at);                               // set up again without Finalize
        at = line_take(kind);
        if (at) {
            head(at)->guest = guest;
            head(at)->use++;
            head(at)->state = 0;
        } else {
            at = take(guest, kind);
            line[kind].made++;
        }
    }
    name(guest, at);
    plat_mutex_unlock(&table_lock);
    return body(at);
}

static void *host_find(uint32_t guest, int kind) {                           // NULL when the memory names no object
    uint32_t owner, at = named(guest, kind, &owner);
    if (!at) return NULL;
    if (owner != guest && kinds[kind].builder) return memcpy(host_new(guest, kind), body(at), kinds[kind].size);
    if (UNLIKELY(head(at)->state & FREED)) {                                 // finalized through another copy, still in use
        plat_mutex_lock(&table_lock);
        head(at)->state &= ~FREED;
        plat_mutex_unlock(&table_lock);
    }
    return body(at);
}

// The kinds the game copies keep their contents through Finalize, which empties the object. The back end has let go of a
// finalized texture's image, so a copy counts as a new texture there.
static size_t kept_bytes(int kind) {
    _Static_assert(sizeof(tex_t) <= 512, "FINALIZE's buffer");
    return kind == K_texture || kind == K_buffer ? kinds[kind].size : 0;
}
static void host_release(uint32_t guest, int kind, const void *kept, size_t n) {   // after Finalize
    uint32_t owner;
    plat_mutex_lock(&table_lock);
    uint32_t at = named(guest, kind, &owner);
    if (at) {
        memcpy(body(at), kept, n);
        if (kind == K_texture) ((tex_t *)body(at))->serial = nvn_new_serial();
        release(at);
    }
    plat_mutex_unlock(&table_lock);
}

static void report_times(void);
void nvn32_report(void) {
    report_times();
    for (int k = 1; k < K_COUNT; k++)
        if (line[k].made) rt32_log("nvn: %-13s %u host objects, %u finalized", kinds[k].name, line[k].made, line[k].count);
    rt32_log("nvn: object table %u KiB", table_used >> 10);
}

static uint64_t object(uint32_t guest, int kind, const char *call) {
    if (!guest) return 0;
    void *o = host_find(guest, kind);
    static const uint64_t blank[64];                                         // the game compares with empty objects
    if (!o && strstr(call, "Compare")) return (uintptr_t)blank;
    if (!o) rt32_fatal("nvn: %s got a %s at %#x that was never set up", call, kinds[kind].name, guest);
    return (uintptr_t)o;
}

// Whether Finalize has something to do: not for an object never set up, nor through a second copy.
static int is_live(uint32_t guest, int kind) {
    uint32_t owner, at = guest ? named(guest, kind, &owner) : 0;
    return at && !(head(at)->state & FREED);
}

static uint32_t guest_of(uint64_t host) { return host ? ((Head *)(uintptr_t)(host - 16))->guest : 0; }

// ---- what the adapters use
enum { ARRAY_MAX = 32 };
typedef struct {                                                             // translated arrays of one call
    uint64_t pointers[2][ARRAY_MAX];
    NVNbufferRange ranges[ARRAY_MAX];
    uint64_t shaders[8][3];
    int used;
} Arrays;

void nvnp_nvnQueueSubmitCommands(Cpu *c);
static void submit_held(void);
static uint64_t *pointer_array(Arrays *a, uint32_t n, const char *call) {
    if (n > ARRAY_MAX || a->used == 2) rt32_fatal("nvn: %s with an array of %u", call, n);
    return a->pointers[a->used++];
}
static uint64_t object_array(Arrays *a, uint32_t guest, uint32_t n, int kind, const char *call) {
    if (!guest) return 0;
    uint64_t *p = pointer_array(a, n, call);
    for (uint32_t i = 0; i < n; i++) p[i] = object(ld_u32(guest + 4 * i), kind, call);
    return (uintptr_t)p;
}
static uint64_t plain_array(Arrays *a, uint32_t guest, uint32_t n, const char *call) {
    if (!guest) return 0;
    uint64_t *p = pointer_array(a, n, call);
    for (uint32_t i = 0; i < n; i++) p[i] = ld_u32(guest + 4 * i);
    return (uintptr_t)p;
}
static uint64_t range_array(Arrays *a, uint32_t guest, uint32_t n, const char *call) {
    if (!guest) return 0;
    if (n > ARRAY_MAX) rt32_fatal("nvn: %s with %u buffer ranges", call, n);
    for (uint32_t i = 0; i < n; i++) a->ranges[i] = (NVNbufferRange){ld_u64(guest + 16 * i), ld_u32(guest + 16 * i + 8)};
    return (uintptr_t)a->ranges;
}
// {uint64 code address, control pointer, padding, in the Ext form a reserved word}; the host form takes 16 or 24 bytes
static uint64_t shader_array(Arrays *a, uint32_t guest, uint32_t n, uint32_t size, const char *call) {
    if (!guest) return 0;
    if (n > 6) rt32_fatal("nvn: %s with %u stages", call, n);
    uint64_t *p = a->shaders[0];
    for (uint32_t i = 0; i < n; i++, p += size / 8) {
        p[0] = ld_u64(guest + 16 * i);
        p[1] = ld_u32(guest + 16 * i + 8);
        if (size == 24) p[2] = ld_u32(guest + 16 * i + 12);
    }
    return (uintptr_t)a->shaders;
}
#define PAIR(r) arg_pair(c, r)
#define STACK_PAIR(i) ((uint64_t)arg_stack(c, (i) + 1) << 32 | arg_stack(c, i))
#define IN(i, value) (h.x[i] = (value))
#define IN_FLOAT(i) (h.v[i] = c->u32[i])
#define SUBMIT_HELD() submit_held()
#define FRESH(kind, a) (uintptr_t)host_new(a, K_##kind)
#define OBJECT(kind, a) object(a, K_##kind, call)
#define IS(kind, a) is_live(a, K_##kind)
#define FINALIZE(kind, name, a) do {                                                                                \
        uint8_t kept[512];                                                                                          \
        uint32_t guest = a;                                                                                         \
        size_t n = kept_bytes(K_##kind);                                                                            \
        memcpy(kept, (void *)(uintptr_t)h.x[0], n);                                                                 \
        nvnp_##name(&h);                                                                                            \
        host_release(guest, K_##kind, kept, n);                                                                     \
    } while (0)
#define OBJECTS(kind, a, n) object_array(&arrays, a, n, K_##kind, call)
#define POINTERS(a, n) plain_array(&arrays, a, n, call)
#define RANGES(a, n) range_array(&arrays, a, n, call)
#define SHADERS(a, n, size) shader_array(&arrays, a, n, size, call)
#define CALL(name) nvnp_##name(&h)
#define OUT() (c->r[0] = (uint32_t)h.x[0])
#define OUT_WIDE() (c->r[0] = (uint32_t)h.x[0], c->r[1] = (uint32_t)(h.x[0] >> 32))
#define OUT_FLOAT() (c->u32[0] = (uint32_t)h.v[0])
#define OUT_OBJECT() (c->r[0] = guest_of(h.x[0]))
#define ADAPTER(name, ...)                                                                                          \
    void nvnp_##name(Cpu *c);                                                                                       \
    static void to_##name(Cpu32 *c) {                                                                               \
        static const char call[] __attribute__((unused)) = #name;                                                   \
        Arrays arrays __attribute__((unused));                                                                      \
        Cpu h;                                                                                                      \
        arrays.used = 0;                                                                                            \
        h.sp = 0;                                                                                                   \
        h.x[30] = c->r[14];                                                                                         \
        __VA_ARGS__                                                                                                 \
    }
#include "nvn32_calls.inc"
void nvnp_nvnMemoryPoolMapVirtual(Cpu *c);

// A guest callback from the front end; only a command buffer's memory callback comes this way:
// (NVNcommandBuffer *, NVNcommandBufferMemoryEvent, size_t minimum, void *data).
uint64_t rt_call(Cpu *h, uint64_t fn, int n, ...) {
    (void)h;
    va_list ap;
    va_start(ap, n);
    uint32_t cmd = guest_of(va_arg(ap, uint64_t)), event = (uint32_t)va_arg(ap, uint64_t);
    uint32_t minimum = (uint32_t)va_arg(ap, uint64_t), data = (uint32_t)va_arg(ap, uint64_t);
    va_end(ap);
    return rt32_call(kern32_cpu(), (uint32_t)fn, cmd, event, minimum, data);
}

// ---- calls with an answer or a form of their own
static void device_integer(Cpu32 *c) {
    // This game's NVN is version 53, minor at least 312; with any other it goes on without graphics, silently.
    uint32_t what = c->r[1], out = c->r[2];
    to_nvnDeviceGetInteger(c);
    if (what == NVN_DEVICE_INFO_API_MAJOR_VERSION) st_u32(out, 53);
    if (what == NVN_DEVICE_INFO_API_MINOR_VERSION) st_u32(out, 312);
}

// NVNseparate*Handle is a struct of 8 bytes, so the caller passes where it goes before the arguments.
static void separate_texture(Cpu32 *c) { st_u64(c->r[0], c->r[2]); }
static void separate_sampler(Cpu32 *c) { st_u64(c->r[0], (uint64_t)c->r[2] << 20); }

// NVNmappingRequest: {pool, padding, int64 physical offset, int64 virtual offset, uint64 size, int storage class}, as on
// 64 bits but for the pool.
static void map_virtual(Cpu32 *c) {                                          // (pool, int count, const requests *)
    submit_held();
    uint32_t n = c->r[1];
    struct { uint64_t pool, rest[4]; } *r = malloc((n + 1) * sizeof *r);
    if (!r) rt32_fatal("nvn: no memory for %u mapping requests", n);
    for (uint32_t i = 0; i < n; i++) {
        memcpy(&r[i], (const void *)(uintptr_t)(c->r[2] + sizeof *r * i), sizeof *r);
        r[i].pool = object((uint32_t)r[i].pool, K_memoryPool, "nvnMemoryPoolMapVirtual");
    }
    Cpu h;
    h.x[0] = object(c->r[0], K_memoryPool, "nvnMemoryPoolMapVirtual");
    h.x[1] = n;
    h.x[2] = (uintptr_t)r;
    nvnp_nvnMemoryPoolMapVirtual(&h);
    c->r[0] = (uint32_t)h.x[0];
    free(r);
}

// A sampler is its parameters and nothing changes them after Initialize, so samplers with the same ones share a host
// object that stays for good. It belongs to address 0, which makes every copy of the game's object as good as the first;
// the game sets up tens of thousands and copies most of them.
static void sampler_initialize(Cpu32 *c) {                                   // (sampler, const builder *)
    static uint32_t first;                                                   // chained through Head.next
    const samp_builder_t *b = (const void *)(uintptr_t)object(c->r[1], K_samplerBuilder, "nvnSamplerInitialize");
    samp_t want = {NVN_SAMP_MAGIC, b->p};
    plat_mutex_lock(&table_lock);
    uint32_t at = first;
    while (at && memcmp(body(at), &want, sizeof want)) at = head(at)->next;
    if (!at) {
        at = take(0, K_sampler);
        memcpy(body(at), &want, sizeof want);
        head(at)->next = first;
        first = at;
        line[K_sampler].made++;
    }
    st_u32(c->r[0], at >> 4);
    st_u32(c->r[0] + 4, check(0, K_sampler));
    plat_mutex_unlock(&table_lock);
    c->r[0] = 1;
}

// The game submits about 1,800 command buffers a frame one by one, and each submission costs the back end a queue
// submission and a wait for its recorder. NVN starts work at a flush, a present or a sync, so submissions are held back
// and go out as one, before the first call that has to come after them (ORDERED in tools/gen_nvn32.py), or once enough
// have gathered to keep the GPU busy.
#define HOLD 256
static struct { uint64_t queue, handles[HOLD]; int n; } held;
static PlatMutex held_lock = PLAT_MUTEX_INIT;
static void lock_held(void) {                                                // its holder may wait for a core: wait without one
    if (plat_mutex_trylock(&held_lock)) return;
    int away = kern_core_away();
    plat_mutex_lock(&held_lock);
    if (away) {
        plat_mutex_unlock(&held_lock);
        kern_core_back(&away);
        lock_held();
    }
}
static void submit_locked(void) {
    if (!__atomic_load_n(&held.n, __ATOMIC_RELAXED)) return;
    Cpu h;
    h.x[0] = held.queue;
    h.x[1] = (uint64_t)held.n;
    h.x[2] = (uintptr_t)held.handles;
    nvnp_nvnQueueSubmitCommands(&h);
    __atomic_store_n(&held.n, 0, __ATOMIC_RELEASE);
}
static void submit_held(void) {
    if (!__atomic_load_n(&held.n, __ATOMIC_ACQUIRE)) return;
    lock_held();
    submit_locked();
    plat_mutex_unlock(&held_lock);
}
static void submit(Cpu32 *c) {                                               // (queue, int count, const handles *)
    uint64_t queue = object(c->r[0], K_queue, "nvnQueueSubmitCommands");
    lock_held();
    if (held.queue != queue) submit_locked();
    held.queue = queue;
    for (uint32_t i = 0; i < c->r[1]; i++) {
        if (held.n == HOLD) submit_locked();
        held.handles[held.n] = ld_u64(c->r[2] + 8 * i);
        __atomic_store_n(&held.n, held.n + 1, __ATOMIC_RELEASE);
    }
    plat_mutex_unlock(&held_lock);
}

static void nothing(Cpu32 *c) { (void)c; }

static uint64_t presents, first_ns, last_ns, worst_ns;
uint64_t nvn32_presents(void) { return __atomic_load_n(&presents, __ATOMIC_RELAXED); }

// Lockstep: the frame's length passes in the guest's time, wherever the host's display is.
static uint64_t asked_interval = 1;                                          // display refreshes per frame, as the game set it
static void lockstep_frame(void) {
    static uint64_t shown;
    if (undo32_now()) { kern32_settle(); return; }                           // no time passes in a frame that is undone
    uint64_t next = shown + asked_interval * 16666667, now = kern32_now_ns();
    shown = next > now ? next : now;
    kern32_sleep_until(shown);
}

int nvn32_interval = -1;                                                     // --interval N: display refreshes per frame
static void present_interval(Cpu32 *c) {                                     // (window, int refreshes)
    rt32_log("nvn: the game asks for %u display refreshes per frame%s", c->r[1], nvn32_interval < 0 ? "" : " (overridden)");
    asked_interval = c->r[1];
    if (nvn32_interval >= 0) c->r[1] = (uint32_t)nvn32_interval;
    to_nvnWindowSetPresentInterval(c);
}
static void present_interval_builder(Cpu32 *c) {                             // (builder, int refreshes)
    asked_interval = c->r[1];
    if (nvn32_interval >= 0) c->r[1] = (uint32_t)nvn32_interval;
    to_nvnWindowBuilderSetPresentInterval(c);
}
#define SETTLED 300                                                          // frames until loading is over
#define LATE 1000                                                            // of the last so many frames, a rate of their own
static uint64_t late_ns[LATE];
static void frame_times(uint64_t n) {
    uint64_t now = plat_now_ns();
    late_ns[n % LATE] = now;
    if (n == SETTLED) first_ns = now, worst_ns = 0;
    else if (n > SETTLED && now - last_ns > worst_ns) worst_ns = now - last_ns;
    last_ns = now;
}
static void report_times(void) {
    uint64_t n = nvn32_presents();
    if (n > SETTLED && last_ns > first_ns)
        rt32_log("frames %d to %llu: %.1f per second, the slowest took %.1f ms", SETTLED, (unsigned long long)n,
                 (double)(n - SETTLED) * 1e9 / (double)(last_ns - first_ns), (double)worst_ns / 1e6);
    if (n > SETTLED + LATE)
        rt32_log("the last %d frames: %.1f per second", LATE - 1, (LATE - 1) * 1e9 / (double)(last_ns - late_ns[(n + 1) % LATE]));
}
static void texture_initialize(Cpu32 *c) {                                   // (texture, const builder *)
    uint32_t guest = c->r[0];
    to_nvnTextureInitialize(c);
    if (!c->r[0]) return;
    const tex_t *t = host_find(guest, K_texture);
    if (t && (uintptr_t)t->mem >> 32 == 0) glyphs32_texture((uint32_t)(uintptr_t)t->mem, t->d.width, t->d.height, (uint32_t)t->L.size);
}
// Lockstep: whether the GPU is done is this machine's affair, so a wait ends with its work done and one answer.
static void sync_wait(Cpu32 *c) {                                            // (sync, uint64 ns)
    if (kern32_lockstep) c->r[2] = c->r[3] = ~0u;
    to_nvnSyncWait(c);
    if (kern32_lockstep && c->r[0] == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED) c->r[0] = NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
}
static void acquire(Cpu32 *c) {                                              // (window, sync, int *index): waits for the display
    uint64_t begun = plat_now_ns();
    to_nvnWindowAcquireTexture(c);
    frame32_idle(plat_now_ns() - begun);
}
static void present(Cpu32 *c) {
    settings32_frame();
    uint32_t args[3] = {c->r[0], c->r[1], c->r[2]};
    if (!undo32_now()) {
        glyphs32_frame();
        movie32_frame(c);
        test32_frame();
    }
    memcpy(c->r, args, sizeof args);
    int crop[4];
    if (screen32_crop(crop)) {
        Cpu h;
        h.x[0] = object(args[1], K_window, "nvnWindowSetCrop");
        for (int i = 0; i < 4; i++) h.x[i + 1] = (uint64_t)crop[i];
        nvnp_nvnWindowSetCrop(&h);
    }
    to_nvnQueuePresentTexture(c);
    frame_times(__atomic_add_fetch(&presents, 1, __ATOMIC_RELAXED));
    if (kern32_lockstep) lockstep_frame();
}

// The viewport of a movie in the middle of a wider or taller picture: what is around it becomes black first.
static void viewport(Cpu32 *c) {                                             // (command buffer, x, y, w, h)
    if (screen32_take_clear()) {
        uint32_t r[4], sp = c->r[13], h = arg_stack(c, 0), black = sp - 32;
        memcpy(r, c->r, sizeof r);
        c->r[1] = c->r[2] = 0, c->r[3] = 16384;
        st_u32(sp, 16384);
        to_nvnCommandBufferSetScissor(c);
        for (int i = 0; i < 4; i++) st_u32(black + 4 * i, i < 3 ? 0 : 0x3F800000);
        c->r[0] = r[0], c->r[1] = 0, c->r[2] = black, c->r[3] = 15;
        to_nvnCommandBufferClearColor(c);
        st_u32(sp, h);
        memcpy(c->r, r, sizeof r);
        to_nvnCommandBufferSetScissor(c);
        memcpy(c->r, r, sizeof r);
    }
    screen32_viewport((int)c->r[1], (int)c->r[2], (int)c->r[3], (int)arg_stack(c, 0));
    to_nvnCommandBufferSetViewport(c);
}

// ---- names to functions
static uint32_t proc(const char *name);
static void get_proc(Cpu32 *c) { c->r[0] = proc(guest_str(c->r[1])); }       // (device, name)
static void bootstrap(Cpu32 *c) { c->r[0] = proc(guest_str(c->r[0])); }      // (name)

static const struct { const char *name; Fn32 fn; } own[] = {
    {"nvnDeviceGetProcAddress", get_proc}, {"nvnDeviceGetInteger", device_integer},
    {"nvnDeviceGetSeparateTextureHandle", separate_texture}, {"nvnDeviceGetSeparateSamplerHandle", separate_sampler},
    {"nvnWindowSetPresentInterval", present_interval},
    {"nvnWindowBuilderSetPresentInterval", present_interval_builder}, {"nvnQueuePresentTexture", present}, {"nvnWindowAcquireTexture", acquire}, {"nvnMemoryPoolMapVirtual", map_virtual},
    {"nvnCommandBufferSetViewport", viewport}, {"nvnQueueSubmitCommands", submit}, {"nvnSamplerInitialize", sampler_initialize}, {"nvnTextureInitialize", texture_initialize},
    {"nvnSamplerFinalize", nothing}, {"nvnSyncWait", sync_wait},
};
#undef ADAPTER
#define ADAPTER(name, ...) {#name, to_##name},
static const struct { const char *name; Fn32 fn; } adapters[] = {
#include "nvn32_calls.inc"
};

static struct { const char *name; uint32_t address; } procs[640];
static int nprocs;
static PlatMutex procs_lock = PLAT_MUTEX_INIT;

static void unwritten(Cpu32 *c) {                                            // reached by its address, still in r15
    for (int i = 0; i < nprocs; i++)
        if (procs[i].address == c->r[15]) rt32_fatal("%s is not written", procs[i].name);
    rt32_fatal("an NVN call that is not written");
}

static uint32_t proc(const char *name) {
    uint32_t a = 0;
    plat_mutex_lock(&procs_lock);
    for (int i = 0; i < nprocs && !a; i++)
        if (!strcmp(procs[i].name, name)) a = procs[i].address;
    if (!a && !strncmp(name, "nvn", 3) && nprocs < (int)(sizeof procs / sizeof *procs)) {
        Fn32 fn = unwritten;
        for (size_t i = 0; i < sizeof adapters / sizeof *adapters; i++)
            if (!strcmp(adapters[i].name, name)) fn = adapters[i].fn;
        for (size_t i = 0; i < sizeof own / sizeof *own; i++)
            if (!strcmp(own[i].name, name)) fn = own[i].fn;
        procs[nprocs].name = name;                                           // a constant of the game's module
        a = procs[nprocs].address = rt32_host_function(name, fn);
        nprocs++;
    }
    plat_mutex_unlock(&procs_lock);
    return a;
}

void nvn32_bind(void) {
    table = plat_mem_alloc(TABLE_BYTES);
    if (!table) rt32_fatal("nvn: no memory for the object table");
    rt32_override("nvnBootstrapLoader", bootstrap);
    rt32_override("_ZN2nv18InitializeGraphicsEPvj", nothing);
    rt32_override("_ZN2nv20SetGraphicsAllocatorEPFPvjjS0_EPFvS0_S0_EPFS0_S0_jS0_ES0_", nothing);
    rt32_override("_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvjjS0_EPFvS0_S0_EPFS0_S0_jS0_ES0_", nothing);
}

// Lockstep play: the game computes the same thing on two machines (kernel32.c, kern32_lockstep) from the input of both
// players, which net32.c exchanges once a step. A step is one reading of player 1's controller: the game does that once
// for each step of its simulation.
//
// What else the game sees has to be the same too: the host sends its save, the date, the shape of the picture and a seed
// for the clock the game takes its random numbers from. The joiner plays with a copy of the host's save in a folder of
// its own, and its own save stays as it is.
//
// The same mode measures whether two runs of the game on one machine compute the same thing. With
// ALPH_SYNC=<prefix> input scripts are timed by steps instead of frames shown, and <prefix>.rnd receives a record for
// every number drawn from a sead::Random, as four words: the step, the generator, the caller, the generator's state
// (one word of it); for every turn of a thread that ends (kernel32.c) the step, 0xF0000000 with the thread's number, where
// it is and the virtual clock; and for every step its number, 0, 0 and the virtual clock.
// ALPH_SYNC_DUMP=<step>,<step>... writes the guest heap at those steps to <prefix>.<step>.heap, as pairs of a page
// address (one word) and the page, without the pages that are all zero. tools/alph_sync.py compares.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cfg.h"
#include "gfx32.h"
#include "input.h"
#include "net32.h"
#include "platform/platform.h"
#include "services32.h"
#include "undo32.h"

static PlatMutex lock = PLAT_MUTEX_INIT;
static const char *prefix, *dumps;
static FILE *draws;
static uint32_t step;

// The game reads the time to seed its generators and to measure waits. In step with another machine it sees the kernel's
// virtual time and a fixed date.
#define FIXED_DATE 1577880000u                             // 2020-01-01 12:00 UTC
static uint64_t date = FIXED_DATE;
static int online;
static uint64_t sum = 14695981039346656037ull;             // FNV-1a over the numbers drawn and the clock
int sync32_on(void) { return kern32_lockstep; }
uint64_t sync32_time(void) { return date + kern32_now_ns() / 1000000000; }
static void get_tick(Cpu32 *c) { st_u64(c->r[0], kern32_read_clock() * 12 / 625); }   // -> Tick (19.2 MHz), through a hidden pointer

static int audio_clock(uint64_t period_ns, void (*tick)(void *), void *renderer) {
    if (period_ns) kern32_timer(period_ns, tick, renderer);
    else kern32_timer_stop(tick, renderer);
    return 1;
}

void sync32_start(void) {
    char path[600];
    prefix = getenv("ALPH_SYNC"), dumps = getenv("ALPH_SYNC_DUMP");
    if (!prefix || !*prefix) prefix = NULL;
    if (!prefix && !online) return;
    kern32_lockstep = 1;
    audren_clock = audio_clock;
    rt32_override("_ZN2nn2os13GetSystemTickEv", get_tick);
    cfg_set("TOTK_AUDIO_CHANNELS", "stereo");              // the game asks for the device's number of channels
    input_script_step(0);
    if (!prefix) return;
    snprintf(path, sizeof path, "%s.rnd", prefix);
    draws = fopen(path, "wb");
    if (!draws) rt32_fatal("ALPH_SYNC: cannot write %s", path);
    setvbuf(draws, NULL, _IOFBF, 1 << 20);
}

// ---- the session: a Session, then `files` times a File and its contents
#pragma pack(push, 1)
typedef struct { uint32_t view[2], progress, files; uint64_t date, seed; char course[8]; } Session;
typedef struct { char name[64]; uint32_t size; } File;
#pragma pack(pop)
typedef struct { uint8_t *p; uint32_t n, files; const char *dir; } Pack;

static int pack_file(const char *name, int kind, uint64_t size, void *ctx) {
    Pack *k = ctx;
    char path[600];
    uint64_t n = 0;
    if (kind != PLAT_FS_FILE || strlen(name) >= sizeof(File){0}.name) return 1;
    snprintf(path, sizeof path, "%s/%s", k->dir, name);
    void *data = plat_file_read(path, &n);
    if (!data) return 1;
    if (n > 1u << 30 || !(k->p = realloc(k->p, k->n + sizeof(File) + n))) rt32_fatal("online: the save is too large");
    File f = {.size = (uint32_t)n};
    snprintf(f.name, sizeof f.name, "%s", name);
    memcpy(k->p + k->n, &f, sizeof f);
    memcpy(k->p + k->n + sizeof f, data, n);
    k->n += (uint32_t)(sizeof f + n);
    k->files++;
    free(data);
    (void)size;
    return 1;
}

static int plain_name(const char *s) {                     // from the network: a file name and nothing else
    size_t n = strnlen(s, sizeof(File){0}.name);
    if (!n || n == sizeof(File){0}.name || s[0] == '.') return 0;
    return strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") == n;
}
static int remove_file(const char *name, int kind, uint64_t size, void *dir) {
    char path[600];
    (void)size;
    snprintf(path, sizeof path, "%s/%s", (const char *)dir, name);
    if (kind == PLAT_FS_FILE) plat_fs_unlink(path);
    return 1;
}
static void unpack(const uint8_t *p, uint32_t n, uint32_t files, const char *dir) {
    plat_file_mkdir_p(dir);
    plat_fs_list(dir, remove_file, (void *)dir);
    for (uint32_t i = 0; i < files; i++) {
        File f;
        char path[600];
        if (n < sizeof f) rt32_fatal("online: the host's save arrived damaged");
        memcpy(&f, p, sizeof f);
        p += sizeof f, n -= sizeof f;
        if (f.size > n || !plain_name(f.name)) rt32_fatal("online: the host's save arrived damaged");
        snprintf(path, sizeof path, "%s/%s", dir, f.name);
        if (!plat_file_write(path, p, f.size)) rt32_fatal("online: cannot write %s", path);
        p += f.size, n -= f.size;
    }
}

const char *sync32_online(const Net32Options *o, const uint8_t id[32], const char *save, char course[8], int *progress) {
    static char copy[600];
    uint32_t n = 0;
    Session s = {.files = 0};
    if (o->host) {
        save32_open(save);                                 // finishes a save that a crash interrupted
        Pack k = {malloc(sizeof s), sizeof s, 0, save};
        screen32_view(&s.view[0], &s.view[1]);
        s.date = (uint64_t)((int64_t)time(NULL) - plat_tz_west());
        s.seed = plat_now_ns() % 1000000007 * 1000;
        s.progress = (uint32_t)*progress;
        memcpy(s.course, course, sizeof s.course);
        plat_fs_list(save, pack_file, &k);
        s.files = k.files;
        memcpy(k.p, &s, sizeof s);
        int ok = net32_start(o, id, k.p, k.n, NULL, NULL);
        free(k.p);
        if (!ok) return NULL;
    } else {
        uint8_t *p;
        if (!net32_start(o, id, NULL, 0, &p, &n)) return NULL;
        if (n < sizeof s) rt32_fatal("online: the host's session arrived damaged");
        memcpy(&s, p, sizeof s);
        s.course[sizeof s.course - 1] = 0;
        snprintf(copy, sizeof copy, "%s-online", save);
        unpack(p + sizeof s, n - sizeof s, s.files, copy);
        free(p);
        save = copy;
        memcpy(course, s.course, sizeof s.course);
        *progress = (int)s.progress;
    }
    online = 1;
    date = s.date;
    kern32_start_clock(s.seed);
    screen32_online(s.view[0], s.view[1], net32_me());
    return save;
}

static NetInput input[2];                                  // of the step
int sync32_input(int player, uint64_t *buttons, int32_t stick[4]) {   // 0: not online, the machine's own controllers count
    if (!online) return 0;
    *buttons = input[player].buttons;
    memcpy(stick, input[player].stick, sizeof input[player].stick);
    return 1;
}
int sync32_next_sticks(int player, int32_t was[4], int32_t now[4]) {
    NetInput next;
    if (!online || !net32_peek(step, player, &next)) return 0;
    memcpy(was, input[player].stick, sizeof next.stick), memcpy(now, next.stick, sizeof next.stick);
    return 1;
}
// The way of a player's mouse for the throw cursor: of the step, once, or of the next one while its frames are made.
// 0: the mouse does not have the cursor. Both machines move both cursors by it.
int sync32_point(int player, float way[2]) {
    NetInput next, *in = &input[player];
    way[0] = way[1] = 0;
    if (undo32_now()) {
        if (!net32_peek(step, player, &next)) return in->mouse;
        in = &next;
    }
    for (int i = 0; i < 2; i++) way[i] = (float)in->point[i] / NET32_POINT, in->point[i] = 0;
    return in->mouse;
}
// The same for the camera. Whose mouse does not turn it has no way.
int sync32_look(int player, float way[2]) {
    NetInput next, *in = &input[player];
    way[0] = way[1] = 0;
    if (undo32_now()) {
        if (!net32_peek(step, player, &next)) return 0;
        in = &next;
    }
    for (int i = 0; i < 2; i++) way[i] = (float)in->look[i] / NET32_POINT, in->look[i] = 0;
    return 1;
}
static void look(NetInput *in) {                           // this player's, for a step to come
    static float rest[2];
    float way[2];
    input_look_take(way);
    for (int i = 0; i < 2; i++) {
        float v = (rest[i] + way[i]) * NET32_POINT, sent = v > 32767 ? 32767 : v < -32767 ? -32767 : v;
        in->look[i] = (int16_t)sent, rest[i] = (v - (float)in->look[i]) / NET32_POINT;
    }
}
static void point(NetInput *in) {                          // this player's, for a step to come
    static float rest[2];
    float way[2];
    input_pointer_take(way);
    in->mouse = input_kbm_last() ? frame32_pointing() : 0;
    for (int i = 0; i < 2; i++) {
        float v = (rest[i] + way[i]) * NET32_POINT;
        v = !in->mouse ? 0 : v > 32767 ? 32767 : v < -32767 ? -32767 : v;
        in->point[i] = (int16_t)v, rest[i] = in->mouse ? (v - (float)in->point[i]) / NET32_POINT : 0;
    }
}
int sync32_player(void) { return online ? net32_me() : -1; }

void sync32_turn(const Cpu32 *c, uint32_t thread) {        // a thread's turn is over: time passes and others may run
    if (!prefix || undo32_now()) return;
    uint32_t r[4] = {step, 0xF0000000u | thread, c->r[14], (uint32_t)kern32_now_ns()};
    plat_mutex_lock(&lock);
    fwrite(r, sizeof r, 1, draws);
    plat_mutex_unlock(&lock);
}
void sync32_random(Cpu32 *c) {                             // before sead::Random::getU32: r0 is the generator
    if (!kern32_lockstep || undo32_now()) return;
    sum = (sum ^ (ld_u32(c->r[0] + 12) ^ (uint64_t)c->r[14] << 32)) * 1099511628211ull;
    if (!prefix) return;
    uint32_t r[4] = {0, c->r[0], c->r[14], ld_u32(c->r[0] + 12)};
    plat_mutex_lock(&lock);
    r[0] = step;
    fwrite(r, sizeof r, 1, draws);
    plat_mutex_unlock(&lock);
}

static int listed(uint32_t n) {
    for (const char *p = dumps; p && *p; p += strcspn(p, ","), p += *p == ',')
        if (strtoul(p, NULL, 10) == n) return 1;
    return 0;
}

static void dump(uint32_t n) {
    static const char zero[4096];
    char path[600];
    snprintf(path, sizeof path, "%s.%u.heap", prefix, n);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    setvbuf(f, NULL, _IOFBF, 1 << 20);
    for (uint64_t a = HEAP_ADDR, end = a + kern32_heap_size(); a < end; a += 4096) {
        uint32_t page = (uint32_t)a;
        if (!memcmp((void *)(uintptr_t)a, zero, 4096)) continue;
        fwrite(&page, 4, 1, f), fwrite((void *)(uintptr_t)a, 4096, 1, f);
    }
    fclose(f);
    rt32_log("sync: the heap at step %u is in %s", n, path);
}

void sync32_step(void) {                                   // before player 1's controller is read
    if (!kern32_lockstep || undo32_now()) return;
    if (online) {
        NetInput local;
        net32_check(step + 1, sum ^ kern32_now_ns());
        input_poll(&local.buttons, &local.stick[0], &local.stick[1], &local.stick[2], &local.stick[3]);
        swarm32_input(0, &local.buttons, local.stick);
        point(&local), look(&local);
        net32_exchange(step, &local, input);
    }
    plat_mutex_lock(&lock);
    uint32_t n = __atomic_add_fetch(&step, 1, __ATOMIC_RELAXED);
    if (draws) {
        uint32_t r[4] = {n, 0, 0, (uint32_t)kern32_now_ns()};
        fwrite(r, sizeof r, 1, draws);
        fflush(draws);
    }
    if (listed(n)) dump(n);
    plat_mutex_unlock(&lock);
    input_script_step(n);
}

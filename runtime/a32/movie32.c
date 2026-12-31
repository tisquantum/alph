// The movies. The game's demuxer (movie::Extractor) and player are guest code; movie::Decoder, which drives the
// console's video hardware, is replaced here, and so is nn::audio's AudioOut, which only the movie player uses.
//
// The behaviour follows runtime/ov_movie.c, the same class in the 64-bit runtime: input and output buffers are indices
// handed out in order, flag 4 marks the end of the stream, and the client's events are signalled from a guest thread.
// Each decoder has a host thread that decodes (media.h). Two differences: the player here also decodes the sound with
// this class, and it shows one picture per game frame, whatever its time stamp says. So pictures are handed over when
// their time has come, at a present; the sound goes over at once, since the sound output sets its pace.
#include <stdlib.h>
#include <string.h>

#include "gfx32.h"
#include "media.h"
#include "services32.h"
#include "undo32.h"

enum { ST_OK = 0, ST_ERROR = 0x1000, ST_NULL = 0x100b, ST_NO_OUTPUT = 0x100e, ST_NO_INPUT = 0x1011,
       ST_UNSUPPORTED = 0x2001, ST_NOT_CONFIGURED = 0x2002 };
enum { EV_INPUT, EV_OUTPUT, EV_FORMAT, EV_ERROR, EVENTS };           // DecoderEvents: one EventType * each
enum { FLAG_EOS = 4, OUTPUT_PCM16 = 1, OUTPUT_NV12 = 4 };
enum { MAX_MOVIES = 8, AUDIO_IN = 8, MAX_IN = 8, MAX_OUT = 6, VIDEO_IN = 4, VIDEO_OUT = 6, AUDIO_OUT = 4, AUDIO_OUT_BYTES = 32768 };

// The compressed input the game writes: one place per decoder, between the thread stacks and the heap (kernel32.h).
#define INPUT_ADDR 0x60000000u
#define INPUT_STRIDE 0x00800000u

typedef struct { int index; unsigned flags; int64_t time; } Ready;
typedef struct { int index, offset, size; unsigned flags; int64_t time; } Pending;
typedef struct {
    uint32_t guest, events;                  // the movie::Decoder, and its client's DecoderEvents
    uint32_t input;                          // where its input buffers are
    int output, configured, started, eos, format_sent;
    MediaFormat f;
    int nin, nout, in_cap, out_cap;
    int in_free[MAX_IN], nin_free;
    Pending pending[MAX_IN];
    int npending;
    uint8_t *out[MAX_OUT];
    int out_bytes[MAX_OUT], out_held[MAX_OUT];
    Ready decoded[MAX_OUT], ready[MAX_OUT];  // pictures whose time has not come; what AcquireOutputBufferIndex returns
    int ndecoded, nready;
    unsigned owed;                           // events to signal at the next chance, a bit each
    uint64_t t0;                             // when the picture with the time pts0 was handed over; 0 before the first
    int64_t pts0, last_pts;
    uint64_t frames, dropped, errors, decode_ns, max_ns;
    PlatMutex mu;
    PlatCond work, idle;
    PlatThread *thread;
    int busy, no_slot, quit;                 // no_slot: the thread waits until an output buffer comes back
    uint64_t gen;                            // changes when queued work is thrown away
} Movie;

static Movie *movies[MAX_MOVIES];            // the place in the table is also the input buffers' place
static volatile int32_t live;
static PlatMutex lock = PLAT_MUTEX_INIT;     // before Movie.mu
static uint32_t fn_signal, fn_find_int, fn_find_string, fn_find_buffer, fn_set_int, fn_delete, decoder_vtable;

static Movie *find(uint32_t guest) {
    Movie *m = NULL;
    plat_mutex_lock(&lock);
    for (int i = 0; i < MAX_MOVIES; i++)
        if (movies[i] && movies[i]->guest == guest) m = movies[i];
    plat_mutex_unlock(&lock);
    if (!m) rt32_fatal("movie: %#x is no decoder", guest);
    return m;
}

static int free_slot(const Movie *m);
static void decoded_all(Movie *m);

// ---- events, signalled when no lock is held: the woken thread calls straight back in
typedef struct { uint32_t ev[EVENTS * MAX_MOVIES]; int n; } Signals;
static void collect(Movie *m, Signals *s) {                                  // m->mu held
    for (uint32_t k = 0; k < EVENTS && m->events; k++) {
        uint32_t ev = m->owed >> k & 1 ? ld_u32(m->events + 4 * k) : 0;
        if (ev) s->ev[s->n++] = ev;
    }
    if (m->events) m->owed = 0;
}
static void leave(Cpu32 *c, Movie *m, uint32_t status) {                     // unlocks, signals, returns status
    Signals s = {0};
    decoded_all(m);
    collect(m, &s);
    plat_mutex_unlock(&m->mu);
    for (int i = 0; i < s.n; i++) rt32_call(c, fn_signal, s.ev[i], 0, 0, 0);
    c->r[0] = status;
}

// Lockstep: the decoding thread has done all it can before the guest goes on, however fast the host is. m->mu held.
static void decoded_all(Movie *m) {
    if (kern32_lockstep)
        while (!m->quit && (m->busy ? !(m->no_slot && free_slot(m) < 0) : m->started && m->npending)) plat_cond_wait(&m->idle, &m->mu);
}

// ---- the decoding thread
static int free_slot(const Movie *m) {
    for (int i = 0; i < m->nout; i++)
        if (!m->out_held[i]) return i;
    return -1;
}
static int wait_slot(Movie *m, uint64_t gen) {                               // m->mu held; -1 when the work is thrown away
    int slot = -1;
    while (m->gen == gen && !m->quit && (slot = free_slot(m)) < 0) m->no_slot = 1, plat_cond_broadcast(&m->idle), plat_cond_wait(&m->work, &m->mu);
    m->no_slot = 0;
    return m->gen == gen && !m->quit ? slot : -1;
}
static void publish(Movie *m, int slot, unsigned flags, int64_t time, int bytes) {
    Ready r = {slot, flags, time};
    m->out_held[slot] = 1;
    m->out_bytes[slot] = bytes;
    if (m->f.kind == MEDIA_H264) m->decoded[m->ndecoded++] = r;
    else m->ready[m->nready++] = r, m->owed |= 1u << EV_OUTPUT;
    if (!m->format_sent && bytes) m->format_sent = 1, m->owed |= 1u << EV_FORMAT;
}
static void note_error(Movie *m, const char *what, int64_t time) {
    if (m->errors++ < 4) rt32_log("movie: %s error at %lld ms", what, (long long)time / 1000);
}
// Everything the decoder has ready goes to output buffers. m->mu is held, and let go around the decoding.
static void receive_all(Movie *m, Media *media, uint64_t gen, uint64_t *spent) {
    for (;;) {
        int slot = wait_slot(m, gen), cap = m->out_cap;
        if (slot < 0) return;
        m->out_held[slot] = 1;
        uint8_t *dst = m->out[slot];
        int64_t time = 0;
        plat_mutex_unlock(&m->mu);
        uint64_t t = plat_now_ns();
        int n = media_receive(media, dst, cap, &time);
        *spent += plat_now_ns() - t;
        plat_mutex_lock(&m->mu);
        if (m->gen != gen || m->quit) return;
        if (n <= 0) {
            m->out_held[slot] = 0;
            if (n < 0) note_error(m, "decoding", time);
            return;
        }
        publish(m, slot, 0, time, n);
        m->frames++;
    }
}
static void worker(void *arg) {
    Movie *m = arg;
    Media *media = NULL;
    uint64_t media_gen = ~0ull;
    plat_mutex_lock(&m->mu);
    for (;;) {
        while (!m->quit && !(m->started && m->npending)) plat_cond_wait(&m->work, &m->mu);
        if (m->quit) break;
        Pending p = m->pending[0];
        memmove(m->pending, m->pending + 1, (size_t)--m->npending * sizeof *m->pending);
        uint64_t gen = m->gen;
        const uint8_t *data = (const uint8_t *)(uintptr_t)(m->input + (uint32_t)(p.index * m->in_cap + p.offset));
        MediaFormat f = m->f;
        int sent = 1;
        m->busy = 1;
        plat_mutex_unlock(&m->mu);
        if (media_gen != gen) {                                              // new, or after a seek: from a key frame
            media_close(media);
            media = media_available() ? media_open(&f) : NULL;
            media_gen = gen;
        }
        uint64_t t = plat_now_ns();
        if (media && p.size > 0) sent = media_send(media, data, p.size, p.time);
        if (media && p.flags & FLAG_EOS) media_drain(media);
        uint64_t spent = plat_now_ns() - t;
        plat_mutex_lock(&m->mu);
        if (!sent) note_error(m, "input", p.time);
        if (media) receive_all(m, media, gen, &spent);
        if ((p.flags & FLAG_EOS || !media) && !m->eos) {                     // without a decoder the movie ends at once
            int slot = wait_slot(m, gen);
            if (slot >= 0) m->eos = 1, publish(m, slot, FLAG_EOS, p.time, 0);
        }
        if (m->gen == gen) {
            m->in_free[m->nin_free++] = p.index;
            m->owed |= 1u << EV_INPUT;
            m->decode_ns += spent;
            if (spent > m->max_ns) m->max_ns = spent;
        }
        m->busy = 0;
        plat_cond_broadcast(&m->idle);
    }
    plat_mutex_unlock(&m->mu);
    media_close(media);
}

// ---- pacing
// While a movie has not shown its first picture its sound waits (mix), so that the two start together. The decoder needs
// several pictures' data before it gives the first.
static volatile int32_t sound_waits;
static uint64_t due(const Movie *m, const Ready *r) {
    return m->t0 + (r->time > m->pts0 ? (uint64_t)(r->time - m->pts0) * 1000 : 0);
}
static void hand_over(Movie *m, uint64_t now) {                              // m->mu held; at most one picture per present
    if (!m->ndecoded) return;
    Ready d = m->decoded[0];
    if (!(d.flags & FLAG_EOS)) {
        if (!m->t0 || d.time < m->last_pts) m->t0 = now, m->pts0 = d.time;   // the first one, or the movie started over
        // The game fell behind by more than a picture and a half: leave one out, so that the picture stays with the sound.
        while (m->ndecoded > 1 && !(m->decoded[1].flags & FLAG_EOS) && m->decoded[1].time > d.time) {
            uint64_t at = due(m, &d), next = due(m, &m->decoded[1]);
            if (now < next || now - at <= (next - at) * 3 / 2) break;
            m->out_held[d.index] = 0;
            m->dropped++;
            memmove(m->decoded, m->decoded + 1, (size_t)--m->ndecoded * sizeof *m->decoded);
            d = m->decoded[0];
            plat_cond_broadcast(&m->work);
        }
        if (now + 2000000 < due(m, &d)) return;                              // presents are not exactly on time either
        m->last_pts = d.time;
    }
    sound_waits = 0;
    memmove(m->decoded, m->decoded + 1, (size_t)--m->ndecoded * sizeof *m->decoded);
    m->ready[m->nready++] = d;
    m->owed |= 1u << EV_OUTPUT;
}
void movie32_frame(Cpu32 *c) {
    if (!live) return;
    Signals s = {0};
    plat_mutex_lock(&lock);
    for (int i = 0; i < MAX_MOVIES; i++) {
        Movie *m = movies[i];
        if (!m) continue;
        plat_mutex_lock(&m->mu);
        decoded_all(m);
        if (m->started) hand_over(m, kern32_now_ns());
        decoded_all(m);
        collect(m, &s);
        plat_mutex_unlock(&m->mu);
    }
    plat_mutex_unlock(&lock);
    for (int i = 0; i < s.n; i++) rt32_call(c, fn_signal, s.ev[i], 0, 0, 0);
}

// ---- movie::Decoder
static void quiesce(Movie *m) {                                              // m->mu held: queued work is thrown away
    m->gen++;
    m->npending = 0;                                                         // or the thread would go on with the next one
    plat_cond_broadcast(&m->work);
    if (m->busy) {
        kern32_away();
        while (m->busy) plat_cond_wait(&m->idle, &m->mu);
        plat_mutex_unlock(&m->mu);                                           // the core may be in use by one that wants mu
        kern32_back();
        plat_mutex_lock(&m->mu);
    }
    m->nin_free = 0;
    for (int i = 0; i < m->nin; i++) m->in_free[m->nin_free++] = i;
    memset(m->out_held, 0, sizeof m->out_held);
    m->ndecoded = m->nready = m->eos = 0;
    m->t0 = 0;
    m->last_pts = 0;
    if (m->f.kind == MEDIA_H264) sound_waits = m->started;
}
static void release(Movie *m) {                                              // m->mu held, after quiesce
    for (int i = 0; i < MAX_OUT; i++) free(m->out[i]), m->out[i] = NULL;
    m->configured = m->started = m->nin = m->nout = m->nin_free = 0;
    if (m->f.kind == MEDIA_H264) sound_waits = 0;
}

static void construct(Cpu32 *c) {            // (this, DecoderType, DecoderOutputFormat, DecoderMode, int priority)
    uint32_t guest = c->r[0];
    Movie *m = calloc(1, sizeof *m);
    if (!m) rt32_fatal("movie: out of memory");
    m->guest = guest;
    m->output = (int)c->r[2];
    plat_mutex_init(&m->mu);
    plat_cond_init(&m->work);
    plat_cond_init(&m->idle);
    int at = -1;
    plat_mutex_lock(&lock);
    for (int i = MAX_MOVIES; i--;) {
        if (!movies[i]) at = i;
        else if (movies[i]->guest == guest) rt32_fatal("movie: decoder %#x is made twice", guest);
    }
    if (at < 0) rt32_fatal("movie: more than %d decoders at once", MAX_MOVIES);
    m->input = INPUT_ADDR + INPUT_STRIDE * (uint32_t)at;
    if (!plat_mem_commit(m->input, INPUT_STRIDE)) rt32_fatal("movie: no memory for the input");
    movies[at] = m;
    plat_mutex_unlock(&lock);
    plat_inc32(&live);
    if (!(m->thread = plat_thread_new(worker, m, "movie"))) rt32_fatal("movie: no thread");
    st_u32(guest, decoder_vtable);
    st_u32(guest + 4, 0);                    // the library's own decoder: none
    c->r[0] = guest;
}

static void end_movie(Movie *m) {
    plat_mutex_lock(&lock);                  // no present looks at it from here on
    for (int i = 0; i < MAX_MOVIES; i++)
        if (movies[i] == m) movies[i] = NULL;
    plat_mutex_unlock(&lock);
    plat_dec32(&live);
    plat_mutex_lock(&m->mu);
    quiesce(m);
    m->quit = 1;
    plat_cond_broadcast(&m->work);
    plat_mutex_unlock(&m->mu);
    kern32_away();
    plat_thread_join(m->thread);
    kern32_back();
    if (m->frames)
        rt32_log("movie: %s closed after %llu %s, %llu left out, %llu errors, decoding %.2f ms each (at most %.1f)",
                 m->f.kind == MEDIA_H264 ? "picture" : "sound", (unsigned long long)m->frames,
                 m->f.kind == MEDIA_H264 ? "pictures" : "blocks", (unsigned long long)m->dropped,
                 (unsigned long long)m->errors, (double)m->decode_ns / 1e6 / (double)m->frames, (double)m->max_ns / 1e6);
    release(m);
    free(m);
}
static void destroy(Cpu32 *c) { end_movie(find(c->r[0])); }
static void destroy_delete(Cpu32 *c) {
    destroy(c);
    rt32_call(c, fn_delete, c->r[0], 0, 0, 0);
}

// The guest functions take their key, and give the value, through pointers: both lie on the guest's stack.
static uint32_t lookup(Cpu32 *c, uint32_t fn, uint32_t data, const char *key) {
    c->r[13] -= 48;
    uint32_t sp = c->r[13];
    strcpy((char *)(uintptr_t)(sp + 8), key);
    st_u32(sp, 0);
    uint32_t found = rt32_call(c, fn, data, sp + 8, sp, 0) & 0xFF, v = ld_u32(sp);
    c->r[13] += 48;
    return found ? v : 0;
}
static void set_int(Cpu32 *c, uint32_t data, const char *key, int v) {
    c->r[13] -= 48;
    strcpy((char *)(uintptr_t)(c->r[13] + 8), key);
    rt32_call(c, fn_set_int, data, c->r[13] + 8, (uint32_t)v, 0);
    c->r[13] += 48;
}
// movie::Buffer: {int offset, size; ...; +0x14 capacity; +0x20 data}
enum { BUF_OFFSET = 0, BUF_SIZE = 4, BUF_CAPACITY = 0x14, BUF_DATA = 0x20 };
static const uint8_t *find_buffer(Cpu32 *c, uint32_t data, const char *key, int *size) {
    uint32_t b = lookup(c, fn_find_buffer, data, key);
    *size = b ? (int)ld_u32(b + BUF_SIZE) : 0;
    return b ? (const uint8_t *)(uintptr_t)(ld_u32(b + BUF_DATA) + ld_u32(b + BUF_OFFSET)) : NULL;
}
static void add_config(MediaFormat *f, const uint8_t *p, int n) {
    if (n > (int)sizeof f->config - f->config_size) return;
    memcpy(f->config + f->config_size, p, (size_t)n);
    f->config_size += n;
}
// The MP4's avcC box: {version, profile, compatibility, level, length size, number of SPS (5 bits), then each {16-bit
// size, data}, number of PPS, each the same}.
static void config_h264(MediaFormat *f, const uint8_t *p, int n) {
    int at = 5;
    for (int set = 0; set < 2 && at < n; set++)
        for (int count = set ? p[at++] : p[at++] & 31; count-- && at + 2 <= n;) {
            int size = p[at] << 8 | p[at + 1];
            at += 2;
            if (size > n - at) return;
            add_config(f, (const uint8_t[]){0, 0, 0, 1}, 4);
            add_config(f, p + at, size);
            at += size;
        }
}
// The MP4's esds box: an ES descriptor (tag 3) around the decoder's (4) around the AudioSpecificConfig (5). A descriptor
// is {tag, size in groups of 7 bits, contents}; those of 3 and 4 start with 3 and 13 bytes of fields.
static void config_aac(MediaFormat *f, const uint8_t *p, int n) {
    int at = n >= 5 && !p[0] ? 4 : 0;        // with or without the box's version and flags
    while (at < n) {
        int tag = p[at++], size = 0;
        while (at < n && p[at] & 0x80) size = size << 7 | (p[at++] & 0x7F);
        if (at < n) size = size << 7 | p[at++];
        if (tag == 5) {
            if (size > 0 && size <= n - at) add_config(f, p + at, size);
            return;
        }
        at += tag == 3 ? 3 : tag == 4 ? 13 : size;
    }
}

static void configure(Cpu32 *c) {                                            // (this, MediaData *) -> Status
    uint32_t data = c->r[1];
    Movie *m = find(c->r[0]);
    if (!data) { c->r[0] = ST_NULL; return; }
    const char *mime = guest_str(lookup(c, fn_find_string, data, "mime"));
    MediaFormat f = {0};
    int ok = 0;
    if (!strcmp(mime, "video/avc") && m->output == OUTPUT_NV12) {
        f.kind = MEDIA_H264;
        f.width = (int)lookup(c, fn_find_int, data, "width");
        f.height = (int)lookup(c, fn_find_int, data, "height");
        ok = f.width > 0 && f.height > 0 && f.width <= 4096 && f.height <= 4096 && !((f.width | f.height) & 1);
    } else if (!strcmp(mime, "audio/mp4a-latm") && m->output == OUTPUT_PCM16) {
        f.kind = MEDIA_AAC;
        f.rate = (int)lookup(c, fn_find_int, data, "sample-rate");
        f.channels = (int)lookup(c, fn_find_int, data, "channel-count");
        ok = f.rate > 0 && f.channels > 0 && f.channels <= 2;
    }
    int n;
    const uint8_t *box = find_buffer(c, data, f.kind == MEDIA_H264 ? "avcc" : "esds", &n);
    if (box && f.kind == MEDIA_H264) config_h264(&f, box, n);
    else if (box) config_aac(&f, box, n);
    if (!ok) {
        rt32_log("movie: a track of type %s (%dx%d, %d Hz, %d channels, output %d) is not played", mime, f.width, f.height,
                 f.rate, f.channels, m->output);
        c->r[0] = ST_UNSUPPORTED;
        return;
    }
    if (f.kind == MEDIA_H264) rt32_log("movie: H.264 %dx%d, %d bytes of parameters", f.width, f.height, f.config_size);
    else rt32_log("movie: AAC %d Hz, %d channels, %d bytes of parameters", f.rate, f.channels, f.config_size);
    plat_mutex_lock(&m->mu);
    quiesce(m);
    release(m);
    m->f = f;
    m->nin = f.kind == MEDIA_H264 ? VIDEO_IN : AUDIO_IN;
    m->nout = f.kind == MEDIA_H264 ? VIDEO_OUT : AUDIO_OUT;
    m->in_cap = (int)(INPUT_STRIDE / (uint32_t)m->nin);
    m->out_cap = f.kind == MEDIA_H264 ? f.width * f.height * 3 / 2 : AUDIO_OUT_BYTES;
    for (int i = 0; i < m->nout; i++)
        if (!(m->out[i] = malloc((size_t)m->out_cap))) rt32_fatal("movie: out of memory");
    for (int i = 0; i < m->nin; i++) m->in_free[m->nin_free++] = i;
    m->format_sent = 0;
    m->configured = 1;
    plat_mutex_unlock(&m->mu);
    c->r[0] = ST_OK;
}

static void register_events(Cpu32 *c) {                                      // (this, DecoderEvents *)
    Movie *m = find(c->r[0]);
    plat_mutex_lock(&m->mu);
    m->events = c->r[1];
    plat_mutex_unlock(&m->mu);
    c->r[0] = ST_OK;
}

static void get_output_format(Cpu32 *c) {                                    // (this, MediaData *)
    Movie *m = find(c->r[0]);
    uint32_t data = c->r[1];
    if (data && m->configured && m->f.kind == MEDIA_H264) {
        set_int(c, data, "width", m->f.width);
        set_int(c, data, "height", m->f.height);
        set_int(c, data, "stride", m->f.width);
        set_int(c, data, "slice-height", m->f.height);
        set_int(c, data, "color-format", 21);                                // Android's COLOR_FormatYUV420SemiPlanar
    } else if (data && m->configured) {
        set_int(c, data, "sample-rate", m->f.rate);
        set_int(c, data, "channel-count", m->f.channels);
    }
    c->r[0] = m->configured ? ST_OK : ST_ERROR;
}

static void start(Cpu32 *c) {
    Movie *m = find(c->r[0]);
    plat_mutex_lock(&m->mu);
    uint32_t st = ST_NOT_CONFIGURED;
    if (m->configured) {
        m->started = 1;
        if (m->f.kind == MEDIA_H264 && !m->t0) sound_waits = 1;
        m->owed |= 1u << EV_INPUT;
        plat_cond_broadcast(&m->work);
        st = ST_OK;
    }
    leave(c, m, st);
}
static void stop(Cpu32 *c) {                                                 // Stop and Reset
    Movie *m = find(c->r[0]);
    plat_mutex_lock(&m->mu);
    quiesce(m);
    release(m);
    plat_mutex_unlock(&m->mu);
    c->r[0] = ST_OK;
}
static void flush(Cpu32 *c) {
    Movie *m = find(c->r[0]);
    plat_mutex_lock(&m->mu);
    quiesce(m);
    plat_mutex_unlock(&m->mu);
    c->r[0] = ST_OK;
}

static void acquire_input(Cpu32 *c) {                                        // (this, int *index, int *remaining)
    Movie *m = find(c->r[0]);
    uint32_t index = c->r[1], remaining = c->r[2], st = ST_NO_INPUT;
    plat_mutex_lock(&m->mu);
    st_u32(index, ~0u);
    st_u32(remaining, 0);
    if (m->started && m->nin_free) {
        st_u32(index, (uint32_t)m->in_free[0]);
        memmove(m->in_free, m->in_free + 1, (size_t)--m->nin_free * sizeof *m->in_free);
        st_u32(remaining, (uint32_t)m->nin_free);
        st = ST_OK;
    }
    leave(c, m, st);
}
static void get_input(Cpu32 *c) {                                            // (this, int index, Buffer *)
    Movie *m = find(c->r[0]);
    uint32_t i = c->r[1], b = c->r[2];
    int ok = i < (uint32_t)m->nin;
    st_u32(b + BUF_OFFSET, 0);
    st_u32(b + BUF_SIZE, ok ? (uint32_t)m->in_cap : 0);
    st_u32(b + BUF_CAPACITY, ok ? (uint32_t)m->in_cap : 0);
    st_u32(b + BUF_DATA, ok ? m->input + i * (uint32_t)m->in_cap : 0);
    c->r[0] = ok ? ST_OK : ST_ERROR;
}
static void send_input(Cpu32 *c) {           // (this, int index, int offset, int size, int64 time, unsigned flags)
    Movie *m = find(c->r[0]);
    Pending p = {(int)c->r[1], (int)c->r[2], (int)c->r[3], arg_stack(c, 2),
                 (int64_t)((uint64_t)arg_stack(c, 1) << 32 | arg_stack(c, 0))};
    uint32_t st = ST_OK;
    plat_mutex_lock(&m->mu);
    if (!m->started || p.index < 0 || p.index >= m->nin || m->npending == m->nin || p.offset < 0 || p.size < 0 ||
        p.offset > m->in_cap || p.size > m->in_cap - p.offset) st = ST_ERROR;
    else if (m->eos) {                       // past the end: the buffer goes back
        m->in_free[m->nin_free++] = p.index;
    } else {
        m->pending[m->npending++] = p;
        plat_cond_broadcast(&m->work);
    }
    leave(c, m, st);
}

static void acquire_output(Cpu32 *c) {       // (this, int *index, int64 *time, unsigned *flags, int *remaining)
    Movie *m = find(c->r[0]);
    uint32_t index = c->r[1], time = c->r[2], flags = c->r[3], remaining = arg_stack(c, 0), st = ST_NO_OUTPUT;
    Ready r = {-1, 0, 0};
    plat_mutex_lock(&m->mu);
    if (m->nready) {
        r = m->ready[0];
        memmove(m->ready, m->ready + 1, (size_t)--m->nready * sizeof *m->ready);
        st = ST_OK;
    }
    st_u32(index, (uint32_t)r.index);
    st_u32(time, (uint32_t)r.time);
    st_u32(time + 4, (uint32_t)((uint64_t)r.time >> 32));
    st_u32(flags, r.flags);
    st_u32(remaining, (uint32_t)m->nready);
    leave(c, m, st);
}
static void get_output(Cpu32 *c) {           // (this, int index, Buffer *): a copy, into the memory the Buffer names
    Movie *m = find(c->r[0]);
    uint32_t i = c->r[1], b = c->r[2], dst = ld_u32(b + BUF_DATA), room = ld_u32(b + BUF_CAPACITY), st = ST_ERROR;
    int bytes = 0;
    plat_mutex_lock(&m->mu);
    if (i < (uint32_t)m->nout && m->out_held[i]) {
        bytes = m->out_bytes[i];
        st = ST_OK;
        if (bytes && (!dst || room < (uint32_t)bytes)) {
            rt32_log("movie: the game's buffer holds %u of %d bytes", room, bytes);
            bytes = 0;
            st = ST_ERROR;
        }
        if (bytes) memcpy((void *)(uintptr_t)dst, m->out[i], (size_t)bytes);
    }
    plat_mutex_unlock(&m->mu);
    st_u32(b + BUF_OFFSET, 0);
    st_u32(b + BUF_SIZE, (uint32_t)bytes);
    c->r[0] = st;
}
static void get_output_size(Cpu32 *c) {                                      // (this, int *size, int *count)
    Movie *m = find(c->r[0]);
    st_u32(c->r[1], (uint32_t)m->out_cap);
    st_u32(c->r[2], 1);
    c->r[0] = ST_OK;
}
static void release_output(Cpu32 *c) {                                       // (this, int index)
    Movie *m = find(c->r[0]);
    uint32_t i = c->r[1], st = ST_ERROR;
    plat_mutex_lock(&m->mu);
    if (i < (uint32_t)m->nout && m->out_held[i]) {
        m->out_held[i] = 0;
        plat_cond_broadcast(&m->work);
        st = ST_OK;
    }
    leave(c, m, st);
}

// ---- nn::audio::AudioOut: 16-bit samples the game queues, added to the mix of the audio renderer. An AudioOutBuffer
// is 40 bytes, of which this keeps {data, capacity, size}; the game reads them through the library alone.
enum { QUEUE = 32, SAMPLE_PCM16 = 2 };
typedef struct {
    uint32_t out;
    int rate, channels, playing;
    uint32_t queue[QUEUE], done[QUEUE];
    int nqueue, ndone, at;                   // at: frames played of the first in the queue
    unsigned dry, waited;                    // blocks of the mix it had too little for, and that it waited for the picture
} AudioOut;
static AudioOut audio;                       // the player opens one at a time
static PlatMutex audio_lock = PLAT_MUTEX_INIT;

static void mix(float *stereo, int frames) {                                 // on the mixer's thread
    plat_mutex_lock(&audio_lock);
    int k = 0, wait = audio.playing && sound_waits && audio.waited < 400;    // two seconds at most
    audio.waited = wait ? audio.waited + 1 : 0;
    while (k < frames && audio.playing && audio.nqueue && !wait) {
        uint32_t b = audio.queue[0];
        const int16_t *s = (const int16_t *)(uintptr_t)ld_u32(b);
        int have = (int)(ld_u32(b + 8) / (2 * (uint32_t)audio.channels));
        for (; k < frames && audio.at < have; k++, audio.at++) {
            const int16_t *p = s + audio.at * audio.channels;
            float l = p[0], r = p[audio.channels > 1];
            if (audio.channels == 6) {       // front, centre, low, rear: folded as audio_mixer.c does
                l += .7071f * (float)(p[2] + p[4]);
                r += .7071f * (float)(p[2] + p[5]);
            }
            stereo[2 * k] += l / 32768;
            stereo[2 * k + 1] += r / 32768;
        }
        if (audio.at < have) break;
        audio.at = 0;
        memmove(audio.queue, audio.queue + 1, (size_t)--audio.nqueue * sizeof *audio.queue);
        if (audio.ndone < QUEUE) audio.done[audio.ndone++] = b;
    }
    if (audio.playing && k < frames && !wait) audio.dry++;
    plat_mutex_unlock(&audio_lock);
}

// A movie is on the host, where nothing is undone, and has no more than 30 pictures a second. So there are no frames
// between the steps (undo32.c) while one is open, and one that such a frame opens ends with it.
int movie32_open(void) { return live || audio.out; }
void movie32_undo(void) {
    for (int i = 0; i < MAX_MOVIES; i++) if (movies[i]) end_movie(movies[i]);
    plat_mutex_lock(&audio_lock);
    audio = (AudioOut){0};
    plat_mutex_unlock(&audio_lock);
}
static void out_open(Cpu32 *c) {             // (AudioOut *, const AudioOutParameter *{int rate, short channels}) -> Result
    int rate = (int)ld_u32(c->r[1]), channels = (int)(ld_u32(c->r[1] + 4) & 0xFFFF);
    plat_mutex_lock(&audio_lock);
    if (audio.out) rt32_log("movie: a second audio output replaces the first");
    audio = (AudioOut){.out = c->r[0], .rate = rate ? rate : 48000, .channels = channels ? channels : 2};
    if (audio.rate != 48000) rt32_log("movie: audio output at %d Hz is played at 48000", audio.rate);
    plat_mutex_unlock(&audio_lock);
    audren_extra = mix;
    c->r[0] = 0;
}
static void out_start(Cpu32 *c) {
    plat_mutex_lock(&audio_lock);
    audio.playing = 1;
    plat_mutex_unlock(&audio_lock);
    c->r[0] = 0;
}
static void out_stop(Cpu32 *c) {                                             // after it the game frees its buffers
    plat_mutex_lock(&audio_lock);
    audio.playing = audio.nqueue = audio.ndone = audio.at = 0;
    plat_mutex_unlock(&audio_lock);
    c->r[0] = 0;
}
static void out_close(Cpu32 *c) {
    out_stop(c);
    rt32_log("movie: the sound output closes, short of samples in %u blocks of 5 ms", audio.dry);
    audio.out = 0;
}
static void out_append(Cpu32 *c) {                                           // (AudioOut *, AudioOutBuffer *) -> bool
    plat_mutex_lock(&audio_lock);
    int ok = audio.nqueue < QUEUE;
    if (ok) audio.queue[audio.nqueue++] = c->r[1];
    plat_mutex_unlock(&audio_lock);
    c->r[0] = (uint32_t)ok;
}
static void out_released(Cpu32 *c) {                                         // (AudioOut *) -> AudioOutBuffer * or NULL
    uint32_t b = 0;
    plat_mutex_lock(&audio_lock);
    if (audio.ndone) {
        b = audio.done[0];
        memmove(audio.done, audio.done + 1, (size_t)--audio.ndone * sizeof *audio.done);
    }
    plat_mutex_unlock(&audio_lock);
    c->r[0] = b;
}
static void out_info(Cpu32 *c) {                                             // (AudioOutBuffer *, void *data, capacity, size)
    for (uint32_t i = 0; i < 3; i++) st_u32(c->r[0] + 4 * i, c->r[1 + i]);
}
static void out_data(Cpu32 *c) { c->r[0] = ld_u32(c->r[0]); }
static void out_size(Cpu32 *c) { c->r[0] = ld_u32(c->r[0] + 8); }
static void out_rate(Cpu32 *c) { c->r[0] = (uint32_t)audio.rate; }
static void out_channels(Cpu32 *c) { c->r[0] = (uint32_t)audio.channels; }
static void out_format(Cpu32 *c) { c->r[0] = SAMPLE_PCM16; }

static uint32_t need(const char *name) {
    uint32_t a = rt32_symbol(name);
    if (!a) rt32_fatal("movie: no module defines %s", name);
    return a;
}

void movie32_bind(void) {
    static const struct { const char *name; Fn32 fn; } entry[] = {
        {"_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi", construct},
        {"_ZN5movie7DecoderD1Ev", destroy},
        {"_ZN5movie7DecoderD0Ev", destroy_delete},
        {"_ZN5movie7Decoder9ConfigureEPNS_9MediaDataE", configure},
        {"_ZN5movie7Decoder20RegisterClientEventsEPNS_13DecoderEventsE", register_events},
        {"_ZN5movie7Decoder15GetOutputFormatEPNS_9MediaDataE", get_output_format},
        {"_ZN5movie7Decoder5StartEv", start},
        {"_ZN5movie7Decoder4StopEv", stop},
        {"_ZN5movie7Decoder5ResetEv", stop},
        {"_ZN5movie7Decoder5FlushEv", flush},
        {"_ZN5movie7Decoder23AcquireInputBufferIndexEPiS1_", acquire_input},
        {"_ZN5movie7Decoder14GetInputBufferEiPNS_6BufferE", get_input},
        {"_ZN5movie7Decoder24SendInputBufferForDecodeEiiixj", send_input},
        {"_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPxPjS1_", acquire_output},
        {"_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferE", get_output},
        {"_ZN5movie7Decoder19GetOutputBufferSizeEPiS1_", get_output_size},
        {"_ZN5movie7Decoder24ReleaseOutputBufferIndexEi", release_output},
        {"_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutERKNS0_17AudioOutParameterE", out_open},
        {"_ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE", out_start},
        {"_ZN2nn5audio12StopAudioOutEPNS0_8AudioOutE", out_stop},
        {"_ZN2nn5audio13CloseAudioOutEPNS0_8AudioOutE", out_close},
        {"_ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE", out_append},
        {"_ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE", out_released},
        {"_ZN2nn5audio21SetAudioOutBufferInfoEPNS0_14AudioOutBufferEPvjj", out_info},
        {"_ZN2nn5audio28GetAudioOutBufferDataPointerEPKNS0_14AudioOutBufferE", out_data},
        {"_ZN2nn5audio25GetAudioOutBufferDataSizeEPKNS0_14AudioOutBufferE", out_size},
        {"_ZN2nn5audio21GetAudioOutSampleRateEPKNS0_8AudioOutE", out_rate},
        {"_ZN2nn5audio23GetAudioOutChannelCountEPKNS0_8AudioOutE", out_channels},
        {"_ZN2nn5audio23GetAudioOutSampleFormatEPKNS0_8AudioOutE", out_format},
    };
    for (size_t i = 0; i < sizeof entry / sizeof *entry; i++) rt32_override(entry[i].name, entry[i].fn);
    fn_signal = need("_ZN2nn2os11SignalEventEPNS0_9EventTypeE");
    fn_find_int = need("_ZNK5movie9MediaData9FindInt32EPKcPi");
    fn_find_string = need("_ZNK5movie9MediaData10FindStringEPKcPS2_");
    fn_find_buffer = need("_ZNK5movie9MediaData10FindBufferEPKcPPNS_6BufferE");
    fn_set_int = need("_ZN5movie9MediaData8SetInt32EPKci");
    fn_delete = need("_ZdlPv");
    decoder_vtable = need("_ZTVN5movie7DecoderE") + 8;
    if (!plat_mem_reserve(INPUT_ADDR, (uint64_t)INPUT_STRIDE * MAX_MOVIES, 0)) rt32_fatal("movie: the input's addresses are taken");
}

// H.264 and AAC through the system's FFmpeg (libavcodec), for hosts other than Windows. It is opened when the first movie
// is, so the game also starts where it is missing; movies then end at once. No header of FFmpeg is needed: options are set
// by name, and the few fields used here have stood at the same place in every version listed in `versions`.
#ifndef _WIN32
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "media.h"
#include "platform/platform.h"
#include "runtime32.h"

typedef struct { void *buf; int64_t pts, dts; uint8_t *data; int size; } Packet;             // AVPacket, its start
typedef struct {                                                                             // AVFrame, its start
    uint8_t *data[8];
    int linesize[8];
    uint8_t **extended_data;
    int width, height, nb_samples, format;
    int kinds[4];                            // key frame or not, picture type, aspect: moved about, never past pts
    int64_t pts;
} Frame;
_Static_assert(offsetof(Frame, pts) == 136, "AVFrame.pts");
enum { YUV420P = 0, YUVJ420P = 12, NV12 = 23, S16 = 1, FLT = 3, S16P = 6, FLTP = 8 };
enum { ID_H264 = 27, ID_AAC = 0x15002 };
#define END (-(int)('E' | 'O' << 8 | 'F' << 16 | (unsigned)' ' << 24))

static const struct { int codec, util; } versions[] = {{62, 60}, {61, 59}, {60, 58}, {59, 57}, {58, 56}};
static struct {
    const void *(*find)(int id);
    void *(*context)(const void *codec);
    void (*context_free)(void **);
    int (*open)(void *context, const void *codec, void **options);
    int (*send)(void *context, const Packet *);
    int (*receive)(void *context, Frame *);
    Packet *(*packet)(void);
    void (*packet_free)(Packet **);
    int (*packet_new)(Packet *, int size);
    void (*packet_unref)(Packet *);
    Frame *(*frame)(void);
    void (*frame_free)(Frame **);
    int (*set)(void *of, const char *name, const char *value, int flags);
} av;

struct Media {
    MediaFormat f;
    void *context;
    Packet *packet;
    Frame *frame;
    int config_sent;
    uint8_t adts[7];                         // AAC: the header each raw frame gets, without its length
};

static int loaded;
static void load(void *arg) {
    (void)arg;
    void *codec = NULL, *util = NULL;
    for (size_t i = 0; i < sizeof versions / sizeof *versions && !(codec && util); i++) {
        char name[64];
        snprintf(name, sizeof name, "libavutil.so.%d", versions[i].util), util = plat_lib_open(name);
        snprintf(name, sizeof name, "libavcodec.so.%d", versions[i].codec), codec = util ? plat_lib_open(name) : NULL;
    }
    struct { void **at; void *lib; const char *name; } all[] = {
        {(void **)&av.find, codec, "avcodec_find_decoder"}, {(void **)&av.context, codec, "avcodec_alloc_context3"},
        {(void **)&av.context_free, codec, "avcodec_free_context"}, {(void **)&av.open, codec, "avcodec_open2"},
        {(void **)&av.send, codec, "avcodec_send_packet"}, {(void **)&av.receive, codec, "avcodec_receive_frame"},
        {(void **)&av.packet, codec, "av_packet_alloc"}, {(void **)&av.packet_free, codec, "av_packet_free"},
        {(void **)&av.packet_new, codec, "av_new_packet"}, {(void **)&av.packet_unref, codec, "av_packet_unref"},
        {(void **)&av.frame, util, "av_frame_alloc"}, {(void **)&av.frame_free, util, "av_frame_free"},
        {(void **)&av.set, util, "av_opt_set"}};
    loaded = codec && util;
    for (size_t i = 0; loaded && i < sizeof all / sizeof *all; i++)
        if (!(*all[i].at = plat_lib_sym(all[i].lib, all[i].name))) loaded = 0;
    if (loaded && !(av.find(ID_H264) && av.find(ID_AAC))) loaded = 0;
    if (!loaded) rt32_log("movie: no FFmpeg with H.264 and AAC on this system (libavcodec 58 to 62): movies are skipped");
}
int media_available(void) {
    static PlatOnce once = PLAT_ONCE_INIT;
    plat_once(&once, load, NULL);
    return loaded;
}

// An ADTS header says what the AudioSpecificConfig does, and the decoder takes it without being told anything else.
static int adts(Media *m) {
    const uint8_t *c = m->f.config;
    if (m->f.config_size < 2) return 0;
    int kind = c[0] >> 3, rate = (c[0] & 7) << 1 | c[1] >> 7, channels = c[1] >> 3 & 15;
    if (kind == 5 || kind == 29) kind = 2;                 // with SBR, which the decoder finds in the frames
    if (kind < 1 || kind > 4 || rate > 12 || channels > 7) return 0;
    m->adts[0] = 0xFF, m->adts[1] = 0xF1;
    m->adts[2] = (uint8_t)((kind - 1) << 6 | rate << 2 | channels >> 2);
    m->adts[3] = (uint8_t)(channels << 6), m->adts[5] = 0x1F, m->adts[6] = 0xFC;
    return 1;
}

Media *media_open(const MediaFormat *f) {
    Media *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->f = *f;
    const void *codec = av.find(f->kind == MEDIA_H264 ? ID_H264 : ID_AAC);
    m->context = av.context(codec), m->packet = av.packet(), m->frame = av.frame();
    int ok = m->context && m->packet && m->frame && (f->kind == MEDIA_H264 || adts(m));
    if (ok && f->kind == MEDIA_H264) {                     // threads that share a picture add no delay
        av.set(m->context, "threads", "auto", 0);
        av.set(m->context, "thread_type", "slice", 0);
    }
    if (ok && av.open(m->context, codec, NULL) >= 0) return m;
    rt32_log("movie: the %s decoder does not open", f->kind == MEDIA_H264 ? "H.264" : "AAC");
    media_close(m);
    return NULL;
}

void media_close(Media *m) {
    if (!m) return;
    if (m->context) av.context_free(&m->context);
    if (m->packet) av.packet_free(&m->packet);
    if (m->frame) av.frame_free(&m->frame);
    free(m);
}

int media_send(Media *m, const uint8_t *data, int size, int64_t time) {
    const uint8_t *before = m->f.config;
    int n = m->config_sent ? 0 : m->f.config_size;
    if (m->f.kind == MEDIA_AAC) {
        int all = size + (int)sizeof m->adts;
        if (all > 0x1FFF) return 0;
        m->adts[3] = (uint8_t)((m->adts[3] & 0xC0) | all >> 11), m->adts[4] = (uint8_t)(all >> 3);
        m->adts[5] = (uint8_t)(all << 5 | 0x1F);
        before = m->adts, n = sizeof m->adts;
    }
    if (av.packet_new(m->packet, n + size) < 0) return 0;
    memcpy(m->packet->data, before, (size_t)n);
    memcpy(m->packet->data + n, data, (size_t)size);
    m->packet->pts = m->packet->dts = time;
    int r = av.send(m->context, m->packet);
    av.packet_unref(m->packet);
    m->config_sent = 1;
    return r >= 0;
}

void media_drain(Media *m) { av.send(m->context, NULL); }

static int picture(const Media *m, uint8_t *dst, int capacity) {
    const Frame *p = m->frame;
    int w = m->f.width, h = m->f.height;
    if (p->width < w || p->height < h || w * h * 3 / 2 > capacity) return -1;
    if (p->format != YUV420P && p->format != YUVJ420P && p->format != NV12) return -1;
    for (int y = 0; y < h; y++) memcpy(dst + (size_t)y * w, p->data[0] + (ptrdiff_t)y * p->linesize[0], (size_t)w);
    dst += (size_t)w * h;
    for (int y = 0; y < h / 2; y++, dst += w) {
        const uint8_t *u = p->data[1] + (ptrdiff_t)y * p->linesize[1];
        if (p->format == NV12) { memcpy(dst, u, (size_t)w); continue; }
        const uint8_t *v = p->data[2] + (ptrdiff_t)y * p->linesize[2];
        for (int x = 0; x < w / 2; x++) dst[2 * x] = u[x], dst[2 * x + 1] = v[x];
    }
    return w * h * 3 / 2;
}

static int samples(const Media *m, uint8_t *dst, int capacity) {
    const Frame *p = m->frame;
    int channels = m->f.channels, n = p->nb_samples, bytes = n * channels * 2, planar = p->format == FLTP || p->format == S16P;
    if (bytes > capacity || channels < 1 || channels > 8) return -1;
    if (planar) for (int c = 0; c < channels; c++) if (!p->data[c]) return -1;      // fewer channels than the file says
    int16_t *out = (int16_t *)dst;
    for (int i = 0; i < n; i++)
        for (int c = 0; c < channels; c++) {
            const uint8_t *from = planar ? p->data[c] : p->data[0];
            int at = planar ? i : i * channels + c;
            if (p->format == S16 || p->format == S16P) *out++ = ((const int16_t *)from)[at];
            else if (p->format == FLT || p->format == FLTP)
                *out++ = (int16_t)lrintf(fmaxf(-32768, fminf(32767, ((const float *)from)[at] * 32768)));
            else return -1;
        }
    return bytes;
}

int media_receive(Media *m, uint8_t *dst, int capacity, int64_t *time) {
    int r = av.receive(m->context, m->frame);
    if (r == -EAGAIN || r == END) return 0;
    if (r < 0) return -1;
    *time = m->frame->pts;
    return m->f.kind == MEDIA_H264 ? picture(m, dst, capacity) : samples(m, dst, capacity);
}
#else
typedef int media_ffmpeg_unused;
#endif

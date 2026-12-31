// The host's H.264 and AAC decoders (media_win.c, media_ffmpeg.c). A Media is used by one thread at a time.
#pragma once
#include <stdint.h>

enum { MEDIA_H264, MEDIA_AAC };

typedef struct {
    int kind;
    int width, height;                       // H.264
    int rate, channels;                      // AAC
    uint8_t config[1024];                    // H.264: SPS and PPS with start codes; AAC: the AudioSpecificConfig
    int config_size;
} MediaFormat;

typedef struct Media Media;

int media_available(void);                                 // 0 where the system has no such decoders
Media *media_open(const MediaFormat *f);                   // NULL when the decoder refuses the format
void media_close(Media *m);
// Compressed data in (Annex B, or one raw AAC frame), then media_receive until it returns 0. time is in microseconds.
int media_send(Media *m, const uint8_t *data, int size, int64_t time);
void media_drain(Media *m);                                // no more input: media_receive gives what is left
// The next picture (packed NV12, width x height) or block of 16-bit samples: its size in bytes, 0 when the decoder wants
// input, -1 on an error.
int media_receive(Media *m, uint8_t *dst, int capacity, int64_t *time);

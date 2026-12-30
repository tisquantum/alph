// The movies (the movie:: library in subsdk0: a file reader, and a decoder on the console's video hardware). Not played
// yet: the reader works, the audio decoder reports a format it cannot play, the video decoder takes no data, and the
// game's player learns that the movie has ended as soon as it starts it.
#include "services32.h"

// The game's player object, which its setup and start functions keep in r5 while they call the decoders.
enum { PLAYER_AUDIO = 8, PLAYER_VIDEO_ENDED = 0x7A9 };
enum { STATUS_UNSUPPORTED = 0x1000 };

static void configure(Cpu32 *c) {                          // (this, MediaData *) -> Status
    c->r[0] = c->r[0] == ld_u32(c->r[5] + PLAYER_AUDIO) ? STATUS_UNSUPPORTED : 0;
}

static void start(Cpu32 *c) {
    st_u8(c->r[5] + PLAYER_VIDEO_ENDED, 1);
    rt32_log("movie: skipped");
    c->r[0] = 0;
}

void movie32_bind(void) {
    rt32_override("_ZN5movie7Decoder9ConfigureEPNS_9MediaDataE", configure);
    rt32_override("_ZN5movie7Decoder5StartEv", start);
    static const char *const ignored[] = {
        "_ZN5movie7Decoder20RegisterClientEventsEPNS_13DecoderEventsE",
        "_ZN5movie7Decoder4StopEv", "_ZN5movie7Decoder5ResetEv", "_ZN5movie7Decoder5FlushEv",
    };
    for (size_t i = 0; i < sizeof ignored / sizeof *ignored; i++) rt32_override(ignored[i], host32_return_0);
}

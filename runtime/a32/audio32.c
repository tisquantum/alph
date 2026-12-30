// The console's audio service without sound. The game's SDK talks to the 64-bit runtime's audren:u server
// (runtime/ipc.c, audren.c), which plays its voices in time and gives their buffers back; here is the end of that chain,
// which on the 64-bit side is audio_mixer.c: a device by name and a mixer that renders nothing. The other functions are
// what that server needs of a host with 32-bit guests.
#include <math.h>
#include <string.h>

#include "audren.h"
#include "gfx32.h"
#include "host.h"
#include "nfp.h"
#include "platform/platform.h"

// ---- the mixer
void audio_mixer_open(AudioRenderer *r) { (void)r; }
void audio_mixer_set_running(AudioRenderer *r, int running) { (void)r, (void)running; }
void audio_mixer_close(AudioRenderer *r) { (void)r; }
void audio_mixer_update_routing(AudioRenderer *r, const uint8_t *splitters, uint32_t splitter_bytes, const uint8_t *mixes,
                                uint32_t mix_bytes, int mix_count) {
    (void)r, (void)splitters, (void)splitter_bytes, (void)mixes, (void)mix_bytes, (void)mix_count;
}
void audio_mixer_update_effects(AudioRenderer *r) { (void)r; }
void audio_mixer_effect_result(AudioRenderer *r, int id, void *output, unsigned size) {
    (void)r, (void)id;
    memset(output, 0, size);
}
uint32_t audio_mixer_sink_written(AudioRenderer *r, int id) { (void)r, (void)id; return 0; }
void audio_mixer_render(AudioRenderer *r, double seconds) { (void)r, (void)seconds; }
int64_t audio_mixer_pace_ns(AudioRenderer *r, uint64_t now) { (void)r, (void)now; return -1; }   // the server's own timer

uint64_t audio_voice_consumed(const AudioRenderer *r, ServerVoice *v, int frames) {
    double at = v->fraction + (double)v->in.sample_rate * v->in.pitch / r->param.sample_rate * frames;
    if (!isfinite(at) || at < 0) at = 0;
    uint64_t whole = (uint64_t)at;
    v->fraction = at - (double)whole;
    return whole;
}

// ---- IAudioDevice: one stereo device that never changes
static const char device_name[] = "AudioTvOutput";

static void put_name(const IpcRequest *rq, IpcResponse *rs) {
    int pointer = !(rq->nb && rq->b[0].size) && rq->nc && rq->c[0].size;     // the buffer is one of two kinds
    IpcBuffer b = pointer ? rq->c[0] : rq->nb ? rq->b[0] : (IpcBuffer){0};
    if (b.size < sizeof device_name) return;
    char *to = ipc_guest(b.addr, b.size);
    memset(to, 0, b.size);
    memcpy(to, device_name, sizeof device_name);
    if (pointer) rs->xout[rs->nxout++] = b;
}

void audio_device_handler(IpcSession *s, const IpcRequest *rq, IpcResponse *rs) {
    static uint32_t change;                                // the event of a device change, never signalled
    static float volume = 1;
    switch (rq->cmd) {
    case 0: case 6: { int32_t n = 1; put_name(rq, rs); IPC_OUT(rs, n); return; }            // ListAudioDeviceName
    case 1: case 7: volume = IPC_ARG(rq, float, 0); return;                                 // SetAudioDeviceOutputVolume
    case 2: case 8: IPC_OUT(rs, volume); return;                                            // GetAudioDeviceOutputVolume
    case 3: case 10: put_name(rq, rs); return;                                              // GetActiveAudioDeviceName
    case 4: case 11: case 12:                                                               // Query...SystemEvent
        if (!change) change = kern_event_new();
        rs->copy[rs->ncopy++] = kern_event_readable(change);
        return;
    case 5: { int32_t n = 2; IPC_OUT(rs, n); return; }                                      // GetActiveChannelCount
    default: ipc_unimplemented(s, rq);
    }
}

void nfp_user_manager_handler(IpcSession *s, const IpcRequest *rq, IpcResponse *rs) { (void)rs; ipc_unimplemented(s, rq); }

// ---- the kernel, as ipc.c and audren.c know it
int ipc_svc(Cpu *c, uint32_t n);
void ipc32_svc(uint32_t r[4], uint32_t n, uint32_t message_buffer) {
    Cpu h;
    for (int i = 0; i < 4; i++) h.x[i] = r[i];
    h.x[29] = h.x[30] = 0;
    h.tpidrro = message_buffer;
    ipc_svc(&h, n);
    r[0] = (uint32_t)h.x[0];
    r[1] = (uint32_t)h.x[1];
}
uint32_t kern_handle_new(int kind, void *o) { return kern32_object_new(kind, o); }
void *kern_handle_get(uint32_t h, int kind) { return kern32_object_get(h, kind); }
void kern_handle_close(uint32_t h) { kern32_close(h); }
uint32_t kern_event_new(void) { uint32_t w, r; kern32_event_new(&w, &r); return w; }
uint32_t kern_event_readable(uint32_t w) { return kern32_event_readable(w); }
void kern_event_signal(uint32_t w) { kern32_event_signal(w); }
int mem_guest_readable(uint64_t a, uint64_t n) { return plat_mem_readable(a, n); }
const char *ldr_describe(uint64_t a, char *b, int n) { return rt32_describe((uint32_t)a, b, (size_t)n); }

// ipc.c carries its own test, which drives a 64-bit guest and is never started here.
#define UNUSED(result, name, args) result name args { rt_fatal(#name ": only the 64-bit runtime has it"); }
UNUSED(void, hostfn_count, (int on))
UNUSED(void, ldr_load, (const char *dir))
UNUSED(const RtLoaded *, ldr_module, (int i))
UNUSED(uint64_t, ldr_plt_stub, (const char *module, const char *name))
UNUSED(uint32_t, kern_main_thread, (Cpu **c))
UNUSED(void, kern_run_on_guest_main, (void (*fn)(Cpu *c)))
UNUSED(void *, mem_kernel_alloc, (uint64_t size, uint64_t align))
UNUSED(void, mem_kernel_free, (void *p, uint64_t size))
UNUSED(RtStats, rt_stats, (void))
UNUSED(void, rt_svc, (Cpu *c, uint32_t n, uint64_t pc))

// The display (nn::vi) for 32-bit guests: a name and an event at 60 Hz, or as often as frames are shown if that is
// more. The window is the graphics layer's (gfx_window_win.c).
#include "services32.h"

static uint32_t fn_attach;            // nn::os::AttachReadableHandleToSystemEvent

uint32_t host32_system_event(Cpu32 *c, uint32_t event, uint32_t clear_mode) {
    uint32_t w, r;
    kern32_event_new(&w, &r);
    rt32_call(c, fn_attach, event, r, 0, clear_mode);
    return w;
}

// ---- nn::vi
static uint32_t vsync_events[8];
static int nvsync;

static void vsync_thread(void *arg) {
    (void)arg;
    uint64_t next = plat_now_ns(), period = frame32_rate() > 60 ? (uint64_t)(1e9 / frame32_rate()) : 16666667;
    for (;;) {
        next += period;
        uint64_t now = plat_now_ns();
        if (now > next + 100000000) next = now;            // the machine slept
        if (next > now) plat_sleep_ns(next - now);
        for (int i = 0; i < __atomic_load_n(&nvsync, __ATOMIC_ACQUIRE); i++) kern32_event_signal(vsync_events[i]);
    }
}

static void new_object(Cpu32 *c) {                         // (T **out, ...): the game only passes it back
    st_u32(c->r[0], 0x10);
    c->r[0] = 0;
}

static void vsync_tick(void *arg) {
    (void)arg;
    for (int i = 0; i < nvsync; i++) kern32_event_signal(vsync_events[i]);
}

static void vsync_event(Cpu32 *c) {                        // (SystemEventType *, Display *)
    if (nvsync == 8) rt32_fatal("nn::vi: more than 8 vsync events");
    vsync_events[nvsync] = host32_system_event(c, c->r[0], 1);    // EventClearMode_AutoClear
    __atomic_store_n(&nvsync, nvsync + 1, __ATOMIC_RELEASE);
    if (nvsync == 1 && kern32_lockstep) kern32_timer(16666667, vsync_tick, NULL);
    else if (nvsync == 1 && !plat_thread_spawn(vsync_thread, NULL, "vsync", 0)) rt32_fatal("cannot start the vsync thread");
    c->r[0] = 0;
}

void devices32_bind(void) {
    static const struct { const char *symbol; Fn32 fn; } table[] = {
        {"_ZN2nn2vi10InitializeEv", host32_return_0},
        {"_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", new_object},
        {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", new_object},
        {"_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", new_object},
        {"_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE", vsync_event},
    };
    fn_attach = rt32_symbol("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE");
    for (size_t i = 0; i < sizeof table / sizeof *table; i++) rt32_override(table[i].symbol, table[i].fn);
}

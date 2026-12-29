// The display (nn::vi) and controllers (nn::hid) for 32-bit guests. The display is a name and a 60 Hz event; one Pro
// Controller is connected and nobody touches it. Both wait for the window and the input code.
#include <string.h>

#include "services32.h"

static uint32_t fn_attach;            // nn::os::AttachReadableHandleToSystemEvent

// Makes the SystemEventType at event one that the host signals through the returned handle.
static uint32_t system_event(Cpu32 *c, uint32_t event, uint32_t clear_mode) {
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
    uint64_t next = plat_now_ns();
    for (;;) {
        next += 16666667;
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

static void vsync_event(Cpu32 *c) {                        // (SystemEventType *, Display *)
    if (nvsync == 8) rt32_fatal("nn::vi: more than 8 vsync events");
    vsync_events[nvsync] = system_event(c, c->r[0], 1);    // EventClearMode_AutoClear
    __atomic_store_n(&nvsync, nvsync + 1, __ATOMIC_RELEASE);
    if (nvsync == 1 && !plat_thread_spawn(vsync_thread, NULL, "vsync", 0)) rt32_fatal("cannot start the vsync thread");
    c->r[0] = 0;
}

// ---- nn::hid
enum { STYLE_FULL_KEY = 1 };
static uint64_t samples;

static int is_player_1(uint32_t id) { return ld_u32(id) == 0; }

static void style_set(Cpu32 *c) { c->r[0] = is_player_1(c->r[0]) ? STYLE_FULL_KEY : 0; }

// NpadFullKeyState and the other styles' states: int64 sample, uint64 buttons, four int32 sticks, uint32 attributes.
static void put_pad(uint32_t out, int connected) {
    memset((void *)(uintptr_t)out, 0, 40);
    st_u64(out, __atomic_add_fetch(&samples, 1, __ATOMIC_RELAXED));
    st_u32(out + 32, connected ? 3 : 0);                   // connected, wired
}
static void full_key_states(Cpu32 *c) {                    // (state *, int count, const NpadIdType &) -> count
    put_pad(c->r[0], is_player_1(c->r[2]));
    c->r[0] = 1;
}
static void other_states(Cpu32 *c) { put_pad(c->r[0], 0); c->r[0] = 1; }

static void style_event(Cpu32 *c) {                        // (const NpadIdType &, SystemEventType *, EventClearMode)
    kern32_event_signal(system_event(c, c->r[1], c->r[2]));
}

static void debug_pad(Cpu32 *c) { memset((void *)(uintptr_t)c->r[0], 0, 32); }
static void keyboard(Cpu32 *c) { memset((void *)(uintptr_t)c->r[0], 0, 48); }
static void mouse(Cpu32 *c) { memset((void *)(uintptr_t)c->r[0], 0, 40); c->r[0] = 1; }
static void six_axis(Cpu32 *c) { memset((void *)(uintptr_t)c->r[0], 0, 0x60); c->r[0] = 0; }

static void controller_applet(Cpu32 *c) {                  // (ControllerSupportResultInfo *, const ControllerSupportArg &)
    st_u32(c->r[0], 1);                                    // one player
    st_u32(c->r[0] + 4, 0);                                // NpadId::No1
    c->r[0] = 0;
}

void devices32_bind(void) {
    static const struct { const char *symbol; Fn32 fn; } table[] = {
        {"_ZN2nn2vi10InitializeEv", host32_return_0},
        {"_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", new_object},
        {"_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", new_object},
        {"_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", new_object},
        {"_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE", vsync_event},
        {"_ZN2nn3hid14InitializeNpadEv", host32_return_0},
        {"_ZN2nn3hid15InitializeMouseEv", host32_return_0},
        {"_ZN2nn3hid18InitializeKeyboardEv", host32_return_0},
        {"_ZN2nn3hid18InitializeDebugPadEv", host32_return_0},
        {"_ZN2nn3hid22SetSupportedNpadIdTypeEPKjj", host32_return_0},
        {"_ZN2nn3hid24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", host32_return_0},
        {"_ZN2nn3hid18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE", host32_return_0},
        {"_ZN2nn3hid18SwapNpadAssignmentERKjS2_", host32_return_0},
        {"_ZN2nn3hid14DisconnectNpadERKj", host32_return_0},
        {"_ZN2nn3hid20StopLrAssignmentModeEv", host32_return_0},
        {"_ZN2nn3hid21StartLrAssignmentModeEv", host32_return_0},
        {"_ZN2nn3hid15GetNpadStyleSetERKj", style_set},
        {"_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE", style_event},
        {"_ZN2nn3hid13GetNpadStatesEPNS0_16NpadFullKeyStateEiRKj", full_key_states},
        {"_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyDualStateEiRKj", other_states},
        {"_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyLeftStateEiRKj", other_states},
        {"_ZN2nn3hid13GetNpadStatesEPNS0_17NpadJoyRightStateEiRKj", other_states},
        {"_ZN2nn3hid13GetNpadStatesEPNS0_17NpadHandheldStateEiRKj", other_states},
        {"_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj", other_states},
        {"_ZN2nn3hid16GetDebugPadStateEPNS0_13DebugPadStateE", debug_pad},
        {"_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE", keyboard},
        {"_ZN2nn3hid14GetMouseStatesEPNS0_10MouseStateEi", mouse},
        {"_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", host32_return_0},
        {"_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE", host32_return_0},
        {"_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE", six_axis},
        {"_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE", six_axis},
        {"_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", host32_return_0},
        {"_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", host32_return_0},
        {"_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE", host32_return_0},
        {"_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE", controller_applet},
    };
    fn_attach = rt32_symbol("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE");
    for (size_t i = 0; i < sizeof table / sizeof *table; i++) rt32_override(table[i].symbol, table[i].fn);
}

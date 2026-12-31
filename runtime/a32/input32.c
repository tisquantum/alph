// Controllers (nn::hid) for 32-bit guests. The gamepad, the keyboard and the mouse arrive merged as one Pro Controller
// from the shared input code (runtime/input.c, bindings in input_map.c); this file hands its state to the game, and the
// game's rumble and motion calls to it.
//
// The game asks for a second player with the console's controller dialog. The dialog gives player 2 the second gamepad,
// or the only one (player 1 then has the keyboard and mouse).
#include <math.h>
#include <string.h>

#include "cfg.h"
#include "input.h"
#include "platform/platform.h"
#include "services32.h"
#include "undo32.h"

enum { STYLE_FULL_KEY = 1, HANDLE_FULL_KEY = 3, SIX_AXIS_FULL_KEY = 0x20003 };
#define PTR(a) undo32_at(a, 0x400)
static uint64_t samples;

static int player_2;                                       // the dialog has let them in
static int is_player_1(uint32_t id) { return ld_u32(id) == 0; }
static int is_player(uint32_t id) { return ld_u32(id) == 0 || (ld_u32(id) == 1 && __atomic_load_n(&player_2, __ATOMIC_ACQUIRE)); }

static void style_set(Cpu32 *c) { c->r[0] = is_player(c->r[0]) ? STYLE_FULL_KEY : 0; }

// Between two steps of the game its frames look at the sticks alone. A button seen there waits for the next step.
static int32_t last_sticks[2][4];
static uint64_t waiting[2];
static void poll(int player, uint64_t *buttons, int32_t s[4]) {
    if (player) input_player_2_poll(buttons, &s[0], &s[1], &s[2], &s[3]);
    else input_poll(buttons, &s[0], &s[1], &s[2], &s[3]);
}
void input32_sticks(int player, int32_t was[4], int32_t now[4]) {
    uint64_t buttons;
    poll(player, &buttons, now);
    waiting[player] |= buttons;
    swarm32_input(player, &buttons, now);
    memcpy(was, last_sticks[player], sizeof last_sticks[player]);
}

// NpadFullKeyState and the other styles' states: int64 sample, uint64 buttons, four int32 sticks, uint32 attributes.
static void full_key_states(Cpu32 *c) {                    // (state *, int count, const NpadIdType &) -> count
    uint32_t out = c->r[0];
    memset(PTR(out), 0, 40);
    st_u64(out, __atomic_add_fetch(&samples, 1, __ATOMIC_RELAXED));
    if (is_player(c->r[2])) {
        uint64_t buttons;
        int32_t s[4];
        if (is_player_1(c->r[2])) sync32_step();
        if (sync32_input(!is_player_1(c->r[2]), &buttons, s)) {}
        else {
            int player = !is_player_1(c->r[2]);
            poll(player, &buttons, s);
            buttons |= waiting[player];
            waiting[player] = 0;
            swarm32_input(player, &buttons, s);
            memcpy(last_sticks[player], s, sizeof s);
        }
        st_u64(out + 8, buttons);
        memcpy(PTR(out + 16), s, sizeof s);
        st_u32(out + 32, 3);                               // connected, wired
    }
    c->r[0] = 1;
}
static void other_states(Cpu32 *c) {
    memset(PTR(c->r[0]), 0, 40);
    st_u64(c->r[0], __atomic_add_fetch(&samples, 1, __ATOMIC_RELAXED));
    c->r[0] = 1;
}

static uint32_t style_events[4];                           // of players 1 to 4
static void style_event(Cpu32 *c) {                        // (const NpadIdType &, SystemEventType *, EventClearMode)
    uint32_t id = ld_u32(c->r[0]), event = host32_system_event(c, c->r[1], c->r[2]);
    if (id < 4) style_events[id] = event;
    kern32_event_signal(event);
}

static void debug_pad(Cpu32 *c) { memset(PTR(c->r[0]), 0, 32); }
static void keyboard(Cpu32 *c) { memset(PTR(c->r[0]), 0, 48); }
static void mouse(Cpu32 *c) { memset(PTR(c->r[0]), 0, 40); c->r[0] = 1; }

// ---- rumble. A VibrationValue is {low amplitude, low frequency, high amplitude, high frequency}, one for each side.
static PlatMutex vib_lock = PLAT_MUTEX_INIT;
typedef struct { float low[2], high[2]; uint64_t sent; uint16_t motor[2]; } Rumble;
static Rumble rumble[2];                                   // of each player; vib_lock

static void vibration_handles(Cpu32 *c) {                  // (handle *, int count, const NpadIdType &, NpadStyleSet) -> count
    uint32_t id = ld_u32(c->r[2]);
    int n = id < 2 && c->r[3] & STYLE_FULL_KEY ? 2 : 0;    // also before player 2 is there
    if (n > (int)c->r[1]) n = (int)c->r[1];
    for (int i = 0; i < n; i++) st_u32(c->r[0] + 4 * i, HANDLE_FULL_KEY | id << 8 | (uint32_t)i << 16);
    c->r[0] = n;
}

static float amplitude(uint32_t a) {
    float v;
    memcpy(&v, PTR(a), 4);
    return v > 0 ? (v < 1 ? v : 1) : 0;                    // not a number: silence
}
// The heavy motor plays the low band and the light one the high band, each at the stronger side's amplitude. The game
// streams values every few milliseconds: a change goes out at once, and an unchanged one again before it runs out.
static void vibrate(uint32_t handle, uint32_t v) {
    uint32_t side = handle >> 16 & 0xFF, player = handle >> 8 & 0xFF;
    if ((handle & 0xFF) != HANDLE_FULL_KEY || side > 1 || player > 1) return;
    if (player && !__atomic_load_n(&player_2, __ATOMIC_ACQUIRE)) return;
    Rumble *m = &rumble[player];
    float strength = (float)cfg_double("TOTK_RUMBLE_STRENGTH") / 100, curve = (float)cfg_double("TOTK_RUMBLE_CURVE");
    uint64_t now = plat_now_ns();
    plat_mutex_lock(&vib_lock);
    m->low[side] = amplitude(v);
    m->high[side] = amplitude(v + 8);
    uint16_t low = rumble_motor(fmaxf(m->low[0], m->low[1]), curve, strength);
    uint16_t high = rumble_motor(fmaxf(m->high[0], m->high[1]), curve, strength);
    int changed = low != m->motor[0] || high != m->motor[1];
    if (changed ? now - m->sent > 10000000 || !(low | high) : (low | high) && now - m->sent > 50000000) {
        if (sync32_player() >= 0) {
            if (player == (uint32_t)sync32_player()) input_rumble(low, high, low | high ? 250 : 0);
        } else if (player) input_player_2_rumble(low, high, low | high ? 250 : 0);
        else input_rumble(low, high, low | high ? 250 : 0);
        m->motor[0] = low;
        m->motor[1] = high;
        m->sent = now;
    }
    plat_mutex_unlock(&vib_lock);
}

static void send_vibration(Cpu32 *c) {                     // (const VibrationDeviceHandle &, const VibrationValue &)
    vibrate(ld_u32(c->r[0]), c->r[1]);
    c->r[0] = 0;
}
static void send_vibrations(Cpu32 *c) {                    // (const VibrationDeviceHandle *, const VibrationValue *, int count)
    for (int i = 0; i < (int)c->r[2]; i++) vibrate(ld_u32(c->r[0] + 4 * i), c->r[1] + 16 * i);
    c->r[0] = 0;
}

// ---- motion
static void six_axis_handles(Cpu32 *c) {                   // (handle *, int count, const NpadIdType &, NpadStyleSet) -> count
    int n = is_player_1(c->r[2]) && c->r[3] & STYLE_FULL_KEY && (int)c->r[1] > 0;
    if (n) st_u32(c->r[0], SIX_AXIS_FULL_KEY);
    c->r[0] = n;
}
static void six_axis_start(Cpu32 *c) {
    if (ld_u32(c->r[0]) == SIX_AXIS_FULL_KEY) {
        motion_restart(motion_global());
        input_motion_start();
    }
    c->r[0] = 0;
}
// Newest first. Without a gyro, and in lockstep, whose players only exchange buttons and sticks, the controller lies still and is not marked connected.
static int six_axis_fill(uint32_t out, int max, uint32_t handle) {
    static const MotionState rest = {.acc = {0, 0, -1}, .dir = {1, 0, 0, 0, 1, 0, 0, 0, 1}};
    MotionState *s = PTR(out);
    if (max <= 0) return 0;
    int n = ld_u32(handle) == SIX_AXIS_FULL_KEY && input_motion_enabled() && !kern32_lockstep ? motion_read(motion_global(), s, max, plat_now_ns()) : 0;
    if (!n) s[n++] = rest;
    for (int i = n; i < max; i++) s[i] = s[n - 1];
    return n;
}
static void six_axis_state(Cpu32 *c) { six_axis_fill(c->r[0], 1, c->r[1]); }
static void six_axis_states(Cpu32 *c) { c->r[0] = six_axis_fill(c->r[0], (int)c->r[1], c->r[2]); }

static void controller_applet(Cpu32 *c) {                  // (ControllerSupportResultInfo *, const ControllerSupportArg &)
    int least = (int8_t)ld_u8(c->r[1]), most = (int8_t)ld_u8(c->r[1] + 1), two = 0;   // players
    if (sync32_player() >= 0) two = least >= 2;            // the other player is at their own machine
    else if (least >= 2) two = input_player_2(1);
    else input_player_2(0);
    if (two != __atomic_exchange_n(&player_2, two, __ATOMIC_ACQ_REL) && style_events[1]) kern32_event_signal(style_events[1]);
    rt32_log("input: the controller dialog for %d to %d players: %d", least, most, 1 + two);
    st_u32(c->r[0], 1 + (uint32_t)two);                    // players
    st_u32(c->r[0] + 4, 0);                                // NpadId::No1
    c->r[0] = least >= 2 && !two ? RESULT(206, 3010) : 0;  // the player closed the dialog
}

void input32_bind(void) {
    static const struct { const char *symbol; Fn32 fn; } table[] = {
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
        {"_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", six_axis_handles},
        {"_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE", six_axis_start},
        {"_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE", six_axis_state},
        {"_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE", six_axis_states},
        {"_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", vibration_handles},
        {"_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", host32_return_0},
        {"_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE", send_vibration},
        {"_ZN2nn3hid6detail19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi", send_vibrations},
        {"_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE", controller_applet},
    };
    for (size_t i = 0; i < sizeof table / sizeof *table; i++) rt32_override(table[i].symbol, table[i].fn);
}

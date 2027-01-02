// alph.ini, next to alph.exe: written with the default controls when there is none, and read again while the game runs
// when it is saved, so that a changed binding works at once. The format is that of runtime/cfg.c.
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "input_map.h"
#include "platform/platform.h"
#define CPU32_STATE_ONLY
#include "net32.h"
#include "services32.h"

static const struct { uint8_t action; const char *what; } controls[] = {
    {B_A, "throw, pluck, punch, confirm"}, {B_B, "whistle, back"}, {B_X, "charge"}, {B_Y, "switch leader, use item"},
    {B_L, "choose who to throw (the mouse wheel does too)"}, {B_R, "choose who to throw, the other way"},
    {B_ZL, "camera behind the leader, previous page"}, {B_ZR, "lock on, next page"},
    {B_LEFT, "dodge left"}, {B_RIGHT, "dodge right"}, {B_UP, "hints"}, {B_DOWN, "D-pad down"},
    {B_PLUS, "pause menu"}, {B_MINUS, "KopPad"}, {B_STICK_L, "left stick click"}, {B_STICK_R, "right stick click"},
    {B_SL_UP, "walk"}, {B_SL_LEFT, NULL}, {B_SL_DOWN, NULL}, {B_SL_RIGHT, NULL},
    {B_SR_UP, "look around (the mouse does too, see mouse_aim)"}, {B_SR_LEFT, NULL}, {B_SR_DOWN, NULL}, {B_SR_RIGHT, NULL},
    {B_SQUAD_UP, "move the squad"}, {B_SQUAD_LEFT, NULL}, {B_SQUAD_DOWN, NULL}, {B_SQUAD_RIGHT, NULL},
    {B_SQUAD, "while held, the right stick and the mouse move the squad (see squad_stick)"},
    {B_LOOK, "while held, the mouse turns the camera"},
    {B_MOUSE, "switches the mouse between moving the cursor and turning the view with it (see mouse_aim)"}};

static int ini(char *path, size_t n) {
    if (!plat_exe_path(path, n)) return 0;
    char *cut = plat_last_sep(path);
    if (!cut || (size_t)(cut + 2 - path) + strlen(cfg_ini_name) > n) return 0;
    strcpy(cut + 1, cfg_ini_name);
    return 1;
}

void settings32_start(void) {                              // before anything reads the bindings: input_map has the defaults
    char path[1024];
    int64_t when;
    if (!ini(path, sizeof path) || plat_fs_mtime(path, &when)) return;
    FILE *f = fopen(path, "wbx");
    if (!f) return;
    fputs("# Alph settings. Remove the # in front of a line and change it; it takes effect when the file is saved.\n"
          "# The same settings are on the start screen and, with F1, Esc or Minus and Plus together, in the game.\n\n"
          "# Shape of the picture, read at the start: auto (that of the display), 16:9, 16:10, 21:9, 2.4:1 or 32:9\n"
          "#aspect_ratio = auto\n"
          "# Resolution the game is drawn at, read at the start: 1 as on the console (1280x720), 2 for 2560x1440, 3 for\n"
          "# 3840x2160, 4 for 5120x2880. Wider or taller pictures have more\n#internal_resolution = 1\n"
          "# Frames a second in the corner of the picture: off, fps or full. F10 switches it in the game\n#perf_overlay = off\n"
          "# 1: start in full screen, borderless. F11 switches it in the game\n#fullscreen = 0\n"
          "# 0: start the game at once, without the screen to play alone, host or join\n#start_screen = 1\n"
          "# 0: do not ask GitHub for a newer version at the start\n#update_check = 1\n"
          "# The server that passes the packets of online play on. Both players need the same (relay/README.md)\n#relay = " NET32_RELAY "\n"
          "# Frames shown a second, read at the start: 60, 90, 120, 144 or any other up to 1000. Without it the game's own\n"
          "# 30. Online each player has their own\n#frame_rate = 60\n"
          "# 1: the right stick moves the squad, as in Pikmin 1 and 2, and turns the camera while bind_SQUAD is held. 0: the\n"
          "# other way round. Not in online play, as everything that moves the squad\n#squad_stick = 0\n"
          "# 1: the mouse moves the cursor, and the camera while LOOK is held (the middle button).\n"
          "# 2: the mouse turns the camera, and the cursor stays in the middle of the view. bind_MOUSE switches between 1 and 2.\n"
          "# 0: the mouse turns the camera alone, and walking aims as with a gamepad\n#mouse_aim = 1\n"
          "# Motion sensors of the gamepad, for the game's own motion controls: 1 or 0\n#motion = 1\n"
          "# Rumble strength in percent, 0 (off) to 300. Volume of the game, 0 to 100\n#rumble_strength = 130\n#volume = 100\n"
          "# Buttons shown: live (those of the device in use), pc, xbox, playstation or nintendo\n#prompts = live\n"
          "# Which gamepad button is A: auto (the one labelled A), xbox (the bottom one) or nintendo (the right one)\n"
          "#pad_layout = auto\n"
          "# Mouse speed of the cursor, 0 (mouse off) to 10, and of the camera, 0.1 to 10\n#mouse_sens = 1\n#camera_sens = 1\n"
          "# Mouse up and down looks up and down: 1, the other way round: -1, or not at all: 0\n#camera_tilt = 1\n"
          "# Stick dead zone in percent, 0 to 50\n#stick_deadzone = 8\n\n"
          "# Controls: key:<name> and pad:<name>, separated by commas. pad:default keeps the gamepad's own button. The\n"
          "# game's prompts show the first key. Keys: a-z 0-9 space tab enter backspace lshift rshift lctrl rctrl lalt\n"
          "# capslock insert delete home end pageup pagedown up down left right f2-f7 f9 f12 num0-num9 num_add num_sub\n"
          "# num_mul num_div num_decimal minus equals lbracket rbracket semicolon apostrophe comma period slash\n"
          "# backslash grave mouse_l mouse_r mouse_m mouse_x1 mouse_x2. Pads: south east west north l r zl zr start back\n"
          "# lstick rstick dpad_left dpad_up dpad_right dpad_down lpaddle1 rpaddle1 lpaddle2 rpaddle2 touchpad, and the\n"
          "# ways of a stick or of a finger on the touchpad: lstick_left lstick_up lstick_right lstick_down, the same with\n"
          "# rstick_ and touch_. An input bound here leaves whatever had it by default\n", f);
    for (size_t i = 0; i < sizeof controls / sizeof *controls; i++) {
        int a = controls[i].action, n = 0;
        if (controls[i].what) fprintf(f, "\n# %s\n", controls[i].what);
        fprintf(f, "#bind_%s = ", input_action_name(a));
        for (int k = 0; k < input_map.nkeys; k++)
            if (input_map.keys[k].action == a) fprintf(f, "%skey:%s", n++ ? ", " : "", input_key_name(input_map.keys[k].key));
        fprintf(f, "%spad:default\n", n ? ", " : "");
    }
    fclose(f);
    rt32_log("settings: wrote %s", path);
}

static char *trimmed(char *s) {
    while (isspace((unsigned char)*s)) s++;
    for (char *e = s + strlen(s); e > s && isspace((unsigned char)e[-1]);) *--e = 0;
    return s;
}

static void reload(const char *path) {                     // the settings that apply at once, and the bindings
    uint64_t size;
    char *data = (char *)plat_file_read(path, &size), *p = data;
    if (!data) return;                                     // being saved: the next look
    uint32_t bound = 0;
    if (size >= 3 && !memcmp(p, "\xEF\xBB\xBF", 3)) p += 3;
    for (char *next; p; p = next) {
        next = strchr(p, '\n');
        if (next) *next++ = 0;
        char *key = trimmed(p), *eq = strchr(key, '='), name[80];
        if (!eq || strchr("#;[", *key)) continue;
        *eq = 0;
        key = trimmed(key);
        for (char *k = key; *k; k++) *k = (char)toupper((unsigned char)*k);
        if (!strncmp(key, "TOTK_", 5)) key += 5;
        int bind = 0;
        for (int a = 0; a < ACTION_COUNT; a++)
            if (!strncmp(key, "BIND_", 5) && !strcmp(key + 5, input_action_name(a))) bind = 1, bound |= 1u << a;
        const CfgMeta *m = bind ? NULL : cfg_meta(key);
        if (!bind && strcmp(key, "PROMPTS") && strcmp(key, "SQUAD_STICK") && strcmp(key, "MOUSE_AIM") && (!m || !m->live)) continue;
        snprintf(name, sizeof name, "TOTK_%s", key);
        const char *had = cfg_get(name), *value = trimmed(eq + 1);
        if (!had || strcmp(had, value)) cfg_set(name, value);
    }
    free(data);
    for (int a = 0; a < ACTION_COUNT; a++) {               // a line taken out: the default again
        char name[80];
        snprintf(name, sizeof name, "TOTK_BIND_%s", input_action_name(a));
        const char *had = cfg_get(name), *key = name + 5;
        if (!(bound >> a & 1) && had && *had) cfg_reset(&key, 1);
    }
    rt32_log("settings: read %s again", path);
}

void settings32_frame(void) {                              // looks at the file once a second
    static char path[1024];
    static uint64_t next;
    static int64_t seen;
    uint64_t now = plat_now_ns();
    if (now < next) return;
    int first = !next;
    next = now + 1000000000;
    if (first && !ini(path, sizeof path)) path[0] = 0;
    int64_t when = 0;
    if (!path[0] || !plat_fs_mtime(path, &when) || when == seen) return;
    seen = when;
    if (!first) reload(path);
}

// See options32.h. The settings are those of alph.ini: a change goes through runtime/cfg.c, which the rest of the program
// reads, and into the file a moment later. What the program reads only at its start says so when it is changed in the game.
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "draw32.h"
#include "input.h"
#include "input_map.h"
#include "options32.h"
#include "platform/platform.h"
#define CPU32_STATE_ONLY
#include "services32.h"

// ---- the rows of the first three pages: a choice of `values`, or a number from `from` to `to`
typedef struct {
    const char *key, *what, *more, *def;
    const char *const *values, *const *names;
    double from, to, step;
    int start;                                             // read at the start only
} Row;
#define LIST(...) (const char *const[]){__VA_ARGS__, NULL}
static const char *const no_yes[] = {"0", "1", NULL}, *const off_on[] = {"Off", "On", NULL};

static const Row picture[] = {
    {"FRAME_RATE", "Frame rate", "Real frames, nothing interpolated. The console shows 30. Online each player has their own.", "30",
     LIST("30", "60", "75", "90", "120", "144", "165", "240"), LIST("30, as on the console", "60", "75", "90", "120", "144", "165", "240"), .start = 1},
    {"INTERNAL_RESOLUTION", "Resolution", "What the game is drawn at. Higher is sharper, and takes a faster graphics card.", "1",
     LIST("1", "2", "3", "4"), LIST("1280x720, as on the console", "2560x1440", "3840x2160", "5120x2880"), .start = 1},
    {"ASPECT_RATIO", "Aspect ratio", "A wider picture shows more of the world.", "auto",
     LIST("auto", "16:9", "16:10", "21:9", "2.4:1", "32:9"), LIST("That of the display", "16:9", "16:10", "21:9", "2.4:1", "32:9"), .start = 1},
    {"FULLSCREEN", "Full screen", "Without a border. F11 switches it in the game.", "0", no_yes, off_on},
    {"PERF_OVERLAY", "Show the frame rate", "Shown in the corner of the picture. F10 switches it in the game.", "off",
     LIST("off", "fps", "full"), LIST("No", "Yes", "With frame times")}};
static const Row controls[] = {
    {"SQUAD_STICK", "Right stick", "Held in, it does the other. Online it always turns the camera.", "0", no_yes, LIST("Turns the camera", "Moves the squad")},
    {"STICK_DEADZONE", "Stick dead zone", "Raise it when something moves with nobody touching the stick.", "8", .from = 0, .to = 50, .step = 1},
    {"PAD_LAYOUT", "Button A of the controller", "Automatic takes the button with an A on it.", "auto",
     LIST("auto", "xbox", "nintendo"), LIST("Automatic", "The bottom button", "The right button")},
    {"MOTION", "Motion sensors", "For the game's own motion controls. Turn those on in the game's options too.", "1", no_yes, off_on},
    {"RUMBLE_STRENGTH", "Rumble", "In percent. 0 turns it off.", "130", .from = 0, .to = 300, .step = 10},
    {"MOUSE_AIM", "Mouse", "Aiming, it turns the camera while \"Hold to turn the camera\" is held.", "1",
     LIST("1", "2", "0"), LIST("Aims", "Turns the camera and aims with it", "Turns only the camera")},
    {"MOUSE_SENS", "Mouse speed", "Of the throw cursor. 0 turns the mouse off.", "1", .from = 0, .to = 10, .step = .1},
    {"CAMERA_SENS", "Mouse speed of the camera", "Whenever the mouse turns the camera, held or always.", "1", .from = .1, .to = 10, .step = .1},
    {"CAMERA_TILT", "Mouse up and down", "What it does to the camera.", "1", LIST("1", "-1", "0"), LIST("Looks up and down", "The other way round", "Nothing")},
    {"PROMPTS", "Button prompts", "What the game's hints show.", "live",
     LIST("live", "pc", "xbox", "playstation", "nintendo"), LIST("Of the device in use", "Keyboard and mouse", "Xbox", "PlayStation", "Nintendo")}};
static const Row general[] = {
    {"VOLUME", "Volume", "In percent.", "100", .from = 0, .to = 100, .step = 5},
    {"START_SCREEN", "Start screen", "Off: Alph goes straight into the game, alone. This page stays within reach there, with F1.", "1", no_yes, off_on},
    {"UPDATE_CHECK", "Look for updates", "Asks GitHub for a newer version when Alph starts, and offers it.", "1", no_yes, off_on}};

// ---- the rows of the last: what can be bound
static const struct { uint8_t action; const char *what; } binds[] = {
    {B_A, "Throw, pluck, confirm"}, {B_B, "Whistle, back"}, {B_X, "Charge"}, {B_Y, "Switch leader, use item"},
    {B_L, "Choose who to throw"}, {B_R, "The same, other way"}, {B_ZL, "Camera behind the leader"}, {B_ZR, "Lock on"},
    {B_LEFT, "Dodge left"}, {B_RIGHT, "Dodge right"}, {B_UP, "Hints"}, {B_DOWN, "D-pad down"},
    {B_PLUS, "Pause menu"}, {B_MINUS, "KopPad"}, {B_STICK_L, "Left stick click"}, {B_STICK_R, "Right stick click"},
    {B_SL_UP, "Walk forward"}, {B_SL_DOWN, "Walk back"}, {B_SL_LEFT, "Walk left"}, {B_SL_RIGHT, "Walk right"},
    {B_SR_UP, "Look up"}, {B_SR_DOWN, "Look down"}, {B_SR_LEFT, "Look left"}, {B_SR_RIGHT, "Look right"},
    {B_SQUAD_UP, "Squad forward"}, {B_SQUAD_DOWN, "Squad back"}, {B_SQUAD_LEFT, "Squad left"}, {B_SQUAD_RIGHT, "Squad right"},
    {B_SQUAD, "Hold to move the squad"}, {B_LOOK, "Hold to turn the camera"},
    {B_MOUSE, "Switch the mouse: aim, turn"}};
enum { BINDS = sizeof binds / sizeof *binds };             // and one more row: all as it was

static const struct { const char *name; const Row *rows; int n; } pages[] = {
    {"Picture", picture, sizeof picture / sizeof *picture}, {"Controls", controls, sizeof controls / sizeof *controls},
    {"Buttons", NULL, BINDS + 1}, {"General", general, sizeof general / sizeof *general}};
enum { PAGES = sizeof pages / sizeof *pages, KEYS = 2, SHOWN = 8 };

static int page, at, first, cell, in_game, waiting, dirty, kind = PAD_KIND_NONE;
static uint64_t save_at, wait_until;
static float mouse_x = -1, mouse_y = -1;
static char note[120];
static InputMap map;
static unsigned seen;
static struct { const Row *row; char value[32]; } begun[8];  // what the game was started with
static int begun_n;

static const char *value_of(const Row *r) {
    char name[80];
    snprintf(name, sizeof name, "TOTK_%s", r->key);
    const char *v = cfg_get(name);
    return v && *v ? v : r->def;
}
static int fixed(const Row *r) {                           // by the environment
    char name[80];
    snprintf(name, sizeof name, "TOTK_%s", r->key);
    return cfg_from_env(name);
}
static int needs_start(const Row *r) {
    for (int i = 0; in_game && i < begun_n; i++) if (begun[i].row == r) return strcmp(begun[i].value, value_of(r)) != 0;
    return 0;
}
static int index_of(const Row *r) {                        // -1: a value of the player's own
    for (int i = 0; r->values[i]; i++) if (!strcasecmp(r->values[i], value_of(r))) return i;
    return -1;
}
static void changed(void) { dirty = 1, save_at = plat_now_ns() + 700000000; }

static void step(const Row *r, int way) {
    char name[80], s[32];
    if (fixed(r)) { snprintf(note, sizeof note, "Set by the environment variable TOTK_%s", r->key); return; }
    if (r->values) {
        int n = 0, i = index_of(r);
        while (r->values[n]) n++;
        if (i < 0) {                                       // the next of the list in that direction, for a number
            double now = atof(value_of(r));
            for (i = 0; i < n && atof(r->values[i]) < now;) i++;
            if (way < 0) i--;
            i = i < 0 ? 0 : i >= n ? n - 1 : i;
        } else i = (i + way + n) % n;
        snprintf(s, sizeof s, "%s", r->values[i]);
    } else {
        double v = round(atof(value_of(r)) / r->step + way) * r->step;
        snprintf(s, sizeof s, "%.*f", r->step < 1, v < r->from ? r->from : v > r->to ? r->to : v);
    }
    snprintf(name, sizeof name, "TOTK_%s", r->key);
    cfg_set(name, s);
    changed();
}

// ---- bindings
static void take_map(void) {
    unsigned v = cfg_version();
    if (v == seen) return;
    seen = v;
    if (in_game) input_map_snapshot(&map);
    else input_map_configure(), map = input_map;           // nothing reads the devices yet
}
static int layout(void) {
    int l = in_game ? input_pad_layout() : -1;
    return l >= 0 ? l : input_pad_layout_pick(value_of(&controls[2]), kind == PAD_KIND_NINTENDO);
}
static const char *what_of(int action) {
    for (int i = 0; i < BINDS; i++) if (binds[i].action == action) return binds[i].what;
    return "nothing";
}
static void write_binds(void) {                            // the lines that give `map`
    for (int a = 0; a < ACTION_COUNT; a++) {
        char name[80], line[INPUT_BINDING_TEXT_MAX];
        snprintf(name, sizeof name, "TOTK_BIND_%s", input_action_name(a));
        input_map_line(&map, a, line, sizeof line);
        const char *had = cfg_get(name), *key = name + 5;
        if (!strcmp(had ? had : "", line)) continue;
        if (*line) cfg_set(name, line);
        else cfg_reset(&key, 1);
    }
    changed();
}
static void bind(int key, int pad) {                       // to the cell the player is on; both 0 clears it
    take_map();
    int action = binds[at].action, other = cell < KEYS ? input_map_set_key(&map, action, cell, key) : input_map_set_pad(&map, action, layout(), pad);
    if (other >= 0) snprintf(note, sizeof note, cell < KEYS ? "Taken from: %s" : "Changed places with: %s", what_of(other));
    write_binds();
}
static void unbind_all(void) {
    char names[ACTION_COUNT][32];
    const char *keys[ACTION_COUNT];
    for (int a = 0; a < ACTION_COUNT; a++) snprintf(names[a], sizeof names[a], "BIND_%s", input_action_name(a)), keys[a] = names[a];
    cfg_reset(keys, ACTION_COUNT);
    changed();
    snprintf(note, sizeof note, "All keys and buttons are as they were at first");
}

static const char *key_label(int key, char out[24]) {
    static const struct { uint8_t key; const char *name; } own[] = {
        {KEY_LSHIFT, "Left Shift"}, {KEY_RSHIFT, "Right Shift"}, {KEY_LCTRL, "Left Ctrl"}, {KEY_RCTRL, "Right Ctrl"}, {KEY_LALT, "Left Alt"},
        {KEY_CAPSLOCK, "Caps Lock"}, {KEY_PAGEUP, "Page Up"}, {KEY_PAGEDOWN, "Page Down"}, {KEY_UP, "Up"}, {KEY_DOWN, "Down"}, {KEY_LEFT, "Left"},
        {KEY_RIGHT, "Right"}, {KEY_MOUSE_L, "Left mouse"}, {KEY_MOUSE_R, "Right mouse"}, {KEY_MOUSE_M, "Wheel click"}, {KEY_MOUSE_X1, "Mouse 4"},
        {KEY_MOUSE_X2, "Mouse 5"}, {KEY_NUM_ADD, "Num +"}, {KEY_NUM_SUB, "Num -"}, {KEY_NUM_MUL, "Num *"}, {KEY_NUM_DIV, "Num /"}, {KEY_NUM_DECIMAL, "Num ."}};
    for (size_t i = 0; i < sizeof own / sizeof *own; i++) if (own[i].key == key) return own[i].name;
    uint32_t c = input_key_char(key);
    if (c > 32 && c < 127) { snprintf(out, 24, "%c", (int)c); return out; }
    if (key >= KEY_NUM0 && key <= KEY_NUM9) { snprintf(out, 24, "Num %d", key - KEY_NUM0); return out; }
    snprintf(out, 24, "%s", input_key_name(key) ? input_key_name(key) : "");
    for (char *p = out; *p; p++) if (p == out || !isalpha((unsigned char)p[-1])) *p = (char)toupper((unsigned char)*p);
    return out;
}
static const char *pad_label(int pad) {
    static const char *const face[3][4] = {{"B", "A", "Y", "X"}, {"A", "B", "X", "Y"}, {"Cross", "Circle", "Square", "Triangle"}};
    static const char *const more[3][8] = {{"Left stick in", "Right stick in", "L", "R", "+", "-", "ZL", "ZR"},
        {"Left stick in", "Right stick in", "LB", "RB", "Menu", "View", "LT", "RT"}, {"L3", "R3", "L1", "R1", "Options", "Share", "L2", "R2"}};
    static const char *const rest[] = {[PAD_DPAD_LEFT] = "D-pad left", "D-pad up", "D-pad right", "D-pad down",
        [PAD_LPADDLE1] = "Left paddle 1", "Right paddle 1", "Left paddle 2", "Right paddle 2", "Touchpad click",
        [PAD_LS_LEFT] = "Left stick left", "Left stick up", "Left stick right", "Left stick down", "Right stick left", "Right stick up",
        "Right stick right", "Right stick down", "Touchpad left", "Touchpad up", "Touchpad right", "Touchpad down"};
    int k = kind == PAD_KIND_NINTENDO ? 0 : kind == PAD_KIND_PLAYSTATION ? 2 : 1;
    if (pad >= PAD_SOUTH && pad <= PAD_NORTH) return face[k][pad - PAD_SOUTH];
    if (pad >= PAD_LSTICK && pad <= PAD_BACK) return more[k][pad - PAD_LSTICK];
    if (pad == PAD_ZL || pad == PAD_ZR) return more[k][6 + pad - PAD_ZL];
    return pad > 0 && pad < PAD_ALL && rest[pad] ? rest[pad] : "";
}

// ---- what the player does
void options32_open(int game) {
    in_game = game, waiting = 0, note[0] = 0, seen = cfg_version() - 1;
    for (int p = 0; game && !begun_n && p < PAGES; p++)
        for (int i = 0; pages[p].rows && i < pages[p].n; i++)
            if (pages[p].rows[i].start) begun[begun_n].row = &pages[p].rows[i], snprintf(begun[begun_n].value, sizeof begun->value, "%s", value_of(&pages[p].rows[i])), begun_n++;
}
void options32_save(void) {
    if (dirty && !cfg_save()) rt32_log("settings: alph.ini cannot be written");
    dirty = 0;
}
int options32_tick(void) {
    static uint64_t last;
    uint64_t now = plat_now_ns();
    if (dirty && now > save_at) options32_save();
    if (waiting && now > wait_until) { waiting = 0; return 1; }
    if (cfg_version() == seen && (!waiting || now - last < 200000000)) return 0;
    last = now;
    return 1;
}
int options32_waiting(void) { return waiting; }
void options32_got(int key, int pad) {
    int want = waiting;
    waiting = 0;
    if (want == 1 ? key : pad) bind(key, pad);
}
static void turn(int way) { page = (page + way + PAGES) % PAGES, at = first = cell = 0; }
static void capture(void) { waiting = cell < KEYS ? 1 : 2, wait_until = plat_now_ns() + 6000000000ull; }

int options32_act(int what) {
    const Row *r = pages[page].rows ? &pages[page].rows[at] : NULL;
    int n = pages[page].n, way = what == OPT_LEFT ? -1 : what == OPT_RIGHT ? 1 : 0;
    if (what == OPT_NONE) return 1;
    note[0] = 0;
    if (what == OPT_BACK) return 0;
    if (what == OPT_PREV || what == OPT_NEXT) turn(what == OPT_NEXT ? 1 : -1);
    if (what == OPT_UP) at = (at + n - 1) % n;
    if (what == OPT_DOWN) at = (at + 1) % n;
    if (r && (way || what == OPT_ENTER)) step(r, way ? way : 1);
    if (r && what == OPT_ERASE && !fixed(r)) {
        cfg_reset(&r->key, 1);
        changed();
    }
    if (!r && way) cell = (cell + way + KEYS + 1) % (KEYS + 1);
    if (!r && what == OPT_ENTER) {
        if (at == BINDS) unbind_all();
        else capture();
    }
    if (!r && what == OPT_ERASE && at < BINDS) bind(0, 0);
    if (at < first) first = at;
    if (at >= first + SHOWN) first = at - SHOWN + 1;
    return 1;
}

enum { TAB_Y = 88, ROW_Y = 146, ROW_H = 36, ROW_STEP = 40, CELL_X = 394, CELL_W = 160, CELL_STEP = 166 };
static int row_under(float x, float y) {
    int i = (int)floorf((y - ROW_Y) / ROW_STEP);
    return x >= 60 && x < 900 && i >= 0 && i < SHOWN && first + i < pages[page].n && y - ROW_Y - (float)(i * ROW_STEP) < ROW_H ? first + i : -1;
}
static int tab_under(float x, float y) { return y >= TAB_Y && y < TAB_Y + 34 && x >= 60 && x < 60 + 160 * PAGES ? (int)((x - 60) / 160) : -1; }
void options32_hover(float x, float y) { mouse_x = x, mouse_y = y; }
int options32_click(float x, float y) {
    int t = tab_under(x, y), i = row_under(x, y);
    if (x >= 800 && x < 900 && y >= 48 && y < 82) return options32_act(OPT_BACK);
    if (t >= 0) { note[0] = 0; turn(t - page); return 1; }
    if (i < 0) return 1;
    at = i;
    if (pages[page].rows) return options32_act(x < 500 ? OPT_NONE : x < 700 ? OPT_LEFT : OPT_RIGHT);
    int c = (int)floorf((x - CELL_X) / CELL_STEP);
    if (at < BINDS && (c < 0 || c > KEYS)) return 1;
    if (at < BINDS) cell = c;
    return options32_act(OPT_ENTER);
}

// ---- the page
static void draw_row(const Row *r, float y, int chosen) {
    char s[48];
    int i = r->values ? index_of(r) : -1;
    if (i >= 0) snprintf(s, sizeof s, "%s", r->names[i]);
    else snprintf(s, sizeof s, "%s", value_of(r));
    draw32_words(84, y + 25, 19, fixed(r) ? GREY : WHITE, 0, r->what);
    draw32_words(690, y + 25, 18, needs_start(r) ? WARN : fixed(r) ? GREY : WHITE, 1, s);
    if (!chosen || fixed(r)) return;
    draw32_words(510, y + 25, 19, LEAF, 0, "<");
    draw32_words(876, y + 25, 19, LEAF, 2, ">");
}
static void draw_bind(int i, float y, int chosen) {
    uint8_t keys[INPUT_BINDING_MAX], pads[INPUT_PAD_BINDING_MAX];
    if (i == BINDS) { draw32_words(480, y + 25, 19, WHITE, 1, "Put all keys and buttons back"); return; }
    int nk = input_map_keys_of(&map, binds[i].action, keys, INPUT_BINDING_MAX), np = input_map_pads_of(&map, binds[i].action, layout(), pads, INPUT_PAD_BINDING_MAX);
    draw32_words(84, y + 25, 18, WHITE, 0, binds[i].what);
    for (int c = 0; c <= KEYS; c++) {
        char s[24] = "";
        float x = CELL_X + (float)(c * CELL_STEP);
        int on = chosen && c == cell;
        const char *t = c < KEYS ? c < nk ? key_label(keys[c], s) : "" : np ? pad_label(pads[0]) : "";
        draw32_box(x, y + 3, CELL_W, ROW_H - 6, 6, on ? waiting ? GRASS_LIT : GRASS : UNDER);
        draw32_words(x + CELL_W / 2, y + 24, 16, on && waiting ? WHITE : *t ? WHITE : FAINT, 1, on && waiting ? "..." : *t ? t : "-");
    }
}
void options32_draw(int by_pad, int pad_kind) {
    kind = pad_kind;
    take_map();
    int over = row_under(mouse_x, mouse_y), tab = tab_under(mouse_x, mouse_y), n = pages[page].n;
    draw32_words(60, 74, 34, WHITE, 0, "Settings");
    draw32_box(800, 48, 100, 34, 8, mouse_x >= 800 && mouse_x < 900 && mouse_y >= 48 && mouse_y < 82 ? CHOSEN : PANEL);
    draw32_words(850, 71, 17, WHITE, 1, in_game ? "Close" : "Back");
    for (int i = 0; i < PAGES; i++) {
        float x = 60 + 160 * (float)i;
        draw32_words(x + 75, TAB_Y + 23, 19, i == page || i == tab ? WHITE : GREY, 1, pages[i].name);
        if (i == page) draw32_box(x + 20, TAB_Y + 31, 110, 4, 2, LEAF);
    }
    if (!pages[page].rows) {
        draw32_words(CELL_X + CELL_STEP - 3, TAB_Y + 53, 12, GREY, 1, "Keys and mouse");
        draw32_words(CELL_X + 2 * CELL_STEP + CELL_W / 2, TAB_Y + 53, 12, GREY, 1, "Controller");
    }
    for (int i = first; i < n && i < first + SHOWN; i++) {
        float y = ROW_Y + (float)((i - first) * ROW_STEP);
        draw32_box(60, y, 840, ROW_H, 8, i == at ? CHOSEN : i == over ? UNDER : PANEL);
        if (i == at) draw32_box(60, y + 6, 4, ROW_H - 12, 2, LEAF);
        if (pages[page].rows) draw_row(&pages[page].rows[i], y, i == at);
        else draw_bind(i, y, i == at);
    }
    if (n > SHOWN) {
        float all = SHOWN * ROW_STEP - 4, h = all * SHOWN / (float)n;
        draw32_box(908, ROW_Y, 5, all, 2, PANEL);
        draw32_box(908, ROW_Y + (all - h) * (float)first / (float)(n - SHOWN), 5, h, 2, FAINT);
    }
    const Row *r = pages[page].rows ? &pages[page].rows[at] : NULL;
    int left = r && needs_start(r);
    char s[140];
    int seconds = waiting ? (int)((wait_until - plat_now_ns()) / 1000000000ull) + 1 : 0;
    if (waiting) snprintf(s, sizeof s, waiting == 1 ? "%s: press a key or a mouse button. Esc keeps it as it is. (%d)" : "%s: press a button or push a stick on the controller. Esc keeps it as it is. (%d)", binds[at].what, seconds);
    else if (note[0]) snprintf(s, sizeof s, "%s", note);
    else if (left) snprintf(s, sizeof s, "Takes effect when Alph is started again.");
    else snprintf(s, sizeof s, "%s", r ? r->more : at == BINDS ? "What you have changed on this page is forgotten." : in_game ? "Works at once. The game's hints show the first key." : "The game's hints show the first key.");
    draw32_words(60, 484, 16, waiting || note[0] || left ? WARN : GREY, 0, s);
    snprintf(s, sizeof s, "%s   %s turn the page.   %s %s.", r ? by_pad ? "Left and right change.   X puts it back." : "Left and right change.   Del puts it back."
        : by_pad ? "A binds.   X clears." : "Enter binds.   Del clears.", by_pad ? "L and R" : "Q and E", by_pad ? "B" : "Esc", in_game ? "closes" : "goes back");
    draw32_words(60, 514, 14, FAINT, 0, s);
    if (in_game) draw32_words(900, 514, 14, FAINT, 2, "The game goes on meanwhile.");
}

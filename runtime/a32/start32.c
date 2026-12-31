// The screen before the game: play alone, host a game or join one. It is a window of its own, gone before the game opens
// its window, drawn by SDL on every system, and works with keys, mouse and gamepad.
//
// A host gets an invite code, which is the name of the relay's room (net32.c), and gives it to a friend, or has the relay
// list the game for everybody under a name. While a session is being made net32.c calls ticked(), which keeps the window
// alive and lets the player give up.
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "cfg.h"
#include "draw32.h"
#include "input_map.h"
#include "options32.h"
#include "platform/platform.h"
#define CPU32_STATE_ONLY
#include "services32.h"
#include "start32.h"

// ---- invite codes: no vowels, so that none is a word, and nothing that is easily taken for something else
#define CODE 6
static const char letters[] = "BCDFGHJKMNPQRSTVWXYZ23456789";
void start32_code(char room[16]) {
    memset(room, 0, 16);
    for (int i = 0; i < CODE;) {
        uint8_t r;
        if (!plat_random(&r, 1)) rt32_fatal("online: no random numbers for a code");
        if (r < 252) room[i++] = letters[r % 28];          // 252: a multiple of 28, so that all are as likely
    }
}
int start32_code_read(const char *typed, char room[16]) {
    int n = 0;
    memset(room, 0, 16);
    for (; *typed; typed++) {
        int c = toupper((unsigned char)*typed);
        if (c == ' ' || c == '-' || c == '\t' || c == '\r' || c == '\n') continue;
        if (n == CODE || !strchr(letters, c)) return 0;
        room[n++] = (char)c;
    }
    return n == CODE;
}
const char *start32_code_show(const char *room) {
    static char s[20];
    if (strlen(room) == CODE) snprintf(s, sizeof s, "%.3s %.3s", room, room + 3);
    else snprintf(s, sizeof s, "%s", room);
    return s;
}
const char *start32_relay(void) {
    const char *r = cfg_get("TOTK_RELAY");
    return r && *r ? r : NET32_RELAY;
}

// ---- the window
static SDL_Window *win;
static SDL_Surface *to;
static int quit, video;

static int open_window(void) {
    if (win) return 1;
    if (!video && !(video = SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD))) return 0;
    const char *f = cfg_get("TOTK_FULLSCREEN");
    float scale = 1;
#ifdef _WIN32                                              // elsewhere the desktop enlarges windows itself
    scale = fmaxf(1, SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay()));
#endif
    win = SDL_CreateWindow("Alph", (int)(W * scale), (int)(H * scale), SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (f && atoi(f) ? SDL_WINDOW_FULLSCREEN : 0));
    if (!win) return 0;
    SDL_SetWindowMinimumSize(win, W / 2, H / 2);
    SDL_StartTextInput(win);
    SDL_RaiseWindow(win);
    return 1;
}
void start32_close(void) {
    if (win) SDL_DestroyWindow(win);
    win = NULL;
    if (video) SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    video = 0;
}

// ---- what the player does
enum { NONE, UP, DOWN, LEFT, RIGHT, ENTER, ESCAPE, ERASE, PASTE, CHAR, CLICK, PREV, NEXT, WHEEL_UP, WHEEL_DOWN };
typedef struct { int what, c, at; } Act;                   // c: the character; at: the item under the mouse
static struct { float x, y, w, h; int id; } spots[40];     // items of the picture on show, for the mouse
static int spot_n, hover = -1;
static float mouse_x = -1, mouse_y = -1;                   // in the picture's units
static int held, by_pad;
static uint64_t again;
static int in_options;                                     // the settings page finds out itself what is under the mouse

static int spot_at(float x, float y) {
    float d = SDL_GetWindowPixelDensity(win);
    draw32_point(x * d, y * d, &x, &y);
    mouse_x = x, mouse_y = y;
    for (int i = spot_n - 1; i >= 0; i--)
        if (x >= spots[i].x && y >= spots[i].y && x < spots[i].x + spots[i].w && y < spots[i].y + spots[i].h) return spots[i].id;
    return -1;
}
static int pad_act(const SDL_GamepadButtonEvent *b) {
    SDL_Gamepad *g = SDL_GetGamepadFromID(b->which);
    int swapped = g && SDL_GetGamepadButtonLabel(g, SDL_GAMEPAD_BUTTON_EAST) == SDL_GAMEPAD_BUTTON_LABEL_A;
    switch (b->button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return UP;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return DOWN;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return LEFT;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return RIGHT;
    case SDL_GAMEPAD_BUTTON_SOUTH: return swapped ? ESCAPE : ENTER;
    case SDL_GAMEPAD_BUTTON_EAST: return swapped ? ENTER : ESCAPE;
    case SDL_GAMEPAD_BUTTON_START: return ENTER;
    case SDL_GAMEPAD_BUTTON_WEST: return ERASE;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return PREV;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return NEXT;
    default: return NONE;
    }
}
static Act next_act(void) {                                // the next one waiting, or NONE
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        Act a = {NONE, 0, -1};
        switch (e.type) {
        case SDL_EVENT_QUIT: case SDL_EVENT_WINDOW_CLOSE_REQUESTED: quit = 1; return (Act){ESCAPE, 0, -1};
        case SDL_EVENT_KEY_DOWN:
            by_pad = 0, hover = -1, mouse_x = mouse_y = -1;
            switch (e.key.key) {
            case SDLK_UP: a.what = UP; break;
            case SDLK_DOWN: case SDLK_TAB: a.what = DOWN; break;
            case SDLK_LEFT: a.what = LEFT; break;
            case SDLK_RIGHT: a.what = RIGHT; break;
            case SDLK_RETURN: case SDLK_KP_ENTER: if (!e.key.repeat) a.what = ENTER; break;
            case SDLK_ESCAPE: if (!e.key.repeat) a.what = ESCAPE; break;
            case SDLK_BACKSPACE: case SDLK_DELETE: a.what = ERASE; break;
            case SDLK_PAGEUP: a.what = PREV; break;
            case SDLK_PAGEDOWN: a.what = NEXT; break;
            case SDLK_V: if (e.key.mod & SDL_KMOD_CTRL) a.what = PASTE; break;
            }
            break;
        case SDL_EVENT_TEXT_INPUT:
            if ((unsigned char)e.text.text[0] < 128) a.what = CHAR, a.c = (unsigned char)e.text.text[0];
            break;
        case SDL_EVENT_MOUSE_MOTION: hover = spot_at(e.motion.x, e.motion.y); break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            by_pad = 0;
            if (e.button.button == SDL_BUTTON_LEFT && in_options) spot_at(e.button.x, e.button.y), a.what = CLICK;
            else if (e.button.button == SDL_BUTTON_LEFT && (a.at = spot_at(e.button.x, e.button.y)) >= 0) a.what = CLICK;
            break;
        case SDL_EVENT_MOUSE_WHEEL: a.what = e.wheel.y > 0 ? WHEEL_UP : e.wheel.y < 0 ? WHEEL_DOWN : NONE; break;
        case SDL_EVENT_GAMEPAD_ADDED: SDL_OpenGamepad(e.gdevice.which); break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: a.what = pad_act(&e.gbutton), by_pad = 1, hover = -1, mouse_x = mouse_y = -1, again = plat_now_ns() + 400000000; break;
        case SDL_EVENT_GAMEPAD_BUTTON_UP: held = NONE; break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
            int v = e.gaxis.value, side = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY, now = NONE;
            if (e.gaxis.axis != SDL_GAMEPAD_AXIS_LEFTX && !side) break;
            if (abs(v) > 20000) now = side ? v < 0 ? UP : DOWN : v < 0 ? LEFT : RIGHT;
            else if (abs(v) > 10000 || (side ? held != UP && held != DOWN : held != LEFT && held != RIGHT)) break;
            if (now != held && now) a.what = now, by_pad = 1, again = plat_now_ns() + 400000000;
            held = now;
            break;
        }
        }
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) held = a.what >= UP && a.what <= RIGHT ? a.what : NONE;
        if (a.what) return a;
    }
    if (held && plat_now_ns() > again) {
        again = plat_now_ns() + 110000000;
        return (Act){held, 0, -1};
    }
    return (Act){NONE, 0, -1};
}

// ---- drawing a page
static int begin(void) {
    to = SDL_GetWindowSurface(win);
    if (!to || SDL_BYTESPERPIXEL(to->format) != 4) return 0;
    draw32_to(to->pixels, to->w, to->h, to->pitch);
    spot_n = 0;
    return 1;
}
static void item(int id, float x, float y, float w, float h, int chosen) {
    draw32_box(x, y, w, h, 10, chosen ? CHOSEN : hover == id ? UNDER : PANEL);
    if (chosen) draw32_box(x, y + 8, 4, h - 16, 2, LEAF);
    if (spot_n < (int)(sizeof spots / sizeof *spots)) spots[spot_n].x = x, spots[spot_n].y = y, spots[spot_n].w = w, spots[spot_n].h = h, spots[spot_n++].id = id;
}
static void foot(const char *keys, const char *pad) { draw32_words(60, 508, 15, GREY, 0, by_pad ? pad : keys); }
static void end(void) { SDL_UpdateWindowSurface(win); }
static void rest(void) { plat_sleep_ms(15); }

// ---- a line the player writes. With a gamepad up and down change the last character, right adds one, left takes it away.
typedef struct { char s[17]; int most; const char *set; } Line;
static int line_act(Line *l, Act a) {                      // 1: it was for the line
    size_t n = strlen(l->s);
    const char *at = n ? strchr(l->set, l->s[n - 1]) : NULL;
    int m = (int)strlen(l->set);
    if (a.what == CHAR) {
        int c = strchr(l->set, a.c) ? a.c : toupper(a.c);
        if (c && strchr(l->set, c) && (int)n < l->most) l->s[n] = (char)c, l->s[n + 1] = 0;
        return 1;
    }
    if (a.what == ERASE || (by_pad && a.what == LEFT)) {
        if (n) l->s[n - 1] = 0;
        return 1;
    }
    if (by_pad && (a.what == RIGHT || ((a.what == UP || a.what == DOWN) && !n))) {
        if ((int)n < l->most) l->s[n] = l->set[0], l->s[n + 1] = 0;
        return 1;
    }
    if (by_pad && (a.what == UP || a.what == DOWN)) {
        l->s[n - 1] = l->set[((at ? (int)(at - l->set) : 0) + (a.what == UP ? 1 : m - 1)) % m];
        return 1;
    }
    return 0;
}

// ---- pages. Each returns when it is left.
static const char *const wanted[WANTS_N] = {"Anything", "Story co-op", "Missions", "Bingo Battle"};
static char room[16], name[17], own_version[9];
static int wants, public_game;

static int menu(const char *said) {                        // which item, -1: close
    static const struct { const char *what, *more; } items[] = {
        {"Play", "Story, missions and split screen on this PC."},
        {"Host for a friend", "You get a code to give to one friend. Nobody else can join."},
        {"Join with a code", "Type the code your friend gave you."},
        {"Find a game", "See who is looking for somebody to play with."},
        {"Host for everybody", "Your game is listed for other players, under a name you choose."},
        {"Settings", "Picture, controls, keys and buttons, sound."}};
    enum { N = sizeof items / sizeof *items };
    static int at;
    for (;; rest()) {
        for (Act a; (a = next_act()).what;) {
            if (quit || a.what == ESCAPE) return -1;
            said = NULL;
            if (a.what == UP) at = (at + N - 1) % N;
            if (a.what == DOWN) at = (at + 1) % N;
            if (a.what == CLICK) at = a.at;
            if (a.what == ENTER || a.what == CLICK) return at;
        }
        if (!begin()) continue;
        draw32_words(60, 92, 52, WHITE, 0, "Alph");
        draw32_box(172, 52, 14, 14, 7, LEAF);
        for (int i = 0; i < N; i++) {
            float y = 124 + 56 * (float)i;
            item(i, 60, y, 840, 48, at == i);
            draw32_words(84, y + 32, 22, WHITE, 0, items[i].what);
            draw32_words(330, y + 31, 16, GREY, 0, items[i].more);
        }
        if (said) draw32_words(60, 482, 18, WARN, 0, said);
        foot("Arrow keys and Enter, or the mouse.   Esc closes Alph.", "D-pad and A.   B closes Alph.");
        end();
    }
}

static int join_page(void) {                               // 1: a code is in `room`
    static Line code = {.most = CODE, .set = letters};
    const char *said = NULL;
    for (;; rest()) {
        int go = 0;
        for (Act a; (a = next_act()).what;) {
            if (quit || a.what == ESCAPE) return 0;
            if (a.what == PASTE) {
                char *t = SDL_GetClipboardText(), read[16];
                if (t && start32_code_read(t, read)) strcpy(code.s, read), said = NULL;
                else said = "There is no code on the clipboard";
                SDL_free(t);
            } else if (a.what == ENTER || a.what == CLICK) go = 1;
            else if (line_act(&code, a)) said = NULL;
        }
        if (go && start32_code_read(code.s, room)) return 1;
        if (go) said = "A code has six letters and digits";
        if (!begin()) continue;
        draw32_head("Join with a code");
        draw32_words(60, 140, 18, GREY, 0, "Your friend sees the code after choosing \"Host for a friend\".");
        int n = (int)strlen(code.s);
        for (int i = 0; i < CODE; i++) {
            float x = 195 + 92 * (float)i + (i > 2 ? 24 : 0);
            draw32_box(x, 190, 80, 100, 10, i == n || (by_pad && i == n - 1) ? CHOSEN : PANEL);
            char c[2] = {i < n ? code.s[i] : 0};
            draw32_words(x + 40, 260, 56, WHITE, 1, c);
        }
        item(1, 380, 330, 200, 54, n == CODE);
        draw32_words(480, 365, 22, n == CODE ? WHITE : GREY, 1, "Join");
        if (said) draw32_words(480, 430, 18, WARN, 1, said);
        foot("Type it, or Ctrl+V to paste.   Enter joins.   Esc goes back.", "Up and down change a letter, right adds one, left takes it away.   A joins.   B goes back.");
        end();
    }
}

static const char name_letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 .-_";
static int host_page(void) {                               // 1: host for everybody
    static Line line = {.most = 16, .set = name_letters};
    int at = 0;
    const char *said = NULL;
    if (!line.s[0]) {
        const char *was = cfg_get("TOTK_PLAYER_NAME");
        for (int i = 0; was && *was && i < 16; was++) if (strchr(name_letters, *was)) line.s[i++] = *was;
        uint16_t r = 0;
        plat_random(&r, sizeof r);
        if (!line.s[0]) snprintf(line.s, sizeof line.s, "Captain %u", 100 + r % 900);
    }
    for (;; rest()) {
        int go = 0;
        for (Act a; (a = next_act()).what;) {
            if (quit || a.what == ESCAPE) return 0;
            said = NULL;
            if (a.what == CLICK) {
                if (a.at == 1 && at == 1) wants = (wants + 1) % WANTS_N;
                at = a.at, go = at == 2;
            } else if (a.what == ENTER) {
                if (at == 2) go = 1;
                else at++;
            } else if (at == 0 && line_act(&line, a)) continue;
            else if (a.what == UP) at = at ? at - 1 : 2;
            else if (a.what == DOWN) at = (at + 1) % 3;
            else if (at == 1 && a.what == LEFT) wants = (wants + WANTS_N - 1) % WANTS_N;
            else if (at == 1 && a.what == RIGHT) wants = (wants + 1) % WANTS_N;
        }
        size_t n = strlen(line.s), first = strspn(line.s, " ");
        if (go && first < n) {
            while (n && line.s[n - 1] == ' ') line.s[--n] = 0;
            snprintf(name, sizeof name, "%s", line.s + first);
            cfg_set("TOTK_PLAYER_NAME", name);
            char path[1024];
            char *cut = plat_exe_path(path, sizeof path) ? plat_last_sep(path) : NULL;
            if (cut && strlen(cfg_ini_name) < sizeof path - (size_t)(cut + 1 - path)) strcpy(cut + 1, cfg_ini_name), cfg_save_to(path);
            return 1;
        }
        if (go) said = "Write a name first", at = 0;
        if (!begin()) continue;
        draw32_head("Host for everybody");
        draw32_words(60, 134, 17, GREY, 0, "Everybody who looks for a game sees this. The player who joins gets a copy of your save to play with you;");
        draw32_words(60, 156, 17, GREY, 0, "yours stays as it is on this PC. Neither of you sees the other's address.");
        item(0, 60, 186, 840, 58, at == 0);
        draw32_words(84, 222, 20, GREY, 0, "Name");
        char shown[20];
        snprintf(shown, sizeof shown, "%s%s", line.s, at == 0 && plat_now_ms() / 500 % 2 ? "|" : "");
        draw32_words(330, 223, 24, WHITE, 0, shown);
        item(1, 60, 254, 840, 58, at == 1);
        draw32_words(84, 290, 20, GREY, 0, "Wants to play");
        draw32_words(330, 291, 24, WHITE, 0, wanted[wants]);
        if (at == 1) draw32_words(876, 291, 20, LEAF, 2, "<   >");
        item(2, 60, 336, 840, 58, at == 2);
        draw32_words(480, 372, 22, WHITE, 1, "Open the game to everybody");
        if (said) draw32_words(480, 440, 18, WARN, 1, said);
        foot("Type a name.   Left and right choose.   Enter goes on.   Esc goes back.",
             "Name: up and down change a letter, right adds one, left takes it away.   A goes on.   B goes back.");
        end();
    }
}

static int list_page(void) {                               // 1: the game to join is in `room`
    enum { ROWS = 6 };
    static Net32Game games[NET32_GAMES];
    int n = -1, at = 0, first = 0, ok = net32_list_open(start32_relay());
    uint64_t begun = plat_now_ns(), heard = begun;
    const char *said = NULL;
    char chosen[16] = "";                                  // the list changes under the player's hands
    for (;; rest()) {
        const Net32Game *news;
        int got = ok ? net32_list(&news) : -1;
        if (got >= 0) {
            memcpy(games, news, sizeof games);
            n = got, heard = plat_now_ns();
            for (int i = 0; i < n; i++) if (!strcmp(games[i].room, chosen)) at = i;
            if (at >= n) at = n ? n - 1 : 0;
        }
        int go = 0;
        for (Act a; (a = next_act()).what;) {
            if (quit || a.what == ESCAPE) { net32_list_close(); return 0; }
            said = NULL;
            if (a.what == UP && at) at--;
            if (a.what == DOWN && at + 1 < n) at++;
            if (a.what == CLICK) at = a.at;
            if (a.what == ENTER || a.what == CLICK) go = 1;
        }
        first = at < first ? at : at >= first + ROWS ? at - ROWS + 1 : first;
        snprintf(chosen, sizeof chosen, "%s", at < n ? games[at].room : "");
        if (go && at < n) {
            const Net32Game *g = &games[at];
            if (g->version[0] && own_version[0] && strcmp(g->version, own_version)) said = "Both players need the same version of Alph";
            else {
                snprintf(room, sizeof room, "%s", g->room);
                net32_list_close();
                return 1;
            }
        }
        if (!begin()) continue;
        draw32_head("Find a game");
        if (n > 0) {
            draw32_words(84, 132, 15, GREY, 0, "Player"), draw32_words(400, 132, 15, GREY, 0, "Wants to play"), draw32_words(660, 132, 15, GREY, 0, "Waiting for"), draw32_words(876, 132, 15, GREY, 2, "Version");
        }
        for (int i = first; i < n && i < first + ROWS; i++) {
            const Net32Game *g = &games[i];
            float y = 142 + 54 * (float)(i - first);
            int other = g->version[0] && own_version[0] && strcmp(g->version, own_version);
            uint32_t color = other ? GREY : WHITE;
            char t[24];
            item(i, 60, y, 840, 48, at == i);
            draw32_words(84, y + 31, 20, color, 0, g->name);
            draw32_words(400, y + 31, 18, color, 0, wanted[g->wants >= 0 && g->wants < WANTS_N ? g->wants : 0]);
            snprintf(t, sizeof t, g->minutes ? "%d min" : "less than a minute", g->minutes);
            draw32_words(660, y + 31, 18, GREY, 0, t);
            draw32_words(876, y + 31, 16, other ? WARN : GREY, 2, g->version);
        }
        const char *none = !ok ? "The relay was not found. Is this PC online?"
            : plat_now_ns() - heard > 8000000000ull ? "The relay does not answer"
            : n < 0 ? "Looking..." : !n ? "Nobody is waiting right now. Host for everybody, and others will find you here." : NULL;
        if (said) none = said;
        if (none) draw32_words(480, n > 0 ? 484 : 280, 18, said || !ok ? WARN : GREY, 1, none);
        if (n > ROWS && !none) {
            char t[40];
            snprintf(t, sizeof t, "%d of %d", at + 1, games[0].total);
            draw32_words(480, 484, 15, GREY, 1, t);
        }
        foot("Enter joins.   Esc goes back.   The list renews itself.", "A joins.   B goes back.   The list renews itself.");
        end();
    }
}

// ---- settings (options32.c)
static int key_of(SDL_Scancode s) {                        // KEY_ of input_map.h
    static const struct { uint16_t s; uint8_t key; } own[] = {{SDL_SCANCODE_0, KEY_0}, {SDL_SCANCODE_SPACE, KEY_SPACE}, {SDL_SCANCODE_TAB, KEY_TAB},
        {SDL_SCANCODE_LSHIFT, KEY_LSHIFT}, {SDL_SCANCODE_LCTRL, KEY_LCTRL}, {SDL_SCANCODE_UP, KEY_UP}, {SDL_SCANCODE_DOWN, KEY_DOWN},
        {SDL_SCANCODE_LEFT, KEY_LEFT}, {SDL_SCANCODE_RIGHT, KEY_RIGHT}, {SDL_SCANCODE_RETURN, KEY_ENTER}, {SDL_SCANCODE_KP_ENTER, KEY_ENTER},
        {SDL_SCANCODE_BACKSPACE, KEY_BACKSPACE}, {SDL_SCANCODE_RSHIFT, KEY_RSHIFT}, {SDL_SCANCODE_RCTRL, KEY_RCTRL}, {SDL_SCANCODE_LALT, KEY_LALT},
        {SDL_SCANCODE_CAPSLOCK, KEY_CAPSLOCK}, {SDL_SCANCODE_INSERT, KEY_INSERT}, {SDL_SCANCODE_DELETE, KEY_DELETE}, {SDL_SCANCODE_HOME, KEY_HOME},
        {SDL_SCANCODE_END, KEY_END}, {SDL_SCANCODE_PAGEUP, KEY_PAGEUP}, {SDL_SCANCODE_PAGEDOWN, KEY_PAGEDOWN}, {SDL_SCANCODE_F9, KEY_F9},
        {SDL_SCANCODE_F12, KEY_F12}, {SDL_SCANCODE_KP_0, KEY_NUM0}, {SDL_SCANCODE_KP_PLUS, KEY_NUM_ADD}, {SDL_SCANCODE_KP_MINUS, KEY_NUM_SUB},
        {SDL_SCANCODE_KP_MULTIPLY, KEY_NUM_MUL}, {SDL_SCANCODE_KP_DIVIDE, KEY_NUM_DIV}, {SDL_SCANCODE_KP_PERIOD, KEY_NUM_DECIMAL},
        {SDL_SCANCODE_MINUS, KEY_MINUS}, {SDL_SCANCODE_EQUALS, KEY_EQUALS}, {SDL_SCANCODE_LEFTBRACKET, KEY_LBRACKET},
        {SDL_SCANCODE_RIGHTBRACKET, KEY_RBRACKET}, {SDL_SCANCODE_SEMICOLON, KEY_SEMICOLON}, {SDL_SCANCODE_APOSTROPHE, KEY_APOSTROPHE},
        {SDL_SCANCODE_COMMA, KEY_COMMA}, {SDL_SCANCODE_PERIOD, KEY_PERIOD}, {SDL_SCANCODE_SLASH, KEY_SLASH}, {SDL_SCANCODE_BACKSLASH, KEY_BACKSLASH},
        {SDL_SCANCODE_GRAVE, KEY_GRAVE}};
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z) return KEY_A + (int)(s - SDL_SCANCODE_A);
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_9) return KEY_1 + (int)(s - SDL_SCANCODE_1);
    if (s >= SDL_SCANCODE_KP_1 && s <= SDL_SCANCODE_KP_9) return KEY_NUM1 + (int)(s - SDL_SCANCODE_KP_1);
    if (s >= SDL_SCANCODE_F2 && s <= SDL_SCANCODE_F7) return KEY_F2 + (int)(s - SDL_SCANCODE_F2);
    for (size_t i = 0; i < sizeof own / sizeof *own; i++) if (own[i].s == s) return own[i].key;
    return KEY_NONE;
}
static void capture(void) {                                // the press the page waits for
    static const uint8_t pads[] = {[SDL_GAMEPAD_BUTTON_SOUTH] = PAD_SOUTH, [SDL_GAMEPAD_BUTTON_EAST] = PAD_EAST, [SDL_GAMEPAD_BUTTON_WEST] = PAD_WEST,
        [SDL_GAMEPAD_BUTTON_NORTH] = PAD_NORTH, [SDL_GAMEPAD_BUTTON_LEFT_STICK] = PAD_LSTICK, [SDL_GAMEPAD_BUTTON_RIGHT_STICK] = PAD_RSTICK,
        [SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = PAD_L, [SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER] = PAD_R, [SDL_GAMEPAD_BUTTON_START] = PAD_START,
        [SDL_GAMEPAD_BUTTON_BACK] = PAD_BACK, [SDL_GAMEPAD_BUTTON_DPAD_LEFT] = PAD_DPAD_LEFT, [SDL_GAMEPAD_BUTTON_DPAD_UP] = PAD_DPAD_UP,
        [SDL_GAMEPAD_BUTTON_DPAD_RIGHT] = PAD_DPAD_RIGHT, [SDL_GAMEPAD_BUTTON_DPAD_DOWN] = PAD_DPAD_DOWN,
        [SDL_GAMEPAD_BUTTON_LEFT_PADDLE1] = PAD_LPADDLE1, [SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1] = PAD_RPADDLE1,
        [SDL_GAMEPAD_BUTTON_LEFT_PADDLE2] = PAD_LPADDLE2, [SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2] = PAD_RPADDLE2, [SDL_GAMEPAD_BUTTON_TOUCHPAD] = PAD_TOUCHPAD};
    int want = options32_waiting();
    for (SDL_Event e; options32_waiting() && SDL_PollEvent(&e);) {
        int key = 0, pad = 0;
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) { quit = 1; options32_got(0, 0); return; }
        if (e.type == SDL_EVENT_GAMEPAD_ADDED) SDL_OpenGamepad(e.gdevice.which);
        if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
            if (e.key.scancode == SDL_SCANCODE_ESCAPE) { options32_got(0, 0); return; }
            key = key_of(e.key.scancode);
        }
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN && e.button.button >= 1 && e.button.button <= 5)
            key = (const int[]){KEY_MOUSE_L, KEY_MOUSE_M, KEY_MOUSE_R, KEY_MOUSE_X1, KEY_MOUSE_X2}[e.button.button - 1];
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) held = NONE;
        if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && e.gbutton.button < sizeof pads) pad = pads[e.gbutton.button], held = NONE;
        if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && abs(e.gaxis.value) > 22000) {
            int more = e.gaxis.value > 0;
            switch (e.gaxis.axis) {
            case SDL_GAMEPAD_AXIS_LEFTX: pad = more ? PAD_LS_RIGHT : PAD_LS_LEFT; break;
            case SDL_GAMEPAD_AXIS_LEFTY: pad = more ? PAD_LS_DOWN : PAD_LS_UP; break;
            case SDL_GAMEPAD_AXIS_RIGHTX: pad = more ? PAD_RS_RIGHT : PAD_RS_LEFT; break;
            case SDL_GAMEPAD_AXIS_RIGHTY: pad = more ? PAD_RS_DOWN : PAD_RS_UP; break;
            case SDL_GAMEPAD_AXIS_LEFT_TRIGGER: pad = PAD_ZL; break;
            case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: pad = PAD_ZR; break;
            }
            // a stick stays where the page would take it for a step: as if it was held already
            if (want == 2 && e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) held = more ? RIGHT : LEFT, again = UINT64_MAX;
            if (want == 2 && e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) held = more ? DOWN : UP, again = UINT64_MAX;
        }
        if (want == 1 ? key : pad) options32_got(key, pad);
    }
}
static int pad_kind(void) {
    int n = 0, kind = PAD_KIND_NONE;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    if (n) switch (SDL_GetGamepadTypeForID(ids[0])) {
    case SDL_GAMEPAD_TYPE_PS3: case SDL_GAMEPAD_TYPE_PS4: case SDL_GAMEPAD_TYPE_PS5: kind = PAD_KIND_PLAYSTATION; break;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: kind = PAD_KIND_NINTENDO; break;
    default: kind = PAD_KIND_XBOX;
    }
    SDL_free(ids);
    return kind;
}
static void settings_page(void) {
    static const uint8_t acts[] = {[UP] = OPT_UP, [DOWN] = OPT_DOWN, [LEFT] = OPT_LEFT, [RIGHT] = OPT_RIGHT, [ENTER] = OPT_ENTER, [ESCAPE] = OPT_BACK,
                                   [ERASE] = OPT_ERASE, [PREV] = OPT_PREV, [NEXT] = OPT_NEXT, [WHEEL_UP] = OPT_UP, [WHEEL_DOWN] = OPT_DOWN};
    int full = cfg_bool("TOTK_FULLSCREEN");
    options32_open(0);
    in_options = 1;
    for (int on = 1; on && !quit; rest()) {
        if (options32_waiting()) capture();
        else for (Act a; on && !options32_waiting() && (a = next_act()).what;) {
            if (a.what == CHAR) a.what = a.c == 'q' || a.c == 'Q' ? PREV : a.c == 'e' || a.c == 'E' ? NEXT : NONE;
            on = !quit && (a.what == CLICK ? options32_click(mouse_x, mouse_y) : options32_act(acts[a.what]));
        }
        if (cfg_bool("TOTK_FULLSCREEN") != full) full = !full, SDL_SetWindowFullscreen(win, full);
        options32_tick();
        if (!on || !begin()) continue;
        options32_hover(mouse_x, mouse_y);
        options32_draw(by_pad, pad_kind());
        end();
    }
    in_options = 0;
    options32_save();
}

// ---- while net32.c makes the session
static int hosting;
static int ticked(int state) {
    static uint64_t drawn;
    static int copied;
    for (Act a; (a = next_act()).what;)
        if (quit || a.what == ESCAPE || (a.what == CLICK && a.at == 9)) return 1;
    uint64_t now = plat_now_ms();
    if (now - drawn < 30 || !begin()) return 0;
    drawn = now;
    char dots[4] = "...", line[80];
    dots[now / 400 % 4] = 0;
    if (state == NET32_OPEN && !public_game && hosting) {
        if (!copied) SDL_SetClipboardText(start32_code_show(room)), copied = 1;
        draw32_head("Waiting for your friend");
        draw32_words(480, 190, 20, GREY, 1, "Give them this code:");
        draw32_box(270, 215, 420, 130, 14, PANEL);
        draw32_words(480, 305, 76, WHITE, 1, start32_code_show(room));
        draw32_words(480, 385, 17, GREY, 1, "It is on the clipboard. Your friend chooses \"Join with a code\". The game starts when they are here.");
    } else if (state == NET32_OPEN) {
        draw32_head("Waiting for another player");
        draw32_words(480, 230, 34, WHITE, 1, name);
        snprintf(line, sizeof line, "is listed. Wants to play: %s", wanted[wants]);
        draw32_words(480, 270, 20, GREY, 1, line);
        draw32_words(480, 340, 17, GREY, 1, "The game starts when somebody joins.");
    } else {
        copied = 0;
        draw32_head(hosting ? "Hosting" : "Joining");
        snprintf(line, sizeof line, "%s%s", state == NET32_LOADING ? "Getting the host's save" : hosting ? "Reaching the relay" : "Reaching the host", dots);
        draw32_words(480, 270, 24, WHITE, 1, line);
    }
    item(9, 400, 420, 160, 48, 0);
    draw32_words(480, 451, 19, WHITE, 1, "Cancel");
    foot("Esc gives up.", "B gives up.");
    end();
    return 0;
}

int start32(Net32Options *o, const char *version, const char *said) {
    if (!open_window()) {
        rt32_log("start screen: %s", SDL_GetError());
        return 1;
    }
    snprintf(own_version, sizeof own_version, "%s", version ? version : "");
    for (;; said = NULL) {
        int what = quit ? -1 : menu(said), ready = 0;
        if (what < 0) return 0;
        *o = (Net32Options){0};
        if (!what) return 1;
        if (what == 5) { settings_page(); continue; }
        hosting = what == 1 || what == 4, public_game = what == 4;
        if (hosting) start32_code(room);
        ready = what == 1 ? 1 : what == 2 ? join_page() : what == 3 ? list_page() : host_page();
        if (!ready) continue;
        *o = (Net32Options){.host = hosting, .relay = start32_relay(), .room = room, .tick = ticked,
                            .name = public_game ? name : NULL, .version = own_version, .wants = wants};
        return 1;
    }
}

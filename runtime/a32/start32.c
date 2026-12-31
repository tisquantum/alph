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
#include "platform/platform.h"
#define CPU32_STATE_ONLY
#include "services32.h"
#include "start32.h"
#include "text32.h"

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
enum { BACK = 0x10213a, PANEL = 0x183a5c, CHOSEN = 0x25557f, UNDER = 0x1d4468, LEAF = 0x80d060, WHITE = 0xf4f7fa, GREY = 0x9fb4c8, WARN = 0xffb870 };
enum { W = 960, H = 540 };                                 // the units it is laid out in
static SDL_Window *win;
static SDL_Surface *to;
static float unit, left, top;
static int quit, video;

static void blend(int x, int y, uint32_t color, int a) {   // a: 0 to 255
    uint32_t *p = (uint32_t *)((uint8_t *)to->pixels + y * to->pitch) + x, was = *p, out = 0;
    for (int s = 0; s < 24; s += 8) {
        int from = was >> s & 255, want = color >> s & 255;
        out |= (uint32_t)(from + (want - from) * a / 255) << s;
    }
    *p = out;
}
static void box(float x, float y, float w, float h, float round, uint32_t color) {
    x = left + x * unit, y = top + y * unit, w *= unit, h *= unit, round *= unit;
    for (int j = (int)y; j < (int)(y + h + 1); j++)
        for (int i = (int)x; i < (int)(x + w + 1); i++) {
            if (i < 0 || j < 0 || i >= to->w || j >= to->h) continue;
            float dx = fabsf((float)i + .5f - x - w / 2) - w / 2 + round, dy = fabsf((float)j + .5f - y - h / 2) - h / 2 + round;
            float d = hypotf(dx > 0 ? dx : 0, dy > 0 ? dy : 0) + fminf(fmaxf(dx, dy), 0) - round;
            if (d < .5f) blend(i, j, color, d < -.5f ? 255 : (int)(255 * (.5f - d)));
        }
}
static void words(float x, float y, float size, uint32_t color, int align, const char *s) {   // align: 0 from x on, 1 around it, 2 up to it
    size *= unit;
    float wide = text32_width(s, size);
    x = left + x * unit - wide * (float)align / 2, y = top + y * unit;
    int x0 = (int)x - 2, w = (int)wide + 6, h = (int)(size * 1.4f), y0 = (int)(y - size);
    uint8_t *cover = calloc((size_t)w * h + 1, 1);
    if (!cover) return;
    text32_draw(cover, w, h, s, x - (float)x0, y - (float)y0, size);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            if (cover[j * w + i] && x0 + i >= 0 && y0 + j >= 0 && x0 + i < to->w && y0 + j < to->h) blend(x0 + i, y0 + j, color, cover[j * w + i]);
    free(cover);
}

static int open_window(void) {
    if (win) return 1;
    if (!video && !(video = SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD))) return 0;
    const char *f = cfg_get("TOTK_FULLSCREEN");
    win = SDL_CreateWindow("Alph", W, H, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (f && atoi(f) ? SDL_WINDOW_FULLSCREEN : 0));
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
enum { NONE, UP, DOWN, LEFT, RIGHT, ENTER, ESCAPE, ERASE, PASTE, CHAR, CLICK };
typedef struct { int what, c, at; } Act;                   // c: the character; at: the item under the mouse
static struct { float x, y, w, h; int id; } spots[40];     // items of the picture on show, for the mouse
static int spot_n, hover = -1;
static int held, by_pad;
static uint64_t again;

static int spot_at(float x, float y) {
    float d = SDL_GetWindowPixelDensity(win);
    x = (x * d - left) / unit, y = (y * d - top) / unit;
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
            by_pad = 0, hover = -1;
            switch (e.key.key) {
            case SDLK_UP: a.what = UP; break;
            case SDLK_DOWN: case SDLK_TAB: a.what = DOWN; break;
            case SDLK_LEFT: a.what = LEFT; break;
            case SDLK_RIGHT: a.what = RIGHT; break;
            case SDLK_RETURN: case SDLK_KP_ENTER: if (!e.key.repeat) a.what = ENTER; break;
            case SDLK_ESCAPE: if (!e.key.repeat) a.what = ESCAPE; break;
            case SDLK_BACKSPACE: a.what = ERASE; break;
            case SDLK_V: if (e.key.mod & SDL_KMOD_CTRL) a.what = PASTE; break;
            }
            break;
        case SDL_EVENT_TEXT_INPUT:
            if ((unsigned char)e.text.text[0] < 128) a.what = CHAR, a.c = (unsigned char)e.text.text[0];
            break;
        case SDL_EVENT_MOUSE_MOTION: hover = spot_at(e.motion.x, e.motion.y); break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            by_pad = 0;
            if (e.button.button == SDL_BUTTON_LEFT && (a.at = spot_at(e.button.x, e.button.y)) >= 0) a.what = CLICK;
            break;
        case SDL_EVENT_GAMEPAD_ADDED: SDL_OpenGamepad(e.gdevice.which); break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: a.what = pad_act(&e.gbutton), by_pad = 1, hover = -1, again = plat_now_ns() + 400000000; break;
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
    unit = fminf((float)to->w / W, (float)to->h / H);
    left = ((float)to->w - W * unit) / 2, top = ((float)to->h - H * unit) / 2;
    SDL_FillSurfaceRect(to, NULL, BACK);
    spot_n = 0;
    return 1;
}
static void item(int id, float x, float y, float w, float h, int chosen) {
    box(x, y, w, h, 10, chosen ? CHOSEN : hover == id ? UNDER : PANEL);
    if (chosen) box(x, y + 8, 4, h - 16, 2, LEAF);
    if (spot_n < (int)(sizeof spots / sizeof *spots)) spots[spot_n].x = x, spots[spot_n].y = y, spots[spot_n].w = w, spots[spot_n].h = h, spots[spot_n++].id = id;
}
static void head(const char *title) {
    words(60, 78, 34, WHITE, 0, title);
    box(60, 94, 46, 4, 2, LEAF);
}
static void foot(const char *keys, const char *pad) { words(60, 508, 15, GREY, 0, by_pad ? pad : keys); }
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
        {"Host for everybody", "Your game is listed for other players, under a name you choose."}};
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
        words(60, 92, 52, WHITE, 0, "Alph");
        box(172, 52, 14, 14, 7, LEAF);
        for (int i = 0; i < N; i++) {
            float y = 126 + 62 * (float)i;
            item(i, 60, y, 840, 54, at == i);
            words(84, y + 35, 22, WHITE, 0, items[i].what);
            words(330, y + 34, 16, GREY, 0, items[i].more);
        }
        if (said) words(60, 468, 18, WARN, 0, said);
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
        head("Join with a code");
        words(60, 140, 18, GREY, 0, "Your friend sees the code after choosing \"Host for a friend\".");
        int n = (int)strlen(code.s);
        for (int i = 0; i < CODE; i++) {
            float x = 195 + 92 * (float)i + (i > 2 ? 24 : 0);
            box(x, 190, 80, 100, 10, i == n || (by_pad && i == n - 1) ? CHOSEN : PANEL);
            char c[2] = {i < n ? code.s[i] : 0};
            words(x + 40, 260, 56, WHITE, 1, c);
        }
        item(1, 380, 330, 200, 54, n == CODE);
        words(480, 365, 22, n == CODE ? WHITE : GREY, 1, "Join");
        if (said) words(480, 430, 18, WARN, 1, said);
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
        head("Host for everybody");
        words(60, 134, 17, GREY, 0, "Everybody who looks for a game sees this. The player who joins gets a copy of your save to play with you;");
        words(60, 156, 17, GREY, 0, "yours stays as it is on this PC. Neither of you sees the other's address.");
        item(0, 60, 186, 840, 58, at == 0);
        words(84, 222, 20, GREY, 0, "Name");
        char shown[20];
        snprintf(shown, sizeof shown, "%s%s", line.s, at == 0 && plat_now_ms() / 500 % 2 ? "|" : "");
        words(330, 223, 24, WHITE, 0, shown);
        item(1, 60, 254, 840, 58, at == 1);
        words(84, 290, 20, GREY, 0, "Wants to play");
        words(330, 291, 24, WHITE, 0, wanted[wants]);
        if (at == 1) words(876, 291, 20, LEAF, 2, "<   >");
        item(2, 60, 336, 840, 58, at == 2);
        words(480, 372, 22, WHITE, 1, "Open the game to everybody");
        if (said) words(480, 440, 18, WARN, 1, said);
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
        head("Find a game");
        if (n > 0) {
            words(84, 132, 15, GREY, 0, "Player"), words(400, 132, 15, GREY, 0, "Wants to play"), words(660, 132, 15, GREY, 0, "Waiting for"), words(876, 132, 15, GREY, 2, "Version");
        }
        for (int i = first; i < n && i < first + ROWS; i++) {
            const Net32Game *g = &games[i];
            float y = 142 + 54 * (float)(i - first);
            int other = g->version[0] && own_version[0] && strcmp(g->version, own_version);
            uint32_t color = other ? GREY : WHITE;
            char t[24];
            item(i, 60, y, 840, 48, at == i);
            words(84, y + 31, 20, color, 0, g->name);
            words(400, y + 31, 18, color, 0, wanted[g->wants >= 0 && g->wants < WANTS_N ? g->wants : 0]);
            snprintf(t, sizeof t, g->minutes ? "%d min" : "less than a minute", g->minutes);
            words(660, y + 31, 18, GREY, 0, t);
            words(876, y + 31, 16, other ? WARN : GREY, 2, g->version);
        }
        const char *none = !ok ? "The relay was not found. Is this PC online?"
            : plat_now_ns() - heard > 8000000000ull ? "The relay does not answer"
            : n < 0 ? "Looking..." : !n ? "Nobody is waiting right now. Host for everybody, and others will find you here." : NULL;
        if (said) none = said;
        if (none) words(480, n > 0 ? 484 : 280, 18, said || !ok ? WARN : GREY, 1, none);
        if (n > ROWS && !none) {
            char t[40];
            snprintf(t, sizeof t, "%d of %d", at + 1, games[0].total);
            words(480, 484, 15, GREY, 1, t);
        }
        foot("Enter joins.   Esc goes back.   The list renews itself.", "A joins.   B goes back.   The list renews itself.");
        end();
    }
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
        head("Waiting for your friend");
        words(480, 190, 20, GREY, 1, "Give them this code:");
        box(270, 215, 420, 130, 14, PANEL);
        words(480, 305, 76, WHITE, 1, start32_code_show(room));
        words(480, 385, 17, GREY, 1, "It is on the clipboard. Your friend chooses \"Join with a code\". The game starts when they are here.");
    } else if (state == NET32_OPEN) {
        head("Waiting for another player");
        words(480, 230, 34, WHITE, 1, name);
        snprintf(line, sizeof line, "is listed. Wants to play: %s", wanted[wants]);
        words(480, 270, 20, GREY, 1, line);
        words(480, 340, 17, GREY, 1, "The game starts when somebody joins.");
    } else {
        copied = 0;
        head(hosting ? "Hosting" : "Joining");
        snprintf(line, sizeof line, "%s%s", state == NET32_LOADING ? "Getting the host's save" : hosting ? "Reaching the relay" : "Reaching the host", dots);
        words(480, 270, 24, WHITE, 1, line);
    }
    item(9, 400, 420, 160, 48, 0);
    words(480, 451, 19, WHITE, 1, "Cancel");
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
        hosting = what == 1 || what == 4, public_game = what == 4;
        if (hosting) start32_code(room);
        ready = what == 1 ? 1 : what == 2 ? join_page() : what == 3 ? list_page() : host_page();
        if (!ready) continue;
        *o = (Net32Options){.host = hosting, .relay = start32_relay(), .room = room, .tick = ticked,
                            .name = public_game ? name : NULL, .version = own_version, .wants = wants};
        return 1;
    }
}

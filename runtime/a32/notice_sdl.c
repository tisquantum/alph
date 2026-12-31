// notice32.c for hosts without Win32: the line of text in an SDL window on the game's window, or one of its own while
// there is none. SDL's calls run on the window thread (gfx_window_sdl.c).
#ifndef _WIN32
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "platform/platform.h"
#include "services32.h"
#include "text32.h"

SDL_Window *gfx_window_sdl(void);                          // gfx_window_sdl.c
void gfx_window_sdl_run(void (*fn)(void *arg), void *arg);

static PlatMutex lock = PLAT_MUTEX_INIT;                   // the next three
static char text[256];
static uint64_t until;                                     // ms; 0: until the next call
static int started;
static SDL_Window *win, *over;                             // window thread; over: the game's window it was made for
static char drawn[sizeof text];

static void draw(const char *s, int w, int h) {
    SDL_Surface *to = SDL_GetWindowSurface(win);
    if (!to) return;
    w = to->w, h = to->h;
    uint8_t *cover = calloc((size_t)w * h, 1);
    SDL_Surface *from = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_XRGB8888);
    if (cover && from) {
        float size = (float)h * .4f;
        text32_draw(cover, w, h, s, ((float)w - text32_width(s, size)) / 2, (float)h * .64f, size);
        for (int y = 0; y < h; y++) {
            uint32_t *row = (uint32_t *)((uint8_t *)from->pixels + y * from->pitch);
            for (int x = 0; x < w; x++) row[x] = cover[y * w + x] * 0x010101u;
        }
        SDL_BlitSurface(from, NULL, to, NULL);
        SDL_UpdateWindowSurface(win);
    }
    SDL_DestroySurface(from);
    free(cover);
}

static void place(void *arg) {
    const char *s = arg;
    SDL_Window *game = gfx_window_sdl();
    if (win && (!s[0] || game != over)) SDL_DestroyWindow(win), win = NULL;
    if (!s[0]) return;
    int fresh = !win, w = 0, h = 0;
    if (!win) {
        SDL_Rect r = {0, 0, 1280, 720};
        if (game) SDL_GetWindowSize(game, &r.w, &r.h);
        else SDL_GetDisplayBounds(SDL_GetPrimaryDisplay(), &r);
        h = r.h / 20 > 28 ? r.h / 20 : 28;
        w = (int)text32_width(s, (float)h * .4f) + 2 * h;
        if (w > r.w) w = r.w;
        win = game ? SDL_CreatePopupWindow(game, (r.w - w) / 2, h, w, h, SDL_WINDOW_TOOLTIP)
                   : SDL_CreateWindow("Alph", w, h, SDL_WINDOW_BORDERLESS | SDL_WINDOW_ALWAYS_ON_TOP | SDL_WINDOW_NOT_FOCUSABLE);
        over = game;
    }
    if (!win) return;
    if (!fresh && !strcmp(drawn, s)) return;
    snprintf(drawn, sizeof drawn, "%s", s);
    draw(s, w, h);
}

static void run(void *arg) {
    (void)arg;
    char was[sizeof text] = "";
    SDL_Window *was_over = NULL;
    for (;; plat_sleep_ms(200)) {
        char s[sizeof text];
        plat_mutex_lock(&lock);
        snprintf(s, sizeof s, "%s", until && plat_now_ms() > until ? "" : text);
        plat_mutex_unlock(&lock);
        if (!strcmp(s, was) && gfx_window_sdl() == was_over) continue;
        if (!SDL_WasInit(SDL_INIT_VIDEO)) continue;        // --gpu null
        if (strcmp(s, was) && *s && *was) gfx_window_sdl_run(place, "");   // another text has another width
        gfx_window_sdl_run(place, s);
        memcpy(was, s, sizeof was), was_over = gfx_window_sdl();
    }
}

void notice32(const char *s, double seconds) {
    plat_mutex_lock(&lock);
    snprintf(text, sizeof text, "%s", s ? s : "");
    until = s && seconds > 0 ? plat_now_ms() + (uint64_t)(seconds * 1000) : 0;
    int start = s && !started;
    if (start) started = 1;
    plat_mutex_unlock(&lock);
    if (start) plat_thread_spawn(run, NULL, "notice", 0);
}
void notice32_fatal(const char *s) {
    notice32(s, 0);
    plat_sleep_ms(6000);
    rt32_fatal("%s", s);
}
#else
typedef int notice_sdl_unused;
#endif

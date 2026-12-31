// What Alph shows over the running game: the settings page (options32.c) and the frames a second. It answers the calls
// that runtime/ui/menu.h describes for the menu of the TotK port, whose place it takes.
//
// F1 or Esc, or Minus and Plus of the controller together, open the page; F1, Esc or B close it. Meanwhile the game gets
// no input (input_menu, runtime/input.c) and goes on, online too, where the other player's machine sees a player who does
// nothing. F10 switches the frames a second.
//
// Both are whole boxes drawn by the processor and copied onto the picture that is about to be shown, so they need no
// shader. The window's thread passes on keys and the mouse; all else runs where the picture is shown, under its lock.
#ifdef _WIN32
#include <windows.h>
#include <windowsx.h>
#else
#include <SDL3/SDL.h>
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>
#include "vk_mem_alloc.h"

#include "cfg.h"
#include "draw32.h"
#include "gfx.h"
#include "input.h"
#include "input_map.h"
#include "options32.h"
#include "platform/platform.h"
#include "text32.h"
#include "ui/menu.h"
#include "vk.h"
#ifndef _WIN32
#include "input_sdl.h"
#endif

// ---- from other threads
enum { ACT, CLICK, HOVER, WHEEL };
typedef struct { int what, act; float x, y; } Event;
static PlatMutex lock = PLAT_MUTEX_INIT;                   // the next two
static Event queue[64];
static int queued;
static volatile int32_t is_open;

static void push(Event e) {
    plat_mutex_lock(&lock);
    if (e.what == HOVER && queued && queue[queued - 1].what == HOVER) queue[queued - 1] = e;
    else if (queued < 64) queue[queued++] = e;
    plat_mutex_unlock(&lock);
}
int menu_is_open(void) { return __atomic_load_n(&is_open, __ATOMIC_ACQUIRE); }
void menu_toggle(void) {
    int now = !plat_cas32(&is_open, 0, 0);
    plat_xchg32(&is_open, now);
    input_menu(now);
}
void menu_perf_cycle(void) {
    const char *is = cfg_value("TOTK_PERF_OVERLAY");
    cfg_set("TOTK_PERF_OVERLAY", !strcmp(is, "off") ? "fps" : !strcmp(is, "fps") ? "full" : "off");
}

#ifdef _WIN32
static int act_of(WPARAM key) {
    switch (key) {
    case VK_UP: return OPT_UP;
    case VK_DOWN: return OPT_DOWN;
    case VK_LEFT: return OPT_LEFT;
    case VK_RIGHT: return OPT_RIGHT;
    case VK_RETURN: case VK_SPACE: return OPT_ENTER;
    case VK_ESCAPE: return OPT_BACK;
    case VK_DELETE: case VK_BACK: return OPT_ERASE;
    case 'Q': case VK_PRIOR: return OPT_PREV;
    case 'E': case VK_NEXT: case VK_TAB: return OPT_NEXT;
    default: return OPT_NONE;
    }
}
int menu_window_msg(HWND h, UINT m, WPARAM w, LPARAM l, LRESULT *r) {
    (void)h;
    int again = (l >> 30 & 1) != 0, open = menu_is_open(), act;
    switch (m) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (w == VK_F1 || (w == VK_ESCAPE && !open)) {
            if (!again) menu_toggle();
            *r = 0;
            return 1;
        }
        if (w == VK_F10) {                                 // which would open the window's menu
            if (!again) menu_perf_cycle();
            *r = 0;
            return 1;
        }
        if (!open || !(act = act_of(w)) || (again && act > OPT_RIGHT)) return 0;
        push((Event){ACT, act});
        return 0;
    case WM_MOUSEMOVE: case WM_LBUTTONDOWN:
        if (open) push((Event){m == WM_MOUSEMOVE ? HOVER : CLICK, 0, (float)GET_X_LPARAM(l), (float)GET_Y_LPARAM(l)});
        return 0;
    case WM_MOUSEWHEEL:
        if (open) push((Event){WHEEL, 0, 0, (float)GET_WHEEL_DELTA_WPARAM(w) / WHEEL_DELTA});
        return 0;
    }
    return 0;
}
#else
static int act_of(SDL_Scancode key) {
    switch (key) {
    case SDL_SCANCODE_UP: return OPT_UP;
    case SDL_SCANCODE_DOWN: return OPT_DOWN;
    case SDL_SCANCODE_LEFT: return OPT_LEFT;
    case SDL_SCANCODE_RIGHT: return OPT_RIGHT;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE: return OPT_ENTER;
    case SDL_SCANCODE_ESCAPE: return OPT_BACK;
    case SDL_SCANCODE_DELETE: case SDL_SCANCODE_BACKSPACE: return OPT_ERASE;
    case SDL_SCANCODE_Q: case SDL_SCANCODE_PAGEUP: return OPT_PREV;
    case SDL_SCANCODE_E: case SDL_SCANCODE_PAGEDOWN: case SDL_SCANCODE_TAB: return OPT_NEXT;
    default: return OPT_NONE;
    }
}
void menu_sdl_event(const SDL_Event *e) {
    float d = (float)gfx_window_sdl_density();
    int open = menu_is_open(), act;
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
        if (e->key.scancode == SDL_SCANCODE_F1 || (e->key.scancode == SDL_SCANCODE_ESCAPE && !open)) {
            if (!e->key.repeat) menu_toggle();
        } else if (e->key.scancode == SDL_SCANCODE_F10) {
            if (!e->key.repeat) menu_perf_cycle();
        } else if (open && (act = act_of(e->key.scancode)) && (!e->key.repeat || act <= OPT_RIGHT)) push((Event){ACT, act});
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (open) push((Event){HOVER, 0, e->motion.x * d, e->motion.y * d});
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        if (open && e->button.button == SDL_BUTTON_LEFT) push((Event){CLICK, 0, e->button.x * d, e->button.y * d});
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (open) push((Event){WHEEL, 0, 0, e->wheel.y});
        break;
    }
}
#endif

// ---- a box on the picture. The graphics card reads it out of one of three buffers, and a new content goes into one that no
// frame on its way still uses.
enum { BUFFERS = 3, AWAY = 6 };                            // AWAY: more frames than can be on their way (FRAMES, gfx_present.c)
typedef struct {
    uint32_t *pixels;
    int x, y, w, h, fresh, shown;                          // fresh: `pixels` is newer than what the buffers hold
    struct { VkBuffer buffer; VmaAllocation memory; void *at; size_t size; uint64_t used; } b[BUFFERS];
    int now;                                               // the buffer with the newest content, w and h below
    int buffer_w, buffer_h;
} Box;
static Box panel = {.now = -1}, badge = {.now = -1};
static uint64_t frame = AWAY;

static int box_size(Box *b, int w, int h) {                // 1: as large already
    if (b->pixels && b->w == w && b->h == h) return 1;
    free(b->pixels);
    b->pixels = malloc((size_t)w * (size_t)h * 4);
    b->w = w, b->h = h, b->fresh = 0;
    return 0;
}
static void box_send(Box *b, int rgba) {
    VkCtx *c = vk_ctx();
    size_t size = (size_t)b->w * (size_t)b->h * 4;
    for (int i = 0; b->fresh && i < BUFFERS; i++) {
        if (b->b[i].buffer && b->b[i].used + AWAY > frame) continue;
        if (b->b[i].size < size) {
            if (b->b[i].buffer) vmaDestroyBuffer(c->vma, b->b[i].buffer, b->b[i].memory);
            b->b[i].buffer = VK_NULL_HANDLE, b->b[i].size = 0;
            if (b->now == i) b->now = -1;
            VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
            VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST, .requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                          .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
            VmaAllocationInfo info;
            if (vmaCreateBuffer(c->vma, &bi, &ai, &b->b[i].buffer, &b->b[i].memory, &info) != VK_SUCCESS) { b->b[i].buffer = VK_NULL_HANDLE; return; }
            b->b[i].at = info.pMappedData, b->b[i].size = size;
        }
        uint32_t *to = b->b[i].at;
        size_t n = size / 4;
        if (rgba) for (size_t p = 0; p < n; p++) { uint32_t v = b->pixels[p]; to[p] = 0xff000000 | (v & 0xff00) | (v >> 16 & 0xff) | (v & 0xff) << 16; }
        else for (size_t p = 0; p < n; p++) to[p] = 0xff000000 | b->pixels[p];
        b->now = i, b->fresh = 0, b->buffer_w = b->w, b->buffer_h = b->h;
    }
}
static void box_copy(Box *b, VkCommandBuffer cb, VkImage to) {
    if (!b->shown || b->now < 0 || b->buffer_w != b->w || b->buffer_h != b->h) return;
    b->b[b->now].used = frame;
    VkBufferImageCopy r = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageOffset = {b->x, b->y, 0},
                           .imageExtent = {(uint32_t)b->w, (uint32_t)b->h, 1}};
    vkCmdCopyBufferToImage(cb, b->b[b->now].buffer, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
}
void overlay32_copy(VkCommandBuffer cb, VkImage to) { box_copy(&panel, cb, to), box_copy(&badge, cb, to); }
void menu_overlay_draw(VkCommandBuffer cb) { (void)cb; }
void menu_vk_release(void) {
    VkCtx *c = vk_ctx();
    for (int i = 0; i < 2 * BUFFERS; i++) {
        Box *b = i < BUFFERS ? &panel : &badge;
        if (b->b[i % BUFFERS].buffer) vmaDestroyBuffer(c->vma, b->b[i % BUFFERS].buffer, b->b[i % BUFFERS].memory);
        b->b[i % BUFFERS].buffer = VK_NULL_HANDLE, b->b[i % BUFFERS].size = 0, b->now = -1;
    }
}

// ---- the page
static void page_frame(const MenuTarget *t) {
    static int was_open, by_pad, held, draw;
    static uint64_t again, quiet;
    uint64_t now = plat_now_ns();
    int open = menu_is_open(), left = 0;
    Event e[64];
    plat_mutex_lock(&lock);
    int n = queued;
    memcpy(e, queue, sizeof *e * (size_t)n), queued = 0;
    plat_mutex_unlock(&lock);
    if (open != was_open) {
        if (open) options32_open(1), held = -1, draw = 1, n = 0, by_pad = -1;
        else options32_save();
        was_open = open;
    }
    panel.shown = open;
    if (!open) return;

    uint64_t pad;
    int32_t x, y;
    int there = input_pad_read(&pad, &x, &y), down = 0;
    if (there) {                                           // the controller's one thing at a time, which repeats while held
        static const struct { uint8_t bit, act; } acts[] = {{B_UP, OPT_UP}, {B_DOWN, OPT_DOWN}, {B_LEFT, OPT_LEFT}, {B_RIGHT, OPT_RIGHT},
            {B_A, OPT_ENTER}, {B_B, OPT_BACK}, {B_X, OPT_ERASE}, {B_L, OPT_PREV}, {B_R, OPT_NEXT}, {B_ZL, OPT_PREV}, {B_ZR, OPT_NEXT}};
        for (size_t i = 0; i < sizeof acts / sizeof *acts && !down; i++) if (pad >> acts[i].bit & 1) down = acts[i].act;
        if (!down && (abs(x) > 20000 || abs(y) > 20000)) down = abs(y) > abs(x) ? y > 0 ? OPT_UP : OPT_DOWN : x < 0 ? OPT_LEFT : OPT_RIGHT;
    }
    if (by_pad < 0) by_pad = there && pad;                 // Minus and Plus are still held
    int fresh = down != held && held >= 0;                 // held < 0: what opened the page has to be let go first
    if (held < 0 ? !down : fresh) held = down, again = now + 400000000;

    if (options32_waiting()) {
        static int asked;
        int id = 0, got = input_capture(asked != 1, &id), want = options32_waiting();
        asked = 1;
        if (got == INPUT_CAPTURE_KEY && want == 1) options32_got(id, 0);
        else if (got == INPUT_CAPTURE_PAD && want == 2) options32_got(0, id);
        else if (got == INPUT_CAPTURE_CANCEL) options32_got(0, 0);
        if (!options32_waiting()) asked = 0;
        quiet = now + 300000000;                           // the window tells of the same press, maybe later
        draw |= !options32_waiting();
    } else if (now > quiet) {
        if (down && (fresh || (now > again && down <= OPT_RIGHT))) {
            if (!fresh) again = now + 110000000;
            by_pad = 1, draw = 1;
            options32_hover(-1, -1);
            left |= !options32_act(down);
        }
        for (int i = 0; i < n && !left && !options32_waiting(); i++) {
            float ux = ((float)e[i].x - (float)panel.x) * W / (float)panel.w, uy = ((float)e[i].y - (float)panel.y) * H / (float)panel.h;
            draw = 1;
            if (e[i].what != HOVER) by_pad = 0;
            if (e[i].what == ACT) options32_hover(-1, -1), left |= !options32_act(e[i].act);
            else if (e[i].what == HOVER) options32_hover(ux, uy);
            else if (e[i].what == CLICK) left |= !options32_click(ux, uy);
            else options32_act(e[i].y > 0 ? OPT_UP : OPT_DOWN);
        }
    }
    if (left) {
        menu_toggle();
        return;
    }
    // nine tenths of the window, in the shape of the page
    float most = fminf((float)t->width / W, (float)t->height / H) * .9f;
    if (most > 2.6667f) most = 2.6667f;                    // 2560x1440
    int w = (int)(W * most), h = (int)(H * most);
    if (w < 16 || h < 16) { panel.shown = 0; return; }
    draw |= !box_size(&panel, w, h);
    panel.x = ((int)t->width - w) / 2, panel.y = ((int)t->height - h) / 2;
    draw |= options32_tick();
    if (!draw || !panel.pixels) return;
    draw = 0;
    draw32_to(panel.pixels, w, h, w * 4);
    options32_draw(by_pad, input_pad_kind_now(NULL, 0));
    panel.fresh = 1;
}

// ---- the frames a second, counted over half a second, with the mean and the longest time of a frame
static void badge_frame(const MenuTarget *t) {
    static uint64_t last, since;
    static double longest;
    static int count, mode = -1, drawn_mode;
    static unsigned seen;
    static char text[64] = "...";
    uint64_t now = plat_now_ns();
    int draw = 0;
    if (mode < 0 || seen != cfg_version()) {
        seen = cfg_version();
        const char *v = cfg_value("TOTK_PERF_OVERLAY");
        mode = !strcmp(v, "full") ? 2 : !strcmp(v, "fps") ? 1 : 0;
    }
    if (last) longest = fmax(longest, (double)(now - last) / 1e6);
    last = now;
    if (!since) since = now;
    else count++;
    if (now - since >= 500000000 && count) {
        double s = (double)(now - since) / 1e9;
        if (mode == 2) snprintf(text, sizeof text, "%.0f fps   %.1f ms   longest %.1f", count / s, s * 1000 / count, longest);
        else snprintf(text, sizeof text, "%.0f fps", count / s);
        since = now, count = 0, longest = 0, draw = 1;
    }
    badge.shown = mode > 0;
    if (!badge.shown) return;
    float size = fmaxf(14, (float)t->height / 45);
    int w = (int)(text32_width(mode == 2 ? "000 fps   00.0 ms   longest 000.0" : "000 fps", size) + size), h = (int)(size * 1.5f);
    if (w + 2 * h > (int)t->width || 3 * h > (int)t->height) { badge.shown = 0; return; }
    if (mode != drawn_mode) draw = 1, drawn_mode = mode;
    draw |= !box_size(&badge, w, h);
    badge.x = (int)t->width - w - h / 3, badge.y = h / 3;
    uint8_t *cover = draw && badge.pixels ? calloc((size_t)w * (size_t)h, 1) : NULL;
    if (!cover) return;
    text32_draw(cover, w, h, text, ((float)w - text32_width(text, size)) / 2, size * 1.1f, size);
    for (int i = 0; i < w * h; i++) {
        uint32_t p = 0;
        for (int s = 0; s < 24; s += 8) {
            int from = BACK >> s & 255, to = WHITE >> s & 255;
            p |= (uint32_t)(from + (to - from) * cover[i] / 255) << s;
        }
        badge.pixels[i] = p;
    }
    free(cover);
    badge.fresh = 1;
}

int menu_overlay_frame(uint64_t f, const MenuTarget *t, const char **shot) {
    static int started;
    static uint64_t save_at;
    static unsigned seen;
    (void)f;
    *shot = NULL;
    frame++;
    if (!started) started = 1, options32_open(1), seen = cfg_version();
    if (seen != cfg_version()) seen = cfg_version(), save_at = plat_now_ns() + 1000000000;
    if (save_at && !menu_is_open() && plat_now_ns() > save_at) save_at = 0, cfg_save();   // F10; the page saves its own
    page_frame(t);
    badge_frame(t);
    int rgba = t->format == VK_FORMAT_R8G8B8A8_UNORM || t->format == VK_FORMAT_R8G8B8A8_SRGB;
    if (panel.shown) box_send(&panel, rgba);
    if (badge.shown) box_send(&badge, rgba);
    return panel.shown || badge.shown;
}

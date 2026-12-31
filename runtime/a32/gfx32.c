// The services the 64-bit runtime's graphics layer (runtime/gfx_*.c, vk_*.c, nvn_api_*.c) expects from its host, for the
// 32-bit runtime: logging, the virtual core hand-over, write tracking of the guest heap, and calls into parts this
// program does not have (the menu, frame generation, the performance overlay), which answer "off".
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "cfg.h"
#include "gfx.h"
#include "gameplay_tweaks.h"
#include "host.h"
#include "input.h"
#include "nvn_api.h"
#include "loadwin.h"
#include "platform/platform.h"
#include "sha256.h"
#include "ui/menu.h"
#include "vk_fg.h"
#include "vk_fsr3.h"
#include "vk.h"

#include "gfx32.h"

// ---- logging
unsigned rt_trace;
static void line(const char *fmt, va_list ap) {
    char b[4096];
    vsnprintf(b, sizeof b, fmt, ap);
    size_t n = strlen(b);
    while (n && b[n - 1] == '\n') b[--n] = 0;
    rt32_log("%s", b);
}
void rt_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); line(fmt, ap); va_end(ap); }
void rt_logf(const char *fmt, ...) { va_list ap; va_start(ap, fmt); line(fmt, ap); va_end(ap); }
void rt_log_raw(const char *p, size_t n) { fwrite(p, 1, n, stderr); }
void rt_fatal(const char *fmt, ...) {
    char b[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    rt32_fatal("%s", b);
}

// ---- settings
const int rt_game_version = 0;         // none of the game builds the 64-bit runtime has special cases for
static RtConfig config;
const RtConfig *rt_config(void) { return &config; }
int rt_ab(void) { return 0; }
int rt_kwork(void) { return 0; }
int rt_knob(const char *name, const char *def) {
    char key[64];
    snprintf(key, sizeof key, "TOTK_%s", name);
    const char *e = cfg_get(key);
    if (!e || !*e) e = def;
    return strcmp(e, "0") != 0;
}

// ---- threads and time
static _Thread_local int away;         // nesting: only the outermost hand-over gives the core up
int kern_core_away(void) {
    if (!away++) kern32_away();
    return 1;
}
void kern_core_back(int *a) {
    if (*a && !--away) kern32_back();
    *a = 0;
}
uint64_t kern_now_ns(void) { return plat_now_ns(); }
uint64_t rt_ticks(void) { return rt32_counter(); }
void rt_sha256(const void *p, size_t n, uint8_t out[32]) { sha256(p, n, out); }
void kern_signal_system_event(uint64_t ev) { (void)ev; }   // the vsync event of nn::vi is devices32.c's

// ---- guest memory. The heap is reserved with write tracking (boot32.c), and the modules and stacks are not tracked.
static int tracked(uint64_t a, uint64_t n) { return a >= GFX32_HEAP && a + n <= GFX32_HEAP_END; }
uint64_t mem_written_pages_ex(uint64_t a, uint64_t n, uint64_t *pages, uint64_t max, int *complete) {
    if (complete) *complete = 1;
    if (!max || !n) return 0;
    if (tracked(a, n)) return plat_mem_written(a, n, pages, max, 1, complete);
    if (complete) *complete = 0;
    return UINT64_MAX;
}
uint64_t mem_written_peek(uint64_t a, uint64_t n, uint64_t *pages, uint64_t max) {
    if (!max || !n) return 0;
    return tracked(a, n) ? plat_mem_written(a, n, pages, max, 0, NULL) : UINT64_MAX;
}
int mem_freeze(uint64_t a) { (void)a; return 0; }
int mem_frozen(uint64_t a) { (void)a; return 0; }
void mem_thaw(uint64_t a, uint64_t n) { (void)a, (void)n; }
void mem_freeze_stats(uint64_t *a, uint64_t *b, uint64_t *c, uint64_t *d) { *a = *b = *c = *d = 0; }
int mem_heap_lazy(void) { return 0; }
void mem_heap_commit(uint64_t a, uint64_t n) { (void)a, (void)n; }
void mem_heap_lazy_stats(uint64_t *a, uint64_t *b, uint64_t *c, uint64_t *d) { *a = *b = *c = *d = 0; }
uint64_t mem_heap_uncommitted(void) { return 0; }

// ---- pictures: --shot FILE at frame --frames N, and with --every M one every M frames with its number before the
// suffix, --from L leaving out those before frame L
static const char *shot_path;
static uint64_t shot_frame, shot_every, shot_from;
void gfx32_shot(const char *path, uint64_t frame, uint64_t every, uint64_t from) {
    shot_path = path, shot_frame = frame, shot_every = every, shot_from = from;
}

static void save_picture(const tex_t *t, const char *path) {
    int f = t->d.format, bgra = f == NVN_FORMAT_BGRA8 || f == NVN_FORMAT_BGRA8_SRGB;
    uint32_t w = t->d.width, h = t->d.height;
    const int *shown = screen32_shown();                   // online: this player's view
    if (shown) w = (uint32_t)shown[2], h = (uint32_t)shown[3];
    if (!bgra && f != NVN_FORMAT_RGBA8 && f != NVN_FORMAT_RGBA8_SRGB) rt_fatal("--shot: NVN format %#x", f);
    uint8_t *px = malloc(4ull * w * h);
    if (!px) rt_fatal("--shot: out of memory");
    NVNcopyRegion r = {shown ? shown[0] : 0, shown ? shown[1] : 0, 0, (int)w, (int)h, 1};
    gfx_backend()->read_texels(t, NULL, &r, px, 4ull * w, 4ull * w * h);
    for (uint64_t i = 0; i < 4ull * w * h; i += 4) {
        if (bgra) { uint8_t b = px[i]; px[i] = px[i + 2]; px[i + 2] = b; }
        px[i + 3] = 255;
    }
    rt_write_png(path, px, w, h);
    free(px);
}

void rt_frame_presented(const tex_t *t, uint64_t n) {
    if (shot_path && shot_every && n >= shot_from && n % shot_every == 0) {
        const char *dot = strrchr(shot_path, '.');
        int stem = dot ? (int)(dot - shot_path) : (int)strlen(shot_path);
        char path[600];
        snprintf(path, sizeof path, "%.*s%05llu.png", stem, shot_path, (unsigned long long)n);
        save_picture(t, path);
    }
    if (!shot_frame || n != shot_frame) return;
    if (shot_path && !shot_every) save_picture(t, shot_path);
    GfxStats g = gfx_stats();
    rt_log("shot: frame %llu; NVN calls %llu, not implemented %llu, shader failures %llu, draws skipped %llu",
           (unsigned long long)n, (unsigned long long)g.nvn_calls, (unsigned long long)g.unimplemented,
           (unsigned long long)g.shader_failures, (unsigned long long)g.draws_skipped);
    vk_pipeline_save();
    rt_fatal("the frame limit of the run is reached");
}

// ---- frame pacing: the game's own present interval, or the rate asked for (frame32.c)
int frame_step_realtime(void) { return frame32_rate() > 0; }
uint64_t frame_step_cap_ns(void) { return frame32_rate() > 0 ? (uint64_t)(1e9 / frame32_rate()) : 0; }
double frame_step_limit_hz(void) { return frame32_rate(); }
double frame_step_now_s(void) { return 1.0 / 30; }
void frame_step_present(uint64_t t, int interval) { (void)t, (void)interval; }
int64_t frame_step_world_us(void) { return -1; }
uint64_t frame_step_ticks(void) { return gfx_counters.frames; }   // the times of an input script are frames shown

// ---- internal_resolution in alph.ini: the back end makes the picture's render targets so many times larger on each side.
// The game knows nothing of it, so two players online can differ in it.
void gfx32_picture(int w, int h) {
    int scale = cfg_int("TOTK_INTERNAL_RESOLUTION");
    scale = scale < 1 ? 1 : scale > 4 ? 4 : scale;
    vk_picture_scale = (struct VkPictureScale){(uint32_t)w, (uint32_t)h, (uint32_t)scale};
    vk_image_keep_mib = 512u * (uint32_t)scale;
    if (scale > 1) rt_log("screen: drawn at %dx%d, %d times the game's %dx%d", w * scale, h * scale, scale, w, h);
}

// ---- parts this program does not have
void movie_tick(Cpu *c) { (void)c; }
void res_present(Cpu *c) { (void)c; }
int res_dlss_dll(void) { return 0; }
float res_dlss_lod_bias(void) { return 0; }
int res_dlss_mode(const char *m) { (void)m; return 0; }
void res_dynres_live(void) {}
int res_ffx_dlls(void) { return 0; }
int res_xess_lib(void) { return 0; }
void res_fov_live(void) {}
uint32_t res_grass_cut_px(void) { return 0; }
void res_sizes(unsigned out[2], unsigned scene[2]) { out[0] = scene[0] = 1920; out[1] = scene[1] = 1080; }
int rt_patch_set(const char *n) { (void)n; return -1; }
void rt_patch_switch(int s, int on) { (void)s, (void)on; }
uint64_t rt_original(Cpu *c) { (void)c; rt_fatal("rt_original: no observers here"); }
uint64_t hostfn_register(const char *n, GuestFn f) { (void)n, (void)f; return 1; }
int flight_on;
void prof_write(void) {}
void playtime_save(void) {}
void fs_failed_summary(void) {}
void fs_save_flush(void) {}
void oe_push_message(uint32_t m) { (void)m; }
void oe_set_focus(int f) { (void)f; }
int probe_census_dir(char *d, size_t n) { (void)d, (void)n; return 0; }

void lw_begin(LwStage s) { (void)s; }
void lw_end(LwStage s) { (void)s; }
void lw_count(LwStage s, uint64_t t, uint64_t (*d)(void *), void *c) { (void)s, (void)t, (void)d, (void)c; }
void lw_count_end(LwStage s) { (void)s; }
void lw_game_window(void) {}

int menu_overlay_frame(uint64_t f, const MenuTarget *t, const char **shot) { (void)f, (void)t; *shot = NULL; return 0; }
void menu_overlay_draw(VkCommandBuffer cb) { (void)cb; }
void menu_vk_release(void) {}
int menu_ui_open(const char *l) { (void)l; return 0; }
int menu_is_open(void) { return 0; }
void menu_toggle(void) {}
void menu_perf_cycle(void) {}
#ifdef _WIN32
int menu_window_msg(HWND h, UINT m, WPARAM w, LPARAM l, LRESULT *r) { (void)h, (void)m, (void)w, (void)l, (void)r; return 0; }
#else
void menu_sdl_event(const union SDL_Event *e) { (void)e; }
int swkbd_sdl_event(const union SDL_Event *e) { (void)e; return 0; }
#endif
void prompts_hud_draw(int g, uint32_t w, uint32_t h, uint8_t *d) { (void)g, (void)w, (void)h, (void)d; }
int prompts_hud_match(uint32_t w, uint32_t h, const uint8_t *l) { (void)w, (void)h, (void)l; return -1; }
int prompts_live_active(void) { return 0; }
int romfs_shaped_prompts_ready(const char *f, unsigned w, unsigned h) { (void)f, (void)w, (void)h; return 0; }

// Of the shared keyboard, mouse and gamepad code (runtime/input.c): what it does for one game's screens and camera
float cam_speed_applied(void) { return 1; }
int freecam_available(void) { return 0; }
int freecam_state(void) { return FREECAM_OFF; }
void freecam_cycle(void) {}
void freecam_mouse(double r, double d) { (void)r, (void)d; }
void freecam_pad(const FreecamPad *p) { (void)p; }
void freecam_speed_click(int f) { (void)f; }
void gameplay_tweaks_apply(uint64_t f, int a, uint64_t *b, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) {
    (void)f, (void)a, (void)b, (void)lx, (void)ly, (void)rx, (void)ry;
}
int gameplay_tweaks_capture_needed(void) { return 0; }
int gameplay_tweaks_map_zoom(void) { return 0; }
void gameplay_tweaks_prepare_keys(uint8_t *d, uint64_t b) { (void)d, (void)b; }
void gameplay_tweaks_reset(void) {}
int gameplay_tweaks_strip_wheel(uint64_t b) { (void)b; return 0; }
void gameplay_tweaks_wheel(double d, int c, int r) { (void)d, (void)c, (void)r; }
int input_direct_mouse_active(void) { return 0; }
int input_direct_mouse_enabled(void) { return 0; }
void input_direct_mouse_radial(int32_t x, int32_t y, float s, float c[2], int32_t o[2]) {
    (void)x, (void)y, (void)s, (void)c;
    o[0] = o[1] = 0;
}
void input_direct_mouse_row(int32_t x, float s, uint64_t n, InputMouseRow *r, int32_t o[2]) {
    (void)x, (void)s, (void)n, (void)r;
    o[0] = o[1] = 0;
}
int input_direct_mouse_shake(void) { return 0; }
int menu_cursor_camera(void) { return 0; }
int menu_cursor_dialogue(void) { return 0; }
int menu_cursor_map(void) { return 0; }
int menu_cursor_menu(void) { return 0; }
int menu_cursor_pointer(void) { return 0; }
void menu_cursor_poll(uint64_t *b) { (void)b; }
int menu_cursor_shortcut(void) { return 0; }
int menu_cursor_strip(void) { return 0; }
void prompts_live_poll(void) {}
int quicksave_busy(void) { return 0; }
void quicksave_keys(uint8_t *d, int a) { (void)d, (void)a; }
int quicksave_on(void) { return 0; }
int quicksave_poll(uint64_t *b, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry) {
    (void)b, (void)lx, (void)ly, (void)rx, (void)ry;
    return 0;
}
void quicksave_request(int l) { (void)l; }

void (*perf_gpu_stats)(PerfGpu *out);
uint64_t perf_begin(void) { return 0; }
void perf_end(int kind, uint64_t t0) { (void)kind, (void)t0; }
void perf_core_thread(int r) { (void)r; }
void perf_count(int k) { (void)k; }
void perf_gpu_busy(uint64_t ns) { (void)ns; }
int perf_gpu_timing(void) { return 0; }
void perf_gpu_wait(uint64_t t) { (void)t; }
void perf_present(uint64_t f) { (void)f; }
void perf_replay(uint64_t t) { (void)t; }
void perf_replay_thread(void) {}

VkFgEngine vk_fg_engine(void) { return VK_FG_OFF; }
void vk_fg_init(void) {}
int vk_fg_active(void) { return 0; }
void vk_fg_release(void) {}
int vk_fg_wanted(void) { return 0; }
void vk_fg_menu(int o) { (void)o; }
int vk_fg_camera(const float *r, int m, const float d[2], VkFgScene *s) { (void)r, (void)m, (void)d, (void)s; return 0; }
int vk_fg_prepare(VkCommandBuffer cb, const VkFgScene *s) { (void)cb, (void)s; return 0; }
int vk_fg_hudless(VkCommandBuffer cb, VkImage s, VkFormat f, uint32_t l, uint32_t a, uint32_t w, uint32_t h, int hdr) {
    (void)cb, (void)s, (void)f, (void)l, (void)a, (void)w, (void)h, (void)hdr;
    return 0;
}
int vk_fg_generate(VkCommandBuffer cb, uint64_t fe, uint64_t fr, VkImage win, VkFormat f, uint32_t w, uint32_t h) {
    (void)cb, (void)fe, (void)fr, (void)win, (void)f, (void)w, (void)h;
    return 0;
}
void vk_fg_mark(VkCommandBuffer cb, int w) { (void)cb, (void)w; }
void vk_fg_cpu(uint64_t ns) { (void)ns; }
void vk_fg_frame(void) {}
void vk_fg_exit_log(void) {}
VkImage vk_fg_present_gen(VkImage p, VkFormat *f) { (void)p, (void)f; return VK_NULL_HANDLE; }
int vk_fg_present_swap(VkImage *i, VkFormat *f) { (void)i, (void)f; return 0; }
int fsr3_dispatch(VkCommandBuffer cb, const Fsr3Frame *f) { (void)cb, (void)f; return 0; }
void fsr3_release(void) {}

void gfx32_start(const char *gpu) {
    config.gpu = gpu;
    config.profile = "build/pikmin3";
    // Drawing that knows Tears of the Kingdom's scene stays off.
    plat_setenv("TOTK_SCENE_UPSCALER", "off");
    plat_setenv("TOTK_DLAA", "0");
    cfg_ini_name = "alph.ini";
    cfg_init();
    vk_image_keep_mib = 512;
    const char *t = cfg_get("TOTK_TRACE");
    if (t && strstr(t, "gfx")) rt_trace |= RT_TRACE_GFX;
    if (t && strstr(t, "present")) rt_trace |= RT_TRACE_PRESENT;
    if (t && strstr(t, "audio")) rt_trace |= RT_TRACE_AUDIO;
}

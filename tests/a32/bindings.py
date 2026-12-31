"""The bindings of runtime/input_map.c as Pikmin 3 Deluxe has them: sticks, the touchpad and the squad.

Compiles input_map.c with the clang of the ziglang wheel and asks it. No game files needed.

Usage: bindings.py
"""
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SOURCE = r'''
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "input_map.h"
void rt_log(const char *fmt, ...) { (void)fmt; }
const int rt_game_version = 0;
static const char *line[40][2];
const char *cfg_get(const char *name) {
    for (int i = 0; i < 40; i++) if (line[i][0] && !strcmp(line[i][0], name)) return line[i][1];
    return NULL;
}
double cfg_double(const char *name) { (void)name; return 15; }
static int failed;
static void near(const char *what, float got, float want) {
    if (fabsf(got - want) > 1e-4f) printf("%s: %g, expected %g\n", what, got, want), failed++;
}
static void set(int i, const char *name, const char *value) { line[i][0] = name, line[i][1] = value; }
static void again(void) { input_map_reset(); input_map_configure(); }

static int same(const InputMap *a, const InputMap *b, int action) {
    uint8_t p[INPUT_BINDING_MAX], q[INPUT_BINDING_MAX];
    int n = input_map_keys_of(a, action, p, INPUT_BINDING_MAX), ok = n == input_map_keys_of(b, action, q, INPUT_BINDING_MAX) && !memcmp(p, q, n);
    for (int l = 0; l < PAD_LAYOUT_COUNT; l++)
        n = input_map_pads_of(a, action, l, p, INPUT_BINDING_MAX), ok &= n == input_map_pads_of(b, action, l, q, INPUT_BINDING_MAX) && !memcmp(p, q, n);
    return ok;
}

int main(void) {
    uint8_t down[PAD_COUNT] = {0};
    float way[PAD_WAYS] = {0}, v[2];
    int x = PAD_LAYOUT_XBOX;
#define WAY(p) way[(p) - PAD_LS_LEFT]
    again();
    WAY(PAD_TOUCH_RIGHT) = .5f; WAY(PAD_RS_UP) = .25f; WAY(PAD_LS_LEFT) = 1;
    input_map_pad_vector(down, way, x, B_SQUAD_LEFT, v); near("touch, squad x", v[0], .5f); near("touch, squad y", v[1], 0);
    input_map_pad_vector(down, way, x, B_SR_LEFT, v); near("right stick x", v[0], 0); near("right stick y", v[1], .25f);
    input_map_pad_vector(down, way, x, B_SL_LEFT, v); near("left stick x", v[0], -1);
    down[PAD_RSTICK] = 1;
    near("right stick click holds SQUAD", input_map_pad_held(down, way, x, B_SQUAD), 1);
    near("and still is the button", (float)(input_map_pad_buttons(down, x) == 1u << B_STICK_R), 1);
    down[PAD_RSTICK] = 0;

    // the right stick given to the squad leaves the camera, and the D-pad can turn that
    set(0, "TOTK_BIND_SQUAD_UP", "pad:rstick_up"); set(1, "TOTK_BIND_RSTICK_UP", "pad:dpad_up");
    again();
    input_map_pad_vector(down, way, x, B_SQUAD_LEFT, v); near("rebound squad y", v[1], .25f);
    input_map_pad_vector(down, way, x, B_SR_LEFT, v); near("camera without the stick", v[1], 0);
    down[PAD_DPAD_UP] = 1;
    input_map_pad_vector(down, way, x, B_SR_LEFT, v); near("camera from the D-pad", v[1], 1);
    near("the D-pad's own button is free", (float)input_map_pad_buttons(down, x), 0);
    down[PAD_DPAD_UP] = 0;

    // a key alone keeps the stick's own way; a button may sit on a way of the touchpad, past half of it
    set(0, "TOTK_BIND_RSTICK_UP", "key:i"); set(1, "TOTK_BIND_X", "pad:touch_right");
    again();
    input_map_pad_vector(down, way, x, B_SR_LEFT, v); near("stick kept beside a key", v[1], .25f);
    near("not pressed at half", (float)input_map_pad_ways(way, x), 0);
    WAY(PAD_TOUCH_RIGHT) = .75f;
    near("pressed past half", (float)(input_map_pad_ways(way, x) == 1u << B_X), 1);
    input_map_pad_vector(down, way, x, B_SQUAD_LEFT, v); near("and it left the squad", v[0], 0);

    // every action, and every input, can be bound by its name and is written back by the same
    for (int a = 0; a < ACTION_COUNT; a++) near(input_action_name(a), (float)input_map_bind(input_action_name(a), "key:j"), 1);
    for (int p = PAD_SOUTH; p < PAD_ALL; p++)
        if (input_pad_name(p)) {
            char text[64];
            snprintf(text, sizeof text, "pad:%s", input_pad_name(p));
            near(text, (float)(input_pad_id(input_pad_name(p)) == p && input_map_bind("A", text)), 1);
        }
    // keys: the arrows push the squad
    memset(line, 0, sizeof line);
    again();
    uint8_t list[INPUT_BINDING_MAX];
    near("keys of SQUAD_UP", (float)(input_map_keys_of(&input_map, B_SQUAD_UP, list, INPUT_BINDING_MAX) == 1 && list[0] == KEY_UP), 1);

    // the settings page (options32.c) changes a copy; the lines written for it give the same tables again
    static InputMap m;
    static char lines[ACTION_COUNT][INPUT_BINDING_TEXT_MAX], names[ACTION_COUNT][40];
#define WRITTEN(what) do { \
        memset(line, 0, sizeof line); \
        int n = 0; \
        for (int a = 0; a < ACTION_COUNT; a++) { \
            input_map_line(&m, a, lines[a], sizeof lines[a]); \
            snprintf(names[a], sizeof names[a], "TOTK_BIND_%s", input_action_name(a)); \
            if (lines[a][0]) set(n++, names[a], lines[a]); \
        } \
        again(); \
        for (int a = 0; a < ACTION_COUNT; a++) near(what, (float)same(&m, &input_map, a), 1); \
    } while (0)
    m = input_map;
    input_map_set_key(&m, B_SL_UP, 0, KEY_K); WRITTEN("walking on another key keeps the stick");
    near("the stick walks", (float)input_map_pads_of(&input_map, B_SL_UP, x, list, INPUT_BINDING_MAX), 1);
    input_map_set_key(&m, B_SL_UP, 0, KEY_NONE); WRITTEN("walking on no key keeps the stick");
    input_map_set_pad(&m, B_SQUAD_UP, x, PAD_DPAD_UP); WRITTEN("the squad on the D-pad");
    near("which stays there", (float)(input_map_pads_of(&input_map, B_SQUAD_UP, x, list, INPUT_BINDING_MAX) == 1 && list[0] == PAD_DPAD_UP), 1);
    input_map_set_pad(&m, B_A, x, PAD_RSTICK); WRITTEN("a button on the right stick's click");
    for (int a = 0; a < ACTION_COUNT; a++)
        for (int i = input_map_pads_of(&input_map, a, x, list, INPUT_BINDING_MAX); i--;) near("which is that button alone", (float)(list[i] == PAD_RSTICK), (float)(a == B_A));
    printf("%d failed\n", failed);
    return failed != 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    source, exe = Path(tmp) / 'bindings.c', Path(tmp) / 'bindings.exe'
    source.write_text(SOURCE)
    subprocess.run([sys.executable, '-m', 'ziglang', 'cc', '-std=gnu11', '-DALPH', '-w', f'-I{ROOT / "runtime"}', str(source),
                    str(ROOT / 'runtime' / 'input_map.c'), '-o', str(exe)], check=True)
    sys.exit(subprocess.run([str(exe)]).returncode)

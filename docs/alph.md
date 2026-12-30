# Alph: Pikmin 3 Deluxe

Alph is a static recompilation of *Pikmin 3 Deluxe* (title `0100F4C009322000`, update 262144) built from this repository. Like the TotK port it is a recompilation, not a source decompilation: the ARM code is translated to C by a program, on the player's machine, and no game code is in the repository.

## The game is 32-bit

`main.npdm` has the 64-bit flag off, every relocation is an `R_ARM_*` type, and the code is ARMv7/ARMv8 A32 with no Thumb. Everything here that reads or runs ARM64 code cannot be used for it: `recomp/*.py`, `runtime/cpu.h`, `runtime/simd.h`, `tests/diff`. The host functions in `runtime/` read arguments from 64-bit registers and lay structures out with 8-byte pointers, so the game reaches them through a 32-bit calling layer (`runtime/a32/nvn32.c` for NVN).

| | TotK 1.4.3 | Pikmin 3 Deluxe |
|---|---|---|
| Code | ARM64 | ARM A32 |
| SDK | 20.5.22 | 8.2.0 |
| Middleware | | G3d, Ui2d, Vfx, Atk, Font 8.2.0; NEX 4.6.3 (rankings) |
| Movies | VP9 | H.264 in MP4 |
| Archives | zstd | Yaz0 SARC (`.szs`) |
| Shaders | | BFSHA archives |

## What works

| Step | Tool | Result |
|---|---|---|
| Load the 32-bit modules, find code | `recomp/a32/image.py`, `discover.py` | 122,970 functions, 1,591 switches and computed jumps, no unexplained unconditional one |
| Lift to C | `recomp/a32/lift.py`, `gen.py` | 99.94 % of instruction sites; the rest are deliberate traps, literal data reached after calls that do not return, and AES/SHA |
| Compile and link | `tools/build_alph.py` | a native x86-64 exe |
| Kernel | `runtime/a32/kernel32.c` | guest threads on three virtual cores, mutexes, condition variables, events, address waits, memory |
| Services | `services32.c`, `fs32.c`, `devices32.c` | host versions of SDK functions, bound by symbol in the dispatch table |
| Graphics | `nvn32.c`, `gfx32.c`, `tools/gen_nvn32.py` | the game's NVN calls go to the front end and Vulkan back end TotK uses, with its shader translator |
| Input | `input32.c`, `glyphs32.c`, `settings32.c` | gamepads, keyboard and mouse through the TotK port's input code; rebindable; the prompts show the device in use |
| Audio | `audio32.c` | the game's SDK talks to the repository's `audren:u` and its mixer, as TotK's does |
| Movies | `movie32.c`, `media_win.c` | the game's own player and MP4 reader, with Windows' H.264 and AAC decoders |
| Run | `runtime/a32/boot32.c` | the title screen, the menus, the opening cutscenes and tutorials, and free walking in the first level |

The title screen holds the game's own 30 frames per second, and 60 with `--interval 1` (measured on an RTX 5070 Ti). Two things the game does every frame are handled for that: it submits about 1,800 command buffers one by one, which `nvn32.c` holds back and submits together (`submit`); and it lays about 35 short-lived render targets over the same storage, whose images `vk_memory.c` keeps for the next request (`vk_image_keep_mib`, off for TotK). At 60 the game runs too fast: the title screen gives way to the opening movie after about 4,100 frames at either rate. `devices32.c` reports a 60 Hz display. Scripted play has gone as far as the first yellow Pikmin in the opening level.

Save data is written in place, without the console's journal: `CommitSaveData` does nothing, so a crash while saving can leave a half-written save.

Facts about the game the runtime depends on: it asks for a 0x60900000-byte root heap; it goes on without graphics, silently, unless the NVN API version is 53 with a minor of at least 312; it looks for the demo's save, and is told there is none; it never sets the NVN depth mode and relies on the default, near = -w; it sets up textures and samplers in temporaries, copies the objects and finalizes the temporaries.

## Sound and movies

The mixer is the one TotK uses (`runtime/audio_mixer.c`), with the settings `TOTK_VOLUME`, `TOTK_AUDIO_DEVICE` and the rest of [settings.md](settings.md). `TOTK_AUDIO=none` runs without a device, and `TOTK_AUDIO_DUMP=FILE` records the mix.

`movie32.c` replaces `movie::Decoder` and `nn::audio`'s `AudioOut`, which only the movie player uses. The player shows one picture per game frame, whatever its time stamp says, so a picture is handed over when its time has come; the sound waits for the first picture, and the two then stay together. The movies need the decoders that come with Windows (Media Foundation). Windows N has them only with Microsoft's Media Feature Pack; without them a movie ends as soon as it starts.

## Controls

Any gamepad SDL knows works, with rumble and, where the pad has them, motion sensors. The keyboard and mouse play as the same controller. At the first start `alph.exe` writes `alph.ini` next to itself, with every control, its default and the names of keys and buttons; a saved change takes effect within a second, in the prompts too.

| Game | Switch button | Keyboard and mouse |
|---|---|---|
| Move | left stick | W A S D |
| Look around | right stick | mouse, arrow keys |
| Throw, pluck, punch, confirm | A | left button, Space, Enter |
| Whistle, back | B | right button, Backspace |
| Charge | X | F |
| Switch leader, use item | Y | R |
| Choose who to throw | L, R | mouse wheel, Z, X |
| Camera behind the leader | ZL | C |
| Lock on | ZR | Left Shift, middle button |
| Dodge left, right | D-pad | Q, E |
| Hints | D-pad up | H |
| Pause, KopPad | +, - | P, Tab or M |

Esc releases the mouse. The defaults are the `ALPH` table of `runtime/input_map.c`.

The game writes its buttons as characters of two picture fonts (`picture_font`, `picture_font_S`). `glyphs32.c` finds their textures in memory and redraws the button cells when the player changes device or bindings: keys and mouse buttons, LB, RB, LT, RT, Menu and View, or PlayStation's shapes. Nothing is added to the game's files and no picture is shipped. Two things do not follow the device: the title screen's "Press L+R", which is written in letters (Z and X on the keyboard), and the drawing of a Switch controller in the Control Guide.

```powershell
python -m venv .venv
.venv\Scripts\python -m pip install numpy==2.5.4 capstone==5.0.9 unicorn==2.1.4 lz4==4.4.5 ziglang
.venv\Scripts\python recomp\a32\gen.py --exefs <dump>\exefs --out generated\pikmin3
.venv\Scripts\python tools\build_alph.py --xlate              # --xlate once: the shader translator, needs the .NET 10 SDK
build\pikmin3\alph.exe --romfs <dump>\romfs --seconds 20   # --trace lists the SVCs; ALPH_TRACE_FS=1 the file reads
```

`--frames N` ends the run after N frames, `--shot FILE.png` saves the last of them, `--gpu null` runs without Vulkan. `--interval N` shows a frame every N refreshes of a 60 Hz display instead of the 2 the game asks for. A run of more than 300 frames reports its frame rate and slowest frame. `--profile FILE` samples every thread from second 15 on; `tools\alph_profile.py FILE` prints where they run or wait. `--input SCRIPT` plays an input script (the format is in [controls.md](controls.md); its times are frames shown) and `--shot FILE.png --every M` saves a picture every M frames. The renderer's `TOTK_DUMP` frame dump works as in [agents/running.md](agents/running.md).

Checks, after every change to `recomp/a32` or `runtime/a32/cpu32.h`:

- `tests\a32\insn.py --exefs <dump>\exefs`: the game's instructions against Unicorn from random state, 0 failures. `--coverage` lists what the lifter rejects.
- `tests\a32\boot.py`: start-up as lifted code against the original in Unicorn, same SVC count and the same memory. It runs `alph.exe --bare`, without host services, up to the first one the guest asks for. Five words differ because they come from the clock.

- `alph.exe --kernel-test`: the kernel's SVCs from eight contending guest threads, 0 failures.

Known limits of the lifted code: AES and SHA instructions trap; the exclusive monitor is a compare-and-swap (A->B->A goes unnoticed); FPSCR exception flags are not kept.

## Plan

Each stage is needed by the ones after it.

1. **Host layer for 32-bit guests.** Done as far as the opening level needs. `main` imports 639 functions; 194 are libc and libc++, which the lifted SDK provides itself. `nn::socket`, `nifm` and `ssl` beyond "no network" are left out until stage 9.
2. **Graphics.** The NVN front end with 32-bit objects and arguments over the existing Vulkan back end and shader translator. Reaches the opening level at full speed.
3. **Audio and movies.** Done, see Sound and movies. FFmpeg from MSYS2 is GPL and is never linked.
4. **Playable start to finish at the original 30 fps.** The reference for everything below.
5. **Shader pre-compilation.** Enumerate the BFSHA variations at install, translate them and build the pipelines, as the TotK port does with its list.
6. **Aspect ratios 16:10, 21:9, 2.4:1, 32:9.** Camera projection, culling, and Ui2d layouts anchored to the screen's edges.
7. **Input.** Rebindable keyboard and mouse, controllers, and glyphs for the device in use: done, see Controls. Left: aiming the throw cursor with the mouse, which now turns the camera, and a screen to rebind on instead of `alph.ini`.
8. **Unlocked frame rate.** See below.
9. **Online co-op.** See below.

### Frame rate and online play are one design

More frames mean more steps of the game itself: each frame shown is a step that was simulated and drawn. Generated frames and frames interpolated between two steps are both ruled out.

So the time step has to change. The game was made for 30 steps a second, and every timer, animation, physics constant and per-step random draw that assumes that has to be found and scaled. At least one timer counts frames (the wait before the opening movie). How much of the game has a time step of its own is not known yet; finding out is the first task of stage 8.

Online play adds a rule: two machines stepping at different rates compute different games. In a session both use one agreed step rate, which the slower machine has to hold. Offline the rate is free.

Online co-op runs the split-screen game on both machines, each drawing only its own player's view at full screen. The machines exchange controller input for each simulation step, not world state (lockstep with input delay). This fits a game with about a hundred Pikmin plus enemies, whose state is large but whose input is small. It needs:

- the two simulations to stay identical: random seeds, the clock, file load completion and the order of worker threads have to be the same on both sides. Both run the same lifted code, so arithmetic already agrees;
- a hash of the game state every few steps, to detect a divergence and resynchronise from a save state;
- the second view's draw and culling switched off without changing what the simulation does with it;
- a transport with NAT traversal. Nintendo's servers and NEX are not used.

Whether the simulation can be made deterministic is the main risk of the whole project. It should be measured as soon as stage 4 allows: two runs with the same recorded input, state hashes compared step by step.

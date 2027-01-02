# Alph: Pikmin 3 Deluxe

Alph is a static recompilation of *Pikmin 3 Deluxe* (title `0100F4C009322000`, update 1.1.3, number 262144). Like the TotK port it is a recompilation, not a source decompilation: the ARM code is translated to C by a program, on the player's machine, and no game code is in the repository.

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

| Step | Where | Result |
|---|---|---|
| Load the 32-bit modules, find code | `recomp/a32/image.py`, `discover.py` | 122,970 functions, 1,591 switches and computed jumps, no unexplained unconditional one |
| Lift to C | `recomp/a32/lift.py`, `gen.py` | 99.94 % of instruction sites; the rest are deliberate traps, literal data reached after calls that do not return, and AES/SHA |
| Compile and link | `tools/build_alph.py` | a native x86-64 exe |
| Kernel | `runtime/a32/kernel32.c` | guest threads on three virtual cores, mutexes, condition variables, events, address waits, memory |
| Services | `services32.c`, `fs32.c`, `save32.c`, `devices32.c` | host versions of SDK functions, bound by symbol in the dispatch table |
| Graphics | `nvn32.c`, `gfx32.c`, `tools/gen_nvn32.py` | the game's NVN calls go to the front end and Vulkan back end TotK uses, with its shader translator |
| Input | `input32.c`, `glyphs32.c`, `settings32.c`, `options32.c`, `overlay32.c` | gamepads, keyboard and mouse through the TotK port's input code; rebindable; the prompts show the device in use |
| Audio | `audio32.c` | the game's SDK talks to the repository's `audren:u` and its mixer, as TotK's does |
| Movies | `movie32.c`, `media_win.c` | the game's own player and MP4 reader, with Windows' H.264 and AAC decoders |
| Run | `runtime/a32/boot32.c` | the title screen, the menus, the cutscenes, play in the levels, split-screen and online co-op, bingo battle, the end of a day and its save |

The title screen holds the game's own 30 frames per second, and 60 with `--interval 1` (measured on an RTX 5070 Ti). Two things the game does every frame are handled for that: it submits about 1,800 command buffers one by one, which `nvn32.c` holds back and submits together (`submit`); and it lays about 35 short-lived render targets over the same storage, whose images `vk_memory.c` keeps for the next request (`vk_image_keep_mib`, off for TotK). At 60 the game runs too fast: the title screen gives way to the opening movie after about 4,100 frames at either rate. `devices32.c` reports a 60 Hz display. Scripted play has gone as far as the first yellow Pikmin in the opening level.

Save data goes through a journal, as on the console (`save32.c`): the game writes to a working copy, and `CommitSaveData` makes all of it the save at once, so a crash while saving leaves the old save or the new one. Two running copies of the game must not share a `--save` folder. Pictures the game sends to the console's album are saved in `photos` next to the exe.

Not played yet: the bosses, the ending, Side Stories, and continuing from a saved day.

Facts about the game the runtime depends on: it asks for a 0x60900000-byte root heap; it goes on without graphics, silently, unless the NVN API version is 53 with a minor of at least 312; it looks for the demo's save, and is told there is none; it never sets the NVN depth mode and relies on the default, near = -w; it sets up textures and samplers in temporaries, copies the objects and finalizes the temporaries.

## Sound and movies

The mixer is the one TotK uses (`runtime/audio_mixer.c`), with the settings `TOTK_VOLUME`, `TOTK_AUDIO_DEVICE` and the rest of [settings.md](settings.md). `TOTK_AUDIO=none` runs without a device, and `TOTK_AUDIO_DUMP=FILE` records the mix.

`movie32.c` replaces `movie::Decoder` and `nn::audio`'s `AudioOut`, which only the movie player uses. The player shows one picture per game frame, whatever its time stamp says, so a picture is handed over when its time has come; the sound waits for the first picture, and the two then stay together. The movies need the decoders that come with Windows (Media Foundation). Windows N has them only with Microsoft's Media Feature Pack; without them a movie ends as soon as it starts.

## Shaders

`tools\alph_shaders.py --romfs <dump>\romfs --exefs <dump>\exefs` reads every compiled shader of the dump, 11,133 of them, and runs `alph.exe --prepare-shaders`, which translates them and builds each once in the graphics driver. It takes about 80 seconds on 16 threads and 390 MB next to the exe, and is needed once. Play then translates nothing: 5,000 frames each in areas A and B from an otherwise empty cache asked for no new shader, and the slowest frame was 0.2 s where it had been 1.2 to 5 s. Pipelines, which join shaders to the state of a draw, are recorded in play and built at the next start, before the game begins.

The game's shaders have shorter control sections than TotK's, whose length depends on the NVN minor version in their third word (`control_bytes` in `gfx_shader.c` and `tools/shader_census.py`).

## Aspect ratios

`aspect_ratio` in `alph.ini` is `auto` (the display's own) or a ratio such as `16:9`, `16:10`, `21:9`, `2.4:1` or `32:9`; anything from 4:3 to 32:9 is accepted, and the four named here besides 16:9 were tried. `TOTK_ASPECT_RATIO` overrides it. It is read at the start.

The game composes 3D and layouts alike for 1280x720, so the picture itself becomes wider (1728x720 for 2.4:1) or taller (1280x800 for 16:10). `recomp/a32/screen.py` lists the places in the code that hold its size: instructions, which the lifter makes read `rt32_screen`, and literals, which `screen32.c` rewrites at the start. `check` compares each with the expected value, so another version of the game keeps 16:9. Five more things follow the shape, through hooks before single instructions:

- layout files (`screen32_layout`): panels that cover the screen grow with it, and the file states the picture's size, which the game divides by to place what it draws at a pane;
- animated scenes such as the title screen's (`screen32_scene`): their camera is made for the picture's width, and keeps the height it has at 16:9 instead, so a wider picture shows more to the sides;
- cameras (`screen32_fov_*`): a taller picture shows more above and below instead of cutting the sides;
- movies (`screen32_movie`): 16:9 in the middle, on black;
- memory: agl's render texture pools and the largest block they may come in grow with the picture.

The HUD stays in the middle 16:9 of a wide picture instead of moving to its edges. In split screen on one machine this puts the first player's a quarter of the way into their half; online it is placed for each player's own screen.

## Internal resolution

`internal_resolution` in `alph.ini` (or `TOTK_INTERNAL_RESOLUTION`), read at the start, draws the picture 1 to 4 times larger on each side than the game's: 1 is 1280x720 as on the console, 2 is 2560x1440, 3 is 3840x2160 and 4 is 5120x2880, each wider or taller with `aspect_ratio`.

The game knows nothing of it. The Vulkan back end alone makes the images of the picture's render targets larger (`picture_scale_of` in `vk_texture.c`) and scales what refers to their pixels: viewports, scissors, copies, read-backs, the crop at present, sample counts of occlusion queries, and `gl_FragCoord` in the shaders. The game's memory, layouts and random numbers stay as they are, so two players online can choose different ones.

Larger are the targets with the picture's full height, those of four fifths of it (1024x576, which some scenes are drawn at) and the KopPad's 854x480. A pass must not mix larger targets with others; the log says so when one does. Those of half the size and less keep theirs, as they hold blurs whose samples lie a fixed part of the picture apart: enlarged, the depth of field showed streaks. The shadow map keeps its size too.

## Frame rate

Without a setting the game shows its own 30 frames a second. `frame_rate` in `alph.ini` (or `TOTK_FRAME_RATE`), read at the start, asks for another rate, 60, 90, 120, 144 or any other. Every frame is a real one: nothing is interpolated. The game still decides what happens 30 times a second, and the frames between two such steps run its own code for what is seen to move, each by its own share of a step (`runtime/a32/frame32.c`; the places in the game's code are `HOOKS` in `recomp/a32/screen.py`). At 144 a step is followed by 3 or 4 such frames. A machine that cannot show the rate asked for gets fewer and longer frames (`frame_length`), so the game keeps its speed down to 30 frames a second, and is slower only below that, as on the console.

| On every frame | Once a step |
|---|---|
| physics; walking, steering and turning; creatures' animation; the sticks; most of the camera; effects; the throw cursor; life gauges and carry numbers in place; menus and HUD | what creatures and leaders decide; timers; buttons (one pressed between two steps counts at the next); the water, simulated on the GPU; the title screen's scene and logo; some camera moves; movies |

A property changed once a step by a part `k` of what is left changes by `1 - (1 - k)^f` in a frame that is `f` of a step, and one changed by an amount changes by `f` of it. What the game's code notes for one step only (an animation that ended) is kept until the next step has looked. A particle of an effect is born at the time it was due, between two frames if need be: the glow of an idle Pikmin is a new particle each step that lives one step, and flickered when births fell on whole frames. An emitter that adds such a particle by itself, as the light under the ship does, makes a whole step on every frame: the game only ever shows that particle at its birth (`each_step`). When a rate is added or changed, try 90 and 144 as well as 60 and 120: halves and quarters are exact and hide mistakes.

Some creatures' own code turns bones after the animation has posed them: a Pikmin's head to its leader, the ring of the ship. That code runs once a step. What it changed is found by comparing the bones before and after, and the frames between do the same to theirs (`frame32_own_end`, `bend`); without that these parts jump back on every other frame. The two parts known to turn steadily run their own code instead, by the frame's share.

Measured in area B with 100 Pikmin, about 40 of them following, on an RTX 5070 Ti at 2.4:1: 90, 120 and 144 are held without a slow frame; the title screen and the menus reach about 90, held back by one processor thread. Against 30, leaders and followers walk and gather speed alike, throws rise as high, and the water moves as fast. Creatures that touch are moved apart by the frame's share of what a step does (`frame32_contact`); in full on every frame, followers in a bunch jumped about. Online the frames between two steps are undone again, see [Online co-op](#online-co-op).

## Moving the squad

The followers can be pushed about, seen from the camera, as with the C-stick of Pikmin 1 and 2 (`swarm32.c`); *Pikmin 3* has nothing of the kind. They go up to 180 units from the leader and stay there until the leader moves. The arrow keys push them, and so does a finger drawn over the touchpad of a DualSense or DualShock 4, away from where it was put down. The right stick does while it is held in, and the mouse while G is. `squad_stick = 1` in `alph.ini` turns the right stick round: it pushes the squad, and turns the camera while held in. Any other key, button, stick or touchpad way can be bound to `bind_SQUAD_UP`, `_DOWN`, `_LEFT` and `_RIGHT`. Always off online, where these keys turn the camera.

## Controls

Any gamepad SDL knows works, with rumble and, where the pad has them, motion sensors. The keyboard and mouse play as the same controller. At the first start `alph.exe` writes `alph.ini` next to itself, with every control, its default and the names of keys and buttons; a saved change takes effect within a second, in the prompts too.

The settings page (`options32.c`) edits the same file. The start screen shows it, and `overlay32.c` puts it over the running game, with F1, Esc or Minus and Plus together; the game gets no input meanwhile and goes on, so that online the other machine only sees a player who does nothing. F10 (`perf_overlay` in `alph.ini`: `off`, `fps`, `full`) shows the frames a second. Both are drawn by the processor and copied onto the picture just before it is shown (`gfx_present.c`), so `--shot`, which saves the game's own picture, does not have them.

| Game | Switch button | Keyboard and mouse |
|---|---|---|
| Move | left stick | W A S D |
| Look around | right stick | mouse with the middle button or Left Alt held |
| Aim the throw cursor | with the leader, or motion controls | mouse |
| Switch the mouse between aiming and turning the view | | T |
| Move the squad | touchpad, or right stick held in | arrow keys, mouse with G held |
| Throw, pluck, punch, confirm | A | left button, Space, Enter |
| Whistle, back | B | right button, Backspace |
| Charge | X | F |
| Switch leader, use item | Y | R |
| Choose who to throw | L, R | mouse wheel, Z, X |
| Camera behind the leader | ZL | C |
| Lock on | ZR | Left Shift |
| Dodge left, right | D-pad | Q, E |
| Hints | D-pad up | H |
| Pause, KopPad | +, - | P, Tab or M |

Esc releases the mouse. The defaults are the `ALPH` tables of `runtime/input_map.c`.

Every action takes any keys and any inputs of the gamepad: `bind_A = key:mouse_l, pad:south`. The ways of a stick are inputs too (`pad:rstick_up`), and so are those of a finger on the touchpad (`pad:touch_up`). An action that is a way of a stick follows them by degrees; a button is pressed when one is past half way. An input that a line binds leaves the action that had it by default.

**The mouse as a pointer.** The mouse moves the throw cursor over the ground on every frame, in place of the console's motion controls (`frame32_aim_speed` in `frame32.c`). Once the mouse has moved, walking no longer pushes the cursor ahead of the leader: it goes along with them and stays where it is on the screen, until a gamepad is used. The cursor keeps the game's own limit for motion controls, 400 units from the leader, walking or not. Online the way of each player's mouse is exchanged with the buttons of a step (`sync32_point`), and both machines move both cursors by it, each seen from that player's own camera; the cursor then follows the mouse by the same few steps as everything else that is pressed.

**The mouse as the camera.** While the middle button is held (`bind_LOOK`) the mouse turns the camera itself, not by way of the right stick: a count is 0.08 degrees times `camera_sens`, whole on the frame that has it, with no dead zone, speed limit or smoothing (`frame32_look`). Up and down tilts it, which the game does not know, between 12 and 85 degrees above the ground (`frame32_tilt`; `camera_tilt = -1` turns that round, `0` leaves it out). The cursor moves with the view: it keeps its place on the screen, so that it lands farther from the leader the flatter the camera looks, up to the same 400 units.

`mouse_aim` says what the mouse does without the button: `1` moves the cursor; `2` turns the camera all the time, with the cursor in the middle of the view, a little above the leader, so that looking up throws farther; `0` turns the camera alone, and walking aims as with a gamepad. `bind_MOUSE` switches between 1 and 2 while playing, and changes no setting. A mission opens with a view of its own that the game keeps until the right stick is used; there the mouse is that stick for its first movement. Online the camera's way is exchanged as the cursor's is, so the view turns a few steps after the mouse.

**Motion controls.** A gamepad with motion sensors (DualSense, DualShock 4, Switch controllers) reports them to the game as the console's controller does, and the game's own motion aiming uses them once it is turned on in the game's options. `motion = 0` hides the sensors. First player only, and off online. The cursor then moves on the game's 30 steps a second, not on every frame. Tried with a made-up signal, not yet with a real controller.

The game writes its buttons as characters of two picture fonts (`picture_font`, `picture_font_S`). `glyphs32.c` finds their textures in memory and redraws the button cells when the player changes device or bindings: keys and mouse buttons, LB, RB, LT, RT, Menu and View, or PlayStation's shapes. Nothing is added to the game's files and no picture is shipped. Two things do not follow the device: the title screen's "Press L+R", which is written in letters (Z and X on the keyboard), and the drawing of a Switch controller in the Control Guide.

## Online co-op

Two players on two PCs play the story in co-op or a bingo battle, each with a whole screen. Both need their own dump, the same build of Alph and the same version of the game.

The start screen (`start32.c`, shown with `--start-screen`, which `alph/play.py` passes) hosts and joins; the command line can too:

```powershell
build\pikmin3\alph.exe --romfs <dump>\romfs --host-online                       # player 1; shows the code
build\pikmin3\alph.exe --romfs <dump>\romfs --join-online <code>                # player 2
build\pikmin3\alph.exe --romfs <dump>\romfs --host                              # without a relay: UDP port 35100, --port N for another
build\pikmin3\alph.exe --romfs <dump>\romfs --join <the host's address>         # NAME, IPv4 or IPv6
```

The first two go through a relay (`relay/alph_relay.py`), the one named by `relay` in `alph.ini` or else `piks3.fly.dev`. It passes the packets of a room from one player to the other, so no port has to be open. The code is the room's name, drawn at random by the host: six of 28 characters, 480 million codes, and the relay answers 20 wrong ones a minute from an address. `--relay <address> --room <any name>`, for one of the two with `--host` as well, names both by hand. Without a relay the host has to open the port in their router.

A host who wants anybody to join sends a notice along with the request for a place: a name, the version and what they would like to play. The relay lists the notices of hosts who are still alone and were heard from in the last seconds. `net32_list` asks for that list every two seconds while "Find a game" is open. What a joiner reads from the host is checked before use (`join_wait`, `unpack`, `plain_name`), as the host may be a stranger. The game itself still reads the host's save, which it was not made to distrust.

The relay adds its distance: two players who are both 80 ms from it have a round trip of 160 ms, and input 4 steps ahead.

The host's save, date and aspect ratio count for both; the joiner plays with a copy of that save, in `<save>-online`, and keeps their own as it is. Story co-op is chosen in the game's menus as with two controllers: the game sees both players' controllers on both machines. A line above the game says when it waits for the other player. After 30 seconds without a word from the joiner the host's game goes on alone; without the host the joiner's ends. Play then goes on from the host's last save, with both starting again.

How it works:

- **Lockstep** (`sync32.c`, `net32.c`): both machines run the whole game and exchange only what is pressed, once for each step of the simulation. Input takes effect 1 to 12 steps later, by the round trip measured at the start (2 steps at 60 ms). Every packet repeats what the other side has not confirmed, so a lost one costs nothing if the next arrives in time.
- **The same game on both** (`kernel32.c`, `kern32_lockstep`): one guest thread runs at a time, in an order that depends on the guest alone. Time is virtual: it stands still while a thread can run and jumps to the next event when all wait; the display's refresh and the audio renderer are such events. A thread that waits in a loop gives way (`rt32_spin`, for loops that `gen.py` recognises), and every 20,000 indirect calls the turn goes to a thread of another core (`rt32_turn`). So what one machine alone does in a whole step, because it shows more frames, must not count as such a call (`rt32_call_aside`).
- **What the GPU computes** must not reach the simulation, as two makes of GPU do not round alike. The one case found is the map of the explored ground, which the game reads back to decide which icons to show; `fog32.c` computes the one it reads.
- **Checksums**: each packet carries one over the random numbers drawn and the virtual clock. If they differ, the host goes on alone and the joiner's game ends with a message.
- **A frame rate each** (`undo32.c`): the frames between two steps move bodies too, so two machines that show different numbers of them would compute different games. Online a step is therefore whole, as at 30, and the frames after it are undone before the next one: the memory they wrote, kept page by page before the first store to it (`A32_KEEP` in `cpu32.h`), the threads' registers and the state of the kernel and the open files. That takes 1 to 1.3 ms a step for 3,000 to 4,500 pages. The frames go where the next step will, whose input is known already, so they make movement smoother but do not answer the sticks sooner. A step comes every thirtieth of a second and as many frames between as the machine can show (`undone_frame` in `frame32.c`). While a level loads or a movie plays there are none. What a frame between does on the host has to be undone or left out as well: whoever adds a host function with a state of its own has to see to that.
- **A screen each** (`screen32.c`): the picture is twice as wide as a view, so each half of the split screen is a whole view, and each machine shows its player's half. Menus and cutscenes, which the game draws once, are shown from the middle. While the screen is split, layouts of one player go to the edges of their view and shared ones to the middle of each view (`known`).

Measured on one PC with an RTX 5070 Ti, both games at twice the game's speed (`--interval 1`): 55 to 58 of 60 frames a second each. Two bingo battles at 21:9 with random input from both players, 14,000 steps, one game with a GPU and one without: no difference. Story co-op through a relay with 60 ms round trip and 3 % loss, 11,000 steps: none. Not tried yet: two PCs, processors or GPUs of different makes, a whole day, saving, and the areas after the first. Lockstep needs one processor core to run the game alone, so a slow processor holds both players back. Sound breaks off while a level loads, as the game stands still then.

With frames between the steps: a story, a mission and a squad scene at 60, 90 or 144, 3,700 to 7,000 steps each, drew the same random numbers at the same virtual times as at 30. Pairs at 144 and 60, 90 and 144, and 144 and 30 through a relay with 80 to 90 ms round trip and 3 % loss played story co-op for about 14,000 steps and bingo battles for about 10,000 with random input and without a difference. Set to 144, one game alone reached 108 frames a second in a battle and the pairs on one PC 90 to 104, where offline 144 is held: one guest thread at a time runs online.

For tests, `ALPH_SYNC=<prefix>` records every random draw and the clock of a run and `tools\alph_sync.py` compares two such records; `ALPH_SYNC_DUMP=<step>,...` adds the heap. `ALPH_NET_STRICT=1` ends both games at a difference, `ALPH_NET_DELAY=N` sets the input delay, `ALPH_ALL_FRAMES=1` shows every frame of `frame_rate` between two steps however long it takes, and the relay's `--delay`, `--jitter` and `--loss` make a bad connection.

## Building and running

Players use a release ([below](#releases)). For work on the code:

```powershell
python -m venv .venv
.venv\Scripts\python -m pip install numpy==2.5.4 capstone==5.0.9 unicorn==2.1.4 lz4==4.4.5 cryptography==50.0.2 ziglang==0.17.1
.venv\Scripts\python tools\extract_alph.py --game=<.nsp> --update=<.nsp> --keys=<prod.keys> --out=build\dump   # or --game=<.nup>, with Python 3.14
.venv\Scripts\python recomp\a32\gen.py --exefs <dump>\exefs --out generated\pikmin3
.venv\Scripts\python tools\build_alph.py --xlate              # --xlate once: the shader translator, needs the .NET 10 SDK
build\pikmin3\alph.exe --romfs <dump>\romfs --seconds 20   # --trace lists the SVCs; ALPH_TRACE_FS=1 the file reads
```

`--frames N` ends the run after N frames, `--shot FILE.png` saves the last of them, with `--every K` each K-th too and with `--from L` none before frame L, `--gpu null` runs without Vulkan. `--interval N` shows a frame every N refreshes of a 60 Hz display instead of the 2 the game asks for. A run of more than 300 frames reports its frame rate and slowest frame. `--profile FILE` samples every thread from second 15 on; `tools\alph_profile.py FILE` prints where they run or wait. `--input SCRIPT` plays an input script (the format is in [controls.md](controls.md); its times are frames shown) and `--shot FILE.png --every M` saves a picture every M frames. The renderer's `TOTK_DUMP` frame dump works as in [agents/running.md](agents/running.md).

`--course mapA` to `mapE` goes to a level from the menus' first choice, and `--progress N` sets how far the story is (10 at the start, 140 at the end). In input scripts `P2:` before a button presses it for the second player. `ALPH_SAVE_CRASH=b` or `a` ends the process before or after a commit of the save.

Checks, after every change to `recomp/a32` or `runtime/a32/cpu32.h`:

- `tests\a32\insn.py --exefs <dump>\exefs`: the game's instructions against Unicorn from random state, 0 failures. `--coverage` lists what the lifter rejects.
- `tests\a32\boot.py`: start-up as lifted code against the original in Unicorn, same SVC count and the same memory. It runs `alph.exe --bare`, without host services, up to the first one the guest asks for. Five words differ because they come from the clock.

- `tests\a32\bindings.py`: the control bindings, no game files needed.
- `alph.exe --kernel-test`: the kernel's SVCs from eight contending guest threads, 0 failures.

Known limits of the lifted code: AES and SHA instructions trap; the exclusive monitor is a compare-and-swap (A->B->A goes unnoticed); FPSCR exception flags are not kept.

## Linux

The same sources build for Linux: `tools\build_alph.py --target linux --out build\linux`, on Windows too, since the wheel's clang brings glibc's headers and Vulkan and SDL are linked by name. `runtime/platform/linux.c` does what `win32.c` does (its write watch needs Linux 6.7), and window, keyboard and mouse are SDL's (`*_sdl.c`). Of the 32-bit runtime these parts have a second form: `media_ffmpeg.c` decodes movies with the system's FFmpeg, opened when the first one starts; `text32.c` writes the key names of the prompts, in Roboto; `notice_sdl.c` shows the lines of online play. `--profile` is for Windows. The program is position-independent, because the guest's memory takes the low addresses.

It was tried in a virtual machine (Debian 13, Mesa's software renderer): the kernel test passes, the title and the menus look as on Windows and run at 30 frames a second where the processor can draw them that fast. The preview movie of a mission decodes, and the mission starts, at some 6 frames a second there. Sound, controllers, online play and real graphics cards were not tried.

## Releases

A release has no game code in it, so it cannot hold `alph.exe`: it is a kit that builds the game on the player's PC. The kit also has the libraries zig links every Windows program with (`windows_libraries` in `tools/build_alph.py`): zig makes them in its first link, and stood still over that on some PCs. `tools\release_alph.py` assembles it, with Python, the compiler (Zig's clang), hactool and the shader translator, and refuses to finish if a file looks like game content. `.github/workflows/release.yml` runs it for a tag `v*` that matches `VERSION`, and publishes what it makes: a zip on Windows, an AppImage on Linux.

`Alph.exe` (`alph/launcher.c`) has one window, in which the player chooses their copy when it is needed and sees the build, and starts the game; on Linux `AppRun` and `alph/window.py` do. The build (`alph/prepare.py`) goes from the copy to `data\dump` (`tools/extract_alph.py`, checked against `tools/data/alph.json`), to C, to `data\alph\alph.exe`, to prepared shaders. Each step is skipped when its result was made from the same sources, so a start finds in a moment that nothing is to be done, and an update compiles what changed.

[RecompLauncher](https://recomplauncher.com) reads `recomplauncher.json` at the top of the zip and does the same through `Alph.exe --prepare` and `Alph.exe --play`, with `data` in the folder it names (`RECOMPLAUNCHER_DATA`). Its settings page edits `alph.ini`: a setting renamed there has to be renamed in that file. Under it Alph's own updater is off.

The updater is `alph/update.py`: a start asks GitHub's API for the latest release, for at most four seconds, and offers a higher version. The download must have the SHA-256 the API gives. On Windows it is unpacked to `update\new`, and `Alph.exe` moves each part into place, the part before to `update\old`, and starts itself again; if a part cannot be moved, all go back. An AppImage is replaced as a file.

## Plan

Each stage is needed by the ones after it.

1. **Host layer for 32-bit guests.** Done as far as the opening level needs. `main` imports 639 functions; 194 are libc and libc++, which the lifted SDK provides itself. `nn::socket`, `nifm` and `ssl` beyond "no network" are left out until stage 9.
2. **Graphics.** The NVN front end with 32-bit objects and arguments over the existing Vulkan back end and shader translator. Reaches the opening level at full speed.
3. **Audio and movies.** Done, see Sound and movies. FFmpeg from MSYS2 is GPL and is never linked.
4. **Playable start to finish at the original 30 fps.** The reference for everything below. Good enough to go on; what is left is listed under What works.
5. **Shader pre-compilation.** Done, see Shaders.
6. **Aspect ratios 16:10, 21:9, 2.4:1, 32:9.** Done, see Aspect ratios. Left: the HUD at the edges of the screen.
7. **Input.** Rebindable keyboard and mouse, controllers, and glyphs for the device in use: done, see Controls, with the mouse as a pointer and a page to rebind on. Left: the motion cursor on every frame.
8. **Unlocked frame rate.** Works in the levels, see Frame rate. Left: the title scene and cutscenes, the water, bosses and the areas not tried.
9. **Online co-op.** Works on one PC, see Online co-op. Left: two PCs, and long play.

### Frame rate and online play are one design

More frames mean more steps of the game itself: each frame shown is a step that was simulated and drawn. Generated frames and frames interpolated between two steps are both ruled out.

The game was made for 30 steps a second, and every timer, animation, physics constant and per-step random draw that assumes that has to be found and scaled. There is no single time step to change: in play no global of `main` holds 1/30 or 1/60, and the whole module has 46 uses of 1/30 as a constant, each local to one function. Everything else counts frames. A scan of the code for a field that is loaded, changed and stored back finds 10,589 places that add or subtract 1 (many are reference counts), 793 that add a float and 838 that multiply one, in 5,653 functions. No rule separates a timer from a count, or a speed from a position, so the lifter cannot do this alone. It has to go system by system.

Decisions (AI, timers, spawns, the day's clock) stay at 30 steps a second, and the systems whose result is seen as motion take real partial steps at the display's rate, one system after another: camera, captains and cursor, animation, movement and collision, effects, layouts. A system not converted yet moves at 30.

Online play adds a rule: two machines stepping at different rates compute different games. So in a session the steps stay whole, 30 a second, and what a machine computes between them for its own display is undone.

Online co-op, built first at the game's own 30 steps, is described above. What is left there: the other player's view is drawn and then not shown, which costs the GPU time.

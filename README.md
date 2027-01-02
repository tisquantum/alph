# Alph

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

**Alph** is *Pikmin 3 Deluxe* (Nintendo Switch, 2020) as a native program for Windows and Linux: a static recompilation, not an emulator. The game's ARM code is translated to C and compiled for your PC, and its graphics run on Vulkan.

> [!IMPORTANT]
> **No game files are included.** You need your own copy of *Pikmin 3 Deluxe*, dumped from your own console. This page does not say how to get one.
>
> Alph builds the game from your copy on your PC. The result contains the game: it is for your own use, so do not share it.

## How to play

1. Download `Alph-v…-Windows-x64.zip` from [Releases](../../releases/latest) and unpack it into a folder.
2. Start `Alph.exe`. If SmartScreen warns about an unknown program, choose *More info*, then *Run anyway*.
3. Choose your copy of the game in Alph's window, or drop the files on it, and press *Build the game*. That takes several minutes once; the window shows how far it is, and the game starts when it is done.

**On Linux** download `Alph-v…-Linux-x64.AppImage` instead, make it executable (`chmod +x`) and start it. The Linux version is new and was hardly played yet: it was seen to start and draw correctly, on one test system. [Tell us](../../issues/new/choose) how it does on yours.

From then on the same program starts the game. The game (title `0100F4C009322000`) has to have **update 1.1.3**, in one of these forms:

| Your copy | What else |
|---|---|
| `.nup` with the game and the update | nothing |
| `.nsp`, `.xci`, `.nsz` or `.xcz` | the update's file and your console's `prod.keys` |
| a folder with `exefs` and `romfs`, the update merged in | nothing |

**Your PC** needs 64-bit Windows 10 or 11, a processor with AVX2 (Intel Core of 2013, AMD Ryzen, or later), a graphics card with Vulkan 1.3 and 25 GB of free space. Windows N also needs Microsoft's Media Feature Pack for the movies. Alph was made and tested on Windows 11 with an NVIDIA card; reports from other PCs are welcome. 

On Linux it needs kernel 6.7 or later (Ubuntu 24.04, Debian 13 and Fedora 40 have one; `uname -r` tells yours), glibc 2.35 and FUSE to start the AppImage; without FUSE, unpack it with `--appimage-extract` and start `squashfs-root/AppRun`. The movies use the system's FFmpeg (`libavcodec`) and are skipped without it.

**[RecompLauncher](https://recomplauncher.com)** can set Alph up too: every release carries the file it reads (`recomplauncher.json`).

## What it does

- **Real frame rates**: 60, 90, 120, 144 or any other. Every frame is run by the game's own code; nothing is interpolated.
- **Internal resolution** up to four times the console's on each side: 1440p, 4K and 5K
- **Aspect ratios** 16:9, 16:10, 21:9, 2.4:1, 32:9 and those between, showing more of the world
- **Keyboard and mouse**: the mouse aims the throw cursor directly and turns the camera one to one
- **Controllers** with rumble, motion sensors and the touchpad
- **Every control can be changed**, and the game's button pictures show the keys, Xbox or PlayStation buttons in use
- **Moving the squad** freely, as with the C-stick of Pikmin 1 and 2, which *Pikmin 3* never had
- **Online co-op**: two PCs play the story or a bingo battle, each with a whole screen
- **Shaders prepared ahead of play**, so new places do not stutter

### Status

This is an early version. The title screen, menus, cutscenes, levels, split screen, bingo battle, the end of a day and saving work. **Not played yet:** the bosses, the ending, the Side Stories, and a story from beginning to end. Known gaps:

- Above 30 frames a second some things still move 30 times a second: the title screen's scene, cutscenes, the water, and the cursor when it is moved by motion controls.
- Menus and the title screen reach about 90 frames a second.
- Online each player has their own frame rate. With 144 set, one reached 90 to 110 in the tests, as online play uses the processor less well. Online play was tested with two copies on one PC, not yet between two.
- Motion sensors and the touchpad were not tried with a real controller yet.

[Report a problem](../../issues/new/choose) with the log, `data\logs\alph.log`. On Linux the `data` folder is `~/.local/share/alph`.

## Settings and controls

Choose **Settings** on the start screen. In the game, F1 or Esc opens the same page, and so do Minus and Plus held together on a controller. Every key, button and stick direction can be bound there. Frame rate, resolution and aspect ratio change at the next start, the rest at once. F10 shows the frames a second, F11 switches full screen. The settings are kept in `data\alph\alph.ini`, which explains each one and can be edited too.

| | Controller | Keyboard and mouse |
|---|---|---|
| Move | left stick | W A S D |
| Aim | the leader, or motion controls | mouse |
| Camera | right stick | mouse with the middle button held, or always: T switches |
| Move the squad | touchpad, or right stick held in | arrow keys, or mouse with G held |
| Throw, pluck, punch | A | left button, Space |
| Whistle | B | right button |
| Charge | X | F |
| Switch leader | Y | R |
| Choose who to throw | L, R | mouse wheel |
| Lock on | ZR | Left Shift |
| Dodge | D-pad | Q, E |

The rest, and how to rebind: [docs/alph.md](docs/alph.md#controls). `squad_stick = 1` gives the right stick to the squad. Motion controls have to be turned on in the game's own options as well.

### Online co-op

Alph starts with a screen to choose from:

- **Host for a friend** shows a code of six letters and digits. Your friend chooses **Join with a code** and types it.
- **Host for everybody** puts your game on a list, under a name you choose. **Find a game** shows that list, and who wants to play what.

Then choose co-op in the game's menu. Nobody has to open a port: a small server, the relay, passes the packets on, and neither player sees the other's address. The joiner plays with a copy of the host's save. Both need the same version of Alph. You can [run a relay of your own](relay/README.md) or [connect directly](docs/alph.md#online-co-op). `start_screen = 0` in `alph.ini` skips the screen.

### Updating

When Alph starts it asks GitHub for a newer version and offers it: **Update now** downloads it, checks it, puts it in place and starts it. The `data` folder with your save and settings stays, and the game is built again. You can also unpack a new version over the old one yourself, and RecompLauncher updates what it has installed. Before v0.5.1 there was no updater, so that version has to be unpacked by hand.

Besides that, Alph connects to the relay only when you host, join or look for a game. *Look for updates* on the settings page, or `update_check = 0` in `alph.ini`, turns the question to GitHub off.

## Building from source

[docs/alph.md](docs/alph.md#building-and-running) has the commands, and how it all works. Everything made from the game stays in `build\` and `generated\`, which git ignores. [CONTRIBUTING.md](CONTRIBUTING.md) has the rules.

## Credits

Alph grew out of **[TotK Recomp](https://github.com/valentderah/totk-pc-recomp)** by Valiantsin Dzerakh and its contributors. The Vulkan renderer, the audio mixer, the input code and much more of `runtime/` are theirs, and that game's port is still in this repository, so that fixes can go both ways. Play *Tears of the Kingdom* with their releases, not these.

It also builds on [LAS Recomp](https://github.com/peiikai/LASRecomp), [MacNativeGames](https://github.com/ly05010419/MacNativeGames), [nxnative](https://github.com/seedds/nxnative), [SavageWindRecomp](https://github.com/Revivedx/SavageWindRecomp), [Ryujinx](https://github.com/Ryujinx/Ryujinx), [deko3d](https://github.com/devkitPro/deko3d), [hactool](https://github.com/SciresM/hactool), [SDL](https://libsdl.org), [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator), [Zig](https://ziglang.org) and the documentation of [Switchbrew](https://switchbrew.org). [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) says what was taken from each, with its licence.

Most of the code and documentation is written by AI coding agents (Claude Code) under the maintainer's direction.

## Licence

The project's own code is under the [MIT License](LICENSE); third-party code keeps its own. Neither grants anything for Nintendo's game. Alph is an independent, non-commercial fan project, not affiliated with or endorsed by Nintendo. *Pikmin* and *Nintendo Switch* are trademarks of Nintendo.

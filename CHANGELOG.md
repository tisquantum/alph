# Changes

What each release brings. The release workflow publishes the part under a version's heading as that release's notes.

## v0.6.0

**The mouse turns the camera one to one.** It no longer plays the right stick: the camera turns by exactly as much as the mouse moves, at once, with no dead zone, speed limit or smoothing. It also looks up and down, which the game itself cannot. Hold the middle mouse button or Left Alt, as before.

**Turn and aim at once.** A new choice under Settings, Controls, Mouse: the mouse turns the camera all the time and the throw cursor stays in the middle of the view. Look up to throw farther, down to throw nearer. T switches between this and plain aiming while you play.

**The cursor moves with your view.** Turning or tilting the camera keeps it at its place on the screen. The button for the camera behind the leader no longer throws it out to its full reach when you aim with the mouse.

**New settings.** The camera has a mouse speed of its own, and looking up and down can be turned round or off. The key that switches the mouse, and the one you hold to turn the camera, can be changed under Settings, Buttons, for the keyboard, the mouse and the gamepad.

**Online games stay together when a level starts.** When one player's frame rate was above 30, the two games could part in the first seconds of a level and the match ended. It happened mostly while shaders were still being prepared, as in the first games after an installation.

Online the camera follows the mouse by a few steps, as everything else does. Both players need v0.6.0.

## v0.5.4

**The story goes on after the prologue.** At 30 frames a second, the setting a new installation has, the game could close when Charlie's prologue ended and Alph's first day was about to begin. It closed with code 3.

**Crash reports say what happened.** The reason now also stands at the end of the log, the part a launcher sends along.

Online, both players need the same version.

## v0.5.3

**The squad follows smoothly.** At high frame rates Pikmin that bunched up snapped about, because they pushed each other apart on every frame as hard as in a whole step of the game. They now do so by each frame's share, and keep the pace they have on the console.

**The whistle stays with the mouse.** Whistling while you walk no longer pulls the cursor to the front of your leader.

**Hold the middle mouse button to turn the camera.** Moving the mouse alone only aims, and no longer turns the camera at the edge of the cursor's reach. Left Alt still works too. Lock on is on Left Shift alone now. All of it can be changed under Settings, Buttons.

Online, both players need v0.5.3.

## v0.5.2

**The mouse aims on its own.** Walking no longer pulls the cursor to the front of your leader. Once you have moved the mouse, the cursor stays where you put it on the screen while you walk any way you like, and it reaches as far as when you stand still. Using a gamepad gives the cursor back to the stick.

**Mouse aiming online.** It works in online co-op and bingo battles too, for both players. Both players need v0.5.2.

**Bingo battles start again.** With a frame rate above 30 the game closed when a bingo battle began.

**No more slow motion.** When the PC could not reach the chosen frame rate, as on the title screen and in the menus, the whole game ran slower. It now keeps its speed and shows fewer frames. Only below 30 frames a second does it slow down, as on the console.

## v0.5.1

**Alph updates itself.** When it starts it asks GitHub for a newer version. If there is one, choose **Update now** and Alph downloads it, checks it against the release's checksum, puts it in place and starts again. Your save and settings stay. **Not now** starts the game as before.

*Look for updates* on the settings page turns the question off. Copies installed by RecompLauncher are still updated by RecompLauncher.

This version has to be unpacked over the old one by hand for the last time.

**The first build no longer stops at 80 %.** The compiler could still stand still for good at the start of *Preparing the shaders*, for the same reason as at 78 % before v0.4.1.

## v0.5.0

**Settings on a page of their own.** Choose **Settings** on the start screen, or open the same page while you play:

- **F1** or **Esc** on the keyboard, **Minus and Plus together** on a controller (View and Menu, Share and Options).
- Picture: frame rate, resolution, aspect ratio, full screen.
- Controls: what the right stick and the mouse do, dead zone, mouse speed, motion, rumble, button prompts.
- Buttons: every key, mouse button, controller button and stick direction, bound by pressing it.
- Volume, and whether Alph begins with the start screen.

Frame rate, resolution and aspect ratio change at the next start; everything else at once. The game goes on while the page is open, online too. `alph.ini` still holds the settings and can still be edited.

**Frame rate on screen.** F10 shows the frames a second, then frame times as well, then nothing. It is on the settings page too.

## v0.4.1

**The first build no longer stops at 78 %.** On some PCs the compiler stood still for good while it prepared its own libraries. The release now brings those libraries along, and a compiler that stands still is ended and started again.

**Setup is one window.** Choose the game, the update and your keys there, in Explorer's own dialogs or by dropping the files on the window. What is wrong with a file is said next to it, and the same window shows how far the build is and which step runs.

If v0.4.0 is stuck: press Cancel, unpack this version over it and start `Alph.exe`. What was already done is kept.

## v0.4.0

**Online co-op without addresses, ports or a command line.** Alph now starts with a screen, for keyboard, mouse and controller:

- **Host for a friend** shows a six-character code, and **Join with a code** takes it.
- **Host for everybody** lists your game under a name you choose, and **Find a game** shows who is waiting and what they want to play.
- A relay passes the packets on, so nobody opens a port, and neither player sees the other's address. It is in the eastern United States: the further both of you are from it, the later the game answers.

The player who joins gets a copy of the host's save. `start_screen = 0` in `alph.ini` skips the screen, `relay` names another relay ([run your own](https://github.com/tisquantum/alph/blob/main/relay/README.md)), and `--host` and `--join` still connect directly.

Online, both players need the same version. An update compiles the game again.

## v0.3.1

Fixes for what flickered above 30 frames a second, and for the title screen.

- The light and the ring under the ship no longer flicker.
- Pikmin keep looking at their leader. Their heads turned back and forth on every other frame.
- The title screen has its logo and background at the right distance online and on screens wider than 16:9.

Online, both players need the same version. An update compiles the game again.

## v0.3.0

**Online, each player now has their own frame rate**: 60, 90, 144 or any other, where it was 30 for both. Both players need this version. How much of it is reached depends on the processor: with 144 set, about 90 to 110 were seen.

**Internal resolution**: `internal_resolution` in `alph.ini` draws the game at 2560x1440 (`2`), 3840x2160 (`3`) or 5120x2880 (`4`) instead of the console's 1280x720. Two players online can use different ones.

The camera no longer follows too tightly above 30 frames a second.

Known: a lamp under the ship flickers above 30 frames a second, and online the title screen shows its background too close. An update compiles the game again.

## v0.2.0

**Alph now runs on Linux**, as a native program: `Alph-v0.2.0-Linux-x64.AppImage`. It builds the game from your own copy as on Windows, and keeps everything in `~/.local/share/alph`.

This is its first version. It was only seen to start and draw the title and menus correctly in one virtual machine, so please [report](https://github.com/tisquantum/alph/issues/new/choose) how it does on your system, with your distribution, graphics card and the log `~/.local/share/alph/logs/alph.log`. It needs Linux 6.7, glibc 2.35, a processor with AVX2 and a graphics card with Vulkan 1.3; movies need the system's FFmpeg.

Windows: nothing new. An update compiles the game again.

## v0.1.0

The first release of Alph, *Pikmin 3 Deluxe* as a native Windows program.

**You need your own copy of the game, with update 1.1.3.** Unpack the zip, start `Alph.exe`, choose your copy: Alph builds the game on your PC, once, and starts it. No game files are included, and what gets built is for your own use.

- 60, 90, 120, 144 or any other frame rate, every frame run by the game's own code
- Aspect ratios from 16:9 to 32:9
- Keyboard and mouse with the throw cursor on the mouse, controllers with motion sensors and touchpad, everything rebindable, with matching button pictures
- Moving the squad freely, as in Pikmin 1 and 2
- Online co-op for two, each with a whole screen
- Shaders prepared ahead of play
- Works with [RecompLauncher](https://recomplauncher.com)

This is an early version: the bosses, the ending and the Side Stories were not played yet. The [README](https://github.com/tisquantum/alph#status) lists what is known to be missing.

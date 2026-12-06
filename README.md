<p align="center">
  <img src="docs/images/banner.png" alt="Raven Claw: a native Windows port of the arcade game Halo: Fireteam Raven (v3.11)">
</p>

<p align="center">
  <img alt="Windows 10 and 11, 64-bit" src="https://img.shields.io/badge/Windows-10%20%7C%2011%20x64-1e2634?style=flat-square">
  <img alt="Written in C and C++ with clang-cl" src="https://img.shields.io/badge/C%20%2F%20C%2B%2B-clang--cl-1e2634?style=flat-square">
  <img alt="Online co-op" src="https://img.shields.io/badge/online-co--op-e4342a?style=flat-square">
</p>

<p align="center">
  <a href="#installation">Installation</a> ·
  <a href="#controls">Controls</a> ·
  <a href="#the-f1-menu">F1 menu</a> ·
  <a href="#online-play">Online play</a> ·
  <a href="#troubleshooting">Troubleshooting</a> ·
  <a href="#how-it-works">How it works</a>
</p>

Raven Claw runs the Linux arcade build of **Halo: Fireteam Raven** (Raw Thrills, v3.11) natively on
Windows.

There is no source code to recompile. The arcade cabinet runs a 64-bit Linux program, and x86-64
code runs unchanged on a Windows PC; what differs is the operating system around it. Raven Claw is
a Windows program (`fireteam.exe`) that loads the game's Linux executable into its own process and
supplies every Linux library call the game makes (libc, threads, sockets, files, OpenGL, SDL,
FMOD, ...) as a function built on Win32. Nothing is emulated or translated at the instruction level.

In other words, Raven Claw is a compatibility layer, like Proton or Wine but in reverse and built for
one game. Proton runs Windows games on Linux by providing the Windows API on top of Linux; Raven
Claw runs this Linux arcade game on Windows by providing what it expects from Linux, and from the
cabinet's hardware, on top of Windows.

On top of running the game, it adds what a PC needs: mouse and controller input in place of the
cabinet's guns, a resizable window or fullscreen at any resolution, an in-game settings menu, and
online play with a friend.

> [!IMPORTANT]
> **No game files are included.** This repository contains only the loader; you need your own copy
> of the game. Halo is a trademark of Microsoft. This is an unofficial fan project, not affiliated
> with or endorsed by Microsoft, 343 Industries, Raw Thrills, Play Mechanix or the TeknoParrot
> project.

## Features

- **Runs natively** on Windows 10/11 (x64), with no virtual machine or Linux layer.
- **Mouse** aims and fires player 1's gun; a **game controller** drives player 2's.
- **Window, borderless window or fullscreen**, switchable while the game runs. The window can be
  resized or maximised at any time and the picture is scaled to fit, keeping its 16:9 shape.
- **Settings menu (F1)**, drawn over the game, which pauses while it is open: display, control
  rebinding, every one of the arcade operator's settings (free play, prices, volumes, ...), online
  play and the game's folders.
- **Online co-op**: host a game and send a friend a code; they join as player 2 with the game
  streamed to them, and don't need the game files.
- **Checkpoints** (experimental): F5 saves the game's whole state, F9 goes back to it.
- Skips the cabinet-only boot steps a PC can't pass (gun calibration, filesystem integrity test),
  and keeps the mouse inside the game while it has focus.

## Status

The game is playable: boot, attract mode, coin-up or free play, mission select, cutscenes and
gameplay, for two players.

Known limitations:

- Only the two-player mounted-gun cabinet is emulated (cabinet type 4, TeknoParrot's default
  setup). Players 3 and 4 and the IR-tracked gun cabinets are not.
- The game is made for 16:9 screens and won't start at an ultrawide resolution, so on a 21:9
  monitor it draws at 16:9 with black bars at the sides.

> [!NOTE]
> The attract screen shows *Factory Setup Has Not Been Completed* and *QR scanner not detected*.
> These are notices for the cabinet operator and don't stop the game. Factory setup can be done in
> the operator menu (F2, or **Open operator menu** in the F1 menu); the QR scanners and the
> cabinet's online features have no PC equivalent.

## What you need

- **Windows 10 or 11, 64-bit**, and a graphics card with OpenGL 3.3.
- **The game**: your own copy of the arcade game's v3.11 files, in the folder layout TeknoParrot
  uses: the folder that contains `pm\g7\halo\game`.
- **TeknoParrot's library files**: the `ElfLdr2\x64\libs` folder of a TeknoParrot install
  (TeknoParrot is free; see [Installation](#3-get-teknoparrots-library-files)). The game was built
  against the Linux C++ runtime in that folder, and it also has the Windows FMOD sound libraries the
  game needs. Raven Claw uses these files from it: `libstdc++.so.6` (TeknoParrot's copy is named
  `libstdc++.so.6.0.25`; either name works), `libgcc_s.so.1`, `liblapack.so.3`, `libblas.so.3`,
  `libgfortran.so.4`, `libquadmath.so.0`, `fmod64.dll` and `fmodstudio64.dll`, and `SDL2.dll` if
  there's none next to `fireteam.exe`.

> [!TIP]
> **Only joining a friend's online game?** You need none of the above, just the release zip: see
> [Just joining a friend's game](#just-joining-a-friends-game).

## Installation

These steps are for the release zip, `RavenClaw-win64.zip`. If you built Raven Claw yourself, use
your build folder (`build\RelWithDebInfo`) in place of the Raven Claw folder.

### 1. Unpack Raven Claw

Extract the zip to a folder of its own, for example `C:\Games\RavenClaw`, and run it from there,
not from inside the zip. The folder holds:

| File | What it is |
|---|---|
| `fireteam.exe` | Raven Claw: runs the game, or joins a friend's game |
| `SDL2.dll` | the SDL library (window, input and sound) |
| `fireteam.example.ini` | a settings file to copy |
| `QUICK START.txt`, `README.md` | instructions |

### 2. Find your game folder

The game folder is the one that contains the `pm` folder, with the game's Linux program at
`pm\g7\halo\game` inside it. Its name depends on where your copy came from and doesn't matter, and
it can be on any drive.

Raven Claw writes its log (`fireteam.log`) into the game's `pm\g7\halo` folder, and the game keeps
its own settings in `pm\g7\halo\env`, so the folder must not be read-only.

### 3. Get TeknoParrot's library files

Raven Claw doesn't run the game through TeknoParrot, but it needs the library files that come with
it (see [What you need](#what-you-need)).

1. Open TeknoParrot's download page, <https://teknoparrot.com/en/Home/Download>, and download the
   **TeknoParrot Installer** (the stable release). It is a zip.
2. Extract it to the folder TeknoParrot should live in, for example `C:\TeknoParrot`, and run the
   installer in it. It downloads TeknoParrot and its components into that folder.
3. When it has finished, open that folder and check that `ElfLdr2\x64\libs` exists and contains
   `libstdc++.so.6.0.25`, `libgcc_s.so.1`, `liblapack.so.3`, `fmod64.dll` and `fmodstudio64.dll`.
   If `ElfLdr2` isn't there, start `TeknoParrotUi.exe` in that folder and let it install its
   updates.

You don't need to add the game to TeknoParrot or start anything with it: Raven Claw only reads
these files. Leave the TeknoParrot folder where it is, since Raven Claw reads them every time it
starts.

### 4. Tell Raven Claw where both folders are

1. Run `fireteam.exe`.
2. The game isn't set up yet, so Raven Claw opens its menu (on the **Online** tab, for joining a
   friend's game) instead. Open the **Paths** tab:
   - next to the game folder, click **Browse...** and choose your game folder (step 2);
   - next to TeknoParrot's library folder, click **Browse...** and choose your TeknoParrot folder
     (step 3). Raven Claw finds `ElfLdr2\x64\libs` inside it.
3. When both lines say *Found*, click **Save and start the game**. The two folders are saved in
   `fireteam.ini` next to `fireteam.exe`, and the game starts.

<p align="center">
  <img src="docs/images/menu_paths.png" width="640" alt="The Paths tab before the game is set up: a Browse button for the game folder and one for TeknoParrot's folder, and Save and start the game">
</p>

> [!NOTE]
> Raven Claw isn't code-signed, so the first time you run it Windows may say *Windows protected
> your PC*. Click **More info**, then **Run anyway**.

> [!TIP]
> A folder inside the game folder (such as `pm`) works too, and so does the TeknoParrot folder
> itself: Raven Claw finds the right folder from there.

You can also write `fireteam.ini` yourself: copy `fireteam.example.ini` to `fireteam.ini` (if
Windows hides file extensions, make sure it doesn't end up as `fireteam.ini.ini`) and replace the
two example paths in it with your own. `root` is your game folder and `tplibs` is the
`ElfLdr2\x64\libs` folder inside your TeknoParrot folder, for example:

```ini
root=D:\Arcade\Halo Fireteam Raven
tplibs=C:\TeknoParrot\ElfLdr2\x64\libs
```

No quotes are needed, even when a path has spaces, brackets or parentheses.

### 5. Play

1. From now on `fireteam.exe` starts the game: a console window opens with the log, then the
   game's window. The game boots into attract mode in about 10 to 15 seconds.
2. Press **5** to insert a coin (or turn on free play in the F1 menu), then **Enter** to start, and
   aim and shoot with the mouse. **F1** opens the settings menu.

To change the folders later, use the **Paths** tab in the F1 menu. If you move the game or
TeknoParrot, `fireteam.exe` opens the menu again and the **Paths** tab says which folder it couldn't
find.

> [!NOTE]
> If Windows Firewall asks whether `fireteam.exe` may use the network, click **Allow**: online
> play needs it.

`root` can be left out when `fireteam.exe` is started with the game folder (or a folder inside it)
as the working directory. The paths can also be given on the command line: `--root <folder>`,
`--tplibs <folder>`, `--log <0-4>`.

### Just joining a friend's game

To play in someone else's online game you only need [step 1](#1-unpack-raven-claw). Run
`fireteam.exe`: on a PC where the game isn't set up, it opens straight to **Join a game**. Paste the
join code your friend sent and click **Join**. You don't need the game, TeknoParrot or a
`fireteam.ini`. If Windows warns that the program isn't recognised, or the firewall asks about
network access, answer as in steps 4 and 5. See [Online play](#online-play).

## Building from source

You need Visual Studio 2022 or newer with the **C++ Clang Compiler for Windows** component (in the
Visual Studio Installer, under *Desktop development with C++*). MSVC's own compiler can't be used:
every replacement function must use the Linux (System V) calling convention,
`__attribute__((sysv_abi))`, which only Clang supports on Windows.

```powershell
.\build.ps1            # RelWithDebInfo build: build\RelWithDebInfo\fireteam.exe
.\build.ps1 -Clean     # from scratch (keeps your fireteam.ini)
.\build.ps1 -Config Release
```

The script finds Visual Studio, loads its x64 build environment and builds with its CMake, Ninja
and `clang-cl`. To play, follow [Installation](#installation) from step 2, using the build folder as
the Raven Claw folder.

## Controls

| Control | Default | `bind_` name |
|---|---|---|
| Player 1 aim | mouse | |
| Player 1 trigger / reload / grenade | left / right / middle mouse button; Space / R / C | `trigger1`, `reload1`, `grenade1` |
| Player 2 aim | controller left stick (right stick for fine aim) | |
| Player 2 trigger / reload / grenade | A or RB / X / B or LB | `trigger2`, `reload2`, `grenade2` |
| Start player 1 / player 2 | Enter or 1 / 2 or controller Start | `start1`, `start2` |
| Coin | 5, Left Shift, controller Back (second coin slot: 6) | `coin1`, `coin2` |
| Test (operator menu) | F2 | `test` |
| Service | F3 | `service` |
| Volume up / down | Page Up / Page Down, keypad + / - | `volup`, `voldown` |
| Settings menu | F1 | |
| Save / load a checkpoint | F5 / F9 | |

Controls can be rebound in the F1 menu, or in `fireteam.ini` with `bind_<name>=` and a
comma-separated list of up to four inputs. An input is an SDL key name (`Return`, `Left Shift`,
`F2`, ...), `mouse1` to `mouse5` (left, middle, right, back, forward) or `pad_<button>` (`pad_a`,
`pad_start`, `pad_rightshoulder`, ...). `none` clears a control:

```ini
bind_coin1=Left Shift, 5
bind_reload1=mouse3, R
```

### Wii Remotes

A Wii Remote (or Wii Remote Plus) with a sensor bar works as a light gun. The first remote is player
1's gun, the second player 2's; their lights show which.

> [!WARNING]
> Wii Remote support is new and hasn't been tried with a real remote yet. Please open an issue with
> `fireteam.log` if yours doesn't connect or aim right.

1. Connect the remote: pair it in Windows' Bluetooth settings (press **1** and **2** on it together
   to make it visible), or use a Mayflash DolphinBar in mode 4. Raven Claw finds it within a few
   seconds, and keeps looking while it runs.
2. Put a sensor bar above or below the screen. Any Wii sensor bar works, including the DolphinBar's
   built-in one or a USB-powered one.
3. Calibrate: in the F1 menu's **Controls** tab, under **Wii Remotes**, click **Calibrate** next to
   the player, aim at the target that appears near the top-left of the picture and press **B**, then
   at the bottom-right one. The calibration is saved in `fireteam.ini`.

| Wii Remote | Does |
|---|---|
| point at the screen | aims |
| B (the trigger underneath) | fires |
| A | reloads |
| D-pad | throws a grenade |
| + | start |
| − | inserts a coin |
| Home | opens and closes the F1 menu |

A remote takes over its player's gun as soon as it sees the sensor bar; the mouse, keyboard and
controller keep working alongside it. In online play, the guest's first remote is their gun.

### Checkpoints

> [!WARNING]
> Experimental. Checkpoints have been tested in missions on one PC, without sound; they may still
> break the game in situations that weren't tested. If a load goes wrong, quit and start again.

The arcade game has no checkpoints, so Raven Claw adds its own: **F5** saves a checkpoint of the
whole game, at any moment, and **F9** puts the game back to that moment, as often as you like.
There is one checkpoint at a time (F5 again replaces it), and it lasts until you quit. A message at
the top of the picture confirms each one.

- A checkpoint is kept in a file in your temp folder (`%TEMP%\RavenClaw-checkpoint-*.bin`), not in
  memory, and Windows deletes it when the game exits. It only works in the game that saved it, so
  it can't be kept for another session. It needs up to about 3.5 GB of free disk space.
- The first save in a session writes the whole game (a few seconds' pause, depending on the
  disk); after that, saves and loads only write or read what changed, and take a fraction of a
  second.
- They don't work in the F1 menu (close it first), or for the guest in online play. When the host
  loads one, the guest's game jumps back too.

## The F1 menu

Press **F1** in the game to open the settings menu; F1 or Esc closes it. The game pauses while the
menu is open: the picture, the game's clock and the sound stand still until it closes.

<table>
  <tr>
    <td width="33%"><img src="docs/images/menu_display.png" alt="The Display tab: window, borderless window or fullscreen, window size, vsync, frame-rate cap and mouse options"></td>
    <td width="33%"><img src="docs/images/menu_controls.png" alt="The Controls tab: each cabinet control with its key, mouse and controller bindings"></td>
    <td width="33%"><img src="docs/images/menu_operator.png" alt="The Operator tab: insert coin, service credit, the operator menu, free play, prices and volumes"></td>
  </tr>
  <tr>
    <td align="center"><b>Display</b></td>
    <td align="center"><b>Controls</b></td>
    <td align="center"><b>Operator</b></td>
  </tr>
</table>

- **Display**: window, borderless window or fullscreen; the window's size; vsync and a frame-rate
  cap; hiding the Windows cursor; keeping the mouse inside the game. All of these apply
  immediately.
- **Controls**: click a binding and press a key, mouse button or controller button; right-click a
  binding to remove it; `+` adds one.
- **Operator**: **Insert coin**, **Service credit** and **Open operator menu** (the game's own
  operator menu, with diagnostics and factory setup); the common operator settings (free play,
  prices, coin values, volumes, subtitles, ...); and all 84 of the game's operator settings,
  grouped. These are the game's own settings, saved by the game into `pm\g7\halo\pmuser\adj` as
  soon as they change.
- **System**: pausing while the menu is open, skipping the integrity check, automatic gun
  calibration.
- **Online**: hosting a game for a friend, or joining one (see [Online play](#online-play)).
- **Paths**: the game folder and TeknoParrot's library folder, each with a **Browse...** button
  (in borderless and fullscreen modes the game is a normal window while the folder picker is open).
  **Save and restart the game** writes them to `fireteam.ini` and restarts the game.
- **Reset to title** (bottom right) ends the current game and goes back to the title screen, from
  anywhere, mid-mission included, in about 6 seconds. The game keeps running, so an online player
  stays connected.
- **Quit game** (bottom right) asks for confirmation, then closes the game. Closing the window also
  quits.

Display, control and system settings are saved to `fireteam.ini` when the menu closes. Comments and
any other lines in the file are kept.

### Display modes and resolution

- **Window**: a normal window of the size you choose, which can also be resized or maximised. A
  window too big for the screen with its title bar is shrunk to fit.
- **Borderless window**: a frameless window covering the monitor, at the monitor's resolution.
- **Fullscreen**: exclusive fullscreen at the monitor's resolution, so the display mode doesn't
  change.

The game picks its drawing resolution when it starts: the window size in Window mode, and in the
other modes the largest 16:9 size that fits the monitor (the monitor's own resolution on a 16:9
screen). Whatever the window does afterwards, that picture is scaled to fit, keeping its shape, and
aiming follows the scaled picture. A different resolution becomes the game's own at the next start.

While the game window has focus, the mouse is kept on the game's picture. It is free while the F1
menu is open, so the window can be moved or resized, and when you switch to another window.

## Online play

One player hosts: the game runs on their PC as usual, and the picture and sound are streamed to the
other player, whose gun and buttons are sent back and play as player 2. The other player only needs
`fireteam.exe` and `SDL2.dll` from the release zip, not the game.

<p align="center">
  <img src="docs/images/menu_online.png" width="640" alt="The Online tab while hosting: the join code with a Copy button, a box for the friend's reply code, and joining a friend's game instead">
</p>

**To host**: open the F1 menu, go to **Online** and click **Host an online game**. After a few
seconds a join code appears; click **Copy** and send it to your friend. When they join, the status
says *Player 2 is connected*. **Stop hosting** (or quitting) ends the session.

**To join**: on a PC where the game isn't set up, run `fireteam.exe`: it opens the online player
with **Join a game** ready. Paste the code and click **Join**. With the game set up, use the
**Join** box on the game's Online tab instead: it closes your game and opens the online player.
`fireteam.exe --join [code]` always opens the online player (joining at once when a code is
given). The online player has no console window; it logs to `fireteam_online.log` next to
`fireteam.exe`. Aim with the mouse or a controller's sticks; your usual controls (both player 1's
and player 2's bindings) work. The online player window has the same Display and Controls settings
as the game.

> [!CAUTION]
> A join code contains the host's internet address (encoded), and a reply code the guest's. Send
> them only to people you trust. Each time you host you get a new code, and an old one can't be
> used to join a later session.

> [!TIP]
> **Friend can't connect?** If nothing happens after a few seconds, their window shows a short
> **reply code**. They send it to you; paste it into **Friend's reply code** and click **Connect**.

How players reach each other, without a server:

- The host's router is asked to forward UDP port 47300 to the host's PC (UPnP, which most home
  routers allow; the forward is removed when hosting stops and expires after 4 hours anyway).
- If that isn't possible, the code carries the address the internet sees (found through a public
  STUN server). Some routers let a friend in this way, but most drop packets from someone the host
  hasn't sent anything to.
- **Reply code.** If the guest hasn't connected after a few seconds, its window shows a short
  *reply code* (`XXXX-XXXX-XXXX-XXXX`). The guest sends it back to the host, who pastes it into
  **Friend's reply code** on the Online tab and clicks **Connect**. Both PCs then send to each
  other, so each router sees the other player's packets as replies and lets them in ("UDP hole
  punching"). The guest keeps trying for 5 minutes, so there's time to send the code. This works
  with most home routers; it fails when a router gives the PC a different public port for each
  address it talks to (the log then says so). In that case the host has to forward UDP port 47300
  to their PC in the router.
- Players on the same network connect through the LAN address in the code.

The code also carries a secret, so only people you gave it to can join. The guest sees the game
slightly later than the host (encoding, the network and decoding), so aiming leads a little. The
host's graphics card encodes the video when it can (NVIDIA, AMD and Intel all provide an encoder),
otherwise Windows' software encoder does.

> [!NOTE]
> The stream is 1280x720 at 60 frames per second and about 10 Mbit/s, so the host needs that much
> upload bandwidth. A wired connection on the host helps most.

## Settings reference (`fireteam.ini`)

| Key | Default | Meaning |
|---|---|---|
| `root` | | the game folder (the one that contains `pm\g7\halo`) |
| `tplibs` | | TeknoParrot's `ElfLdr2\x64\libs` folder |
| `loglevel` | `2` | `0` errors, `1` warnings, `2` info, `3` debug, `4` trace |
| `windowed` | `1` | `1` = a window; `0` = exclusive fullscreen at the monitor's resolution |
| `borderless` | `0` | with `windowed=1`: a frameless window covering the monitor |
| `width`, `height` | `1920`, `1080` | size of a framed window, which is also the resolution the game draws at in it |
| `vsync` | `1` | `1` on, `0` off, `-1` whatever the game asks for (it asks for off) |
| `fpscap` | `60` | frame-rate limit, `0` = none (some drivers ignore vsync for windowed OpenGL) |
| `hidecursor` | `1` | hide the Windows cursor over the game (the game draws its own crosshairs) |
| `lockmouse` | `1` | keep the mouse on the game's picture while the window has focus |
| `pausemenu` | `1` | pause the game while the F1 menu is open |
| `wiimote` | `1` | use Wii Remotes as light guns (see [Wii Remotes](#wii-remotes)) |
| `wiimote1_cal`, `wiimote2_cal` | | a remote's calibration, written by the F1 menu's **Calibrate** |
| `guncal` | `1` | apply the emulated guns' calibration and skip the calibration screen; `0` = calibrate in the game |
| `skipfiletest` | `1` | skip the boot-time filesystem integrity test, which always fails on a dump |
| `bind_<control>` | see [Controls](#controls) | replace a control's inputs |
| `args` | | extra command-line arguments passed to the game |

`fireteam.example.ini` has all of these with comments.

## Troubleshooting

- **The loader writes `fireteam.log`** into the game's `pm\g7\halo` folder. The game writes its own
  log to `pm\g7\halo\pmuser\gamelog.txt`. Start with these when something goes wrong.
- **The menu opens instead of the game**: Raven Claw couldn't find the game or TeknoParrot's
  files; the **Paths** tab says which, and lets you choose them again. `root` must be the folder
  that contains `pm\g7\halo\game`, and `tplibs` TeknoParrot's `ElfLdr2\x64\libs` folder.
- **"libstdc++.so.6 not found", "SDL2.dll not found" or "could not load ...fmod64.dll"**: `tplibs`
  must be TeknoParrot's `ElfLdr2\x64\libs` folder, with the files listed under
  [What you need](#what-you-need) (see [Installation](#3-get-teknoparrots-library-files)).
- **"unimplemented import called: <name>"**: the game called a Linux function this port doesn't
  provide yet. Please open an issue with the name and what you were doing. At log level 3 or higher
  every import that has no implementation is listed at startup.
- **Online play** logs to `fireteam.log` on the host and to `fireteam_online.log` next to
  `fireteam.exe` on the guest, including the frame rate, bitrate and ping every 10 seconds.
- **A friend can't connect**: the host's log says *no UPnP router found* when the router didn't
  open the port. Use the reply code (see [Online play](#online-play)); if that fails too, forward
  UDP port 47300 to the host's PC. The guest's log says *the host is sending to this PC* once the
  host's packets get through after a reply code, and *gave up* when it stops trying. Hosting and
  joining from the same network over the internet address doesn't work on most routers; use the
  join code as is (it carries the LAN address too).
- **A crash** writes the faulting address, the registers and the likely call stack to
  `fireteam.log`.

> [!WARNING]
> **"no usable H.264 video encoder" / "no H.264 video decoder"** in online play: Windows "N"
> editions ship without Media Foundation. Install Microsoft's Media Feature Pack.

## How it works

<details>
<summary><b>How the Linux game runs on Windows</b> (loading, calling conventions, SDL, OpenGL, cabinet I/O, FMOD, ...)</summary>

- **Fixed address.** `game` is a non-PIE executable linked at `0x400000`. Windows maps its own data
  there while a process starts up, so `fireteam.exe` relaunches itself suspended, reserves
  `0x400000-0x2500000` in the child, and then lets it run (`main.c`).
- **The HASP envelope.** The dump is the decrypted program with Sentinel's loader still attached.
  Its real imports live in a table of 36-byte records at `0x1f4d938`, and the GOT still holds
  addresses from the cabinet it was dumped on. `game.c` rebuilds every slot, as `halo.so`'s
  `parseStruct` does on Linux, and redirects the HASP dongle calls to `halo.so`'s existing
  emulation, as TeknoParrot does.
- **Linux libraries.** The game's own copies of `libstdc++.so.6`, `libgcc_s.so.1` and LAPACK
  (with BLAS, gfortran and quadmath) are loaded from TeknoParrot's folder by the built-in ELF
  loader (`elf.c`, `loader.c`), which handles relocations, symbol versions and TLS.
- **Calling convention.** Every replacement function is `SYSV` (`src/common.h`). Variadic functions
  (`printf`, `open`, `fcntl`, ...) use a naked stub that builds a System V `va_list`, because Clang
  refuses `va_start` in `sysv_abi` functions on Windows (`src/sysv_va.h`). The same `va_list`
  arrives from the game's `vprintf`-style calls.
- **Data layouts.** Linux `long` and `wchar_t` differ from Windows, and so do `struct stat`,
  `dirent`, `tm`, `addrinfo`, errno values, `open` flags and socket options. Each replacement
  translates them (`src/lx.h`).
- **Stack guard.** Windows has no Linux TLS segment, so the 9,591 `mov %fs:0x28, reg` /
  `xor %fs:0x28, reg` instructions are rewritten to read an absolute address below 2 GiB
  (`elf_patch_stack_guard`).
- **Stacks.** Linux code doesn't probe guard pages in order, so every game thread gets a fully
  committed stack.
- **SDL.** SDL 2.0.3 is linked into `game` statically, with X11 as its only real video backend.
  `game.c` patches the 23 SDL functions the game's own code calls (found by listing every call from
  outside SDL's code block into it, then matching each target against SDL 2.0.3's source) with
  jumps to `sdl.c`, which forwards them to a Windows `SDL2.dll`. SDL 2.x keeps its ABI stable, so
  events and enums need no translation; event types newer than 2.0.3 are filtered out. The game's
  SDL module looks inside SDL 2.0.3's joystick object, so it gets a small object with that layout
  around each `SDL2.dll` joystick.
- **OpenGL.** The OpenGL 1.1 functions the game links directly are wrapped in `shim/gl.c`.
  Everything GLEW looks up through `glXGetProcAddressARB` gets a thunk generated at runtime that
  converts System V arguments to the Microsoft convention. A thunk only needs to know which
  arguments are floating point; `gl_sigs.inc` lists that for all 2,948 GL functions (generated
  from Khronos' `glext.h` by `tools/gen_glsigs.py`).
- **Cabinet I/O.** The game reads its I/O through device modules (a table at `0x16f8380`: type,
  init, quit, `update(ms)`), enabled per cabinet type. For type 4 these are SDL (keyboard, mouse
  and joystick events) and RIO2, Raw Thrills' USB I/O board. `input.c` replaces the RIO2 module:
  every frame it fills the board's 32 switch slots the way the real module does, so the game's own
  input mappings turn them into TEST, coins, starts, gun buttons and gun positions. In a real
  cabinet the guns are potentiometers; here they report 0-1023 across the picture, and the
  matching calibration is applied through the game's own routine (`0x44bbc0`).
- **FMOD.** Each FMOD C++ method the game imports is forwarded to the equivalent function of
  FMOD's C API in TeknoParrot's Windows DLLs (`shim/fmod.c`). Sound and bank paths are translated,
  and the game's callbacks get Microsoft-convention trampolines.
- **Paths.** `/pm/...` maps to `<root>\pm\...`, and `/tmp` and `/home` map to `pm\g7\halo\env\...`.
  `/proc/cpuinfo`, `/proc/meminfo`, `/dev/urandom` and a few `/sys` files are generated
  (`src/vfs.c`).

</details>

<details>
<summary><b>What Raven Claw adds</b> (resizing, the settings menu, pausing, online play)</summary>

- **Resizing.** The game sizes its render targets once, from the window it creates, so it draws
  into an off-screen framebuffer of that size instead of the window (`vfb.c`), and the buffer-swap
  hook scales it into the window with a blit. Every GL call that names the window's framebuffer is
  redirected (`glBindFramebuffer(..., 0)`, `glDrawBuffer`/`glReadBuffer(GL_BACK)`, `glGetIntegerv`
  of the bindings, ...), `SDL_GetWindowSize` keeps returning the original size, and window resize
  events are dropped, so the game never notices. The buffer copies the window's format, including
  its sRGB encoding.
- **Settings menu.** Dear ImGui with its OpenGL3 and Win32 backends, drawn in the buffer-swap hook;
  its input comes from subclassing the game window's message handler. Operator settings are the
  game's two-level hash tables of values (`0x1cc3cc0`) and definitions (`0x1cc3e00`, with default,
  minimum, maximum and step); `adj.c` lists them and saves through the game's own `0x540770`. The
  integrity check is skipped through the game's own skip flag (`0x1766d98`).
- **Pausing.** While the menu is open the swap hook doesn't return to the game: it keeps presenting
  the game's last frame (still in the off-screen buffer) under the menu and handles window
  messages. The game's `CLOCK_MONOTONIC` and `CLOCK_REALTIME` stop meanwhile and afterwards run
  behind by the time paused (`shim/misc.c`), so the game sees no jump; FMOD's mixer is suspended.
  The menu's Insert coin and Service credit buttons let the game run until the button press is
  over. **Reset to title** presses the cabinet's TEST button for a second (the game ignores shorter
  presses), which opens the game's operator menu from anywhere, then SERVICE, the menu's Exit; the
  game then starts over from its title sequence (`input_reset_to_title` in `input.c`). Meanwhile
  the window and the online stream show a still of the picture from just before (`vfb_freeze`), so
  nobody sees the operator menu.
- **Checkpoints.** The game runs natively, so a checkpoint is a copy of the process's game state
  (`snapshot.c`): the game's heap (all of its `malloc`s, in one address range managed by dlmalloc,
  `gameheap.c`), its ELF images, its mappings, and each game thread's stack, registers (with the
  AVX state) and thread-local data. It is written to temp files that are deleted when the process
  ends. The heap is a page-for-page image, and its address range is reserved with write watch, so
  after the first save, a save writes only the pages written since the last save or load, and a
  load reads back only the pages written since the save. Saving waits, a frame at a time, until every game thread is
  somewhere all of its state is in that copy: in game code, in the heap or pthread code, or asleep
  in a wait. The pthread primitives are built on a futex whose state lives in that memory, so a
  thread can be restored in the middle of a wait. Loading copies it all back and replaces every
  game thread with a new Windows thread that takes over its stack and registers (a blocked thread
  can't be moved back in time in place); the old ones stay suspended. What the game holds outside
  its memory is kept in step: its clocks (wall, monotonic and CPU time) are set back; open files go
  back to where they were (files open at the save stay open until the next save); OpenGL objects,
  FMOD banks, event instances and sounds the game deletes stay alive until the next save, and the
  ones it creates after a save are deleted by a load.
- **Online play.** Each frame the game draws is scaled to 1280x720 on the GPU, read back, converted
  to NV12 and encoded to H.264 by a Media Foundation encoder (`mfcodec.cpp`) set up for streaming:
  low-latency mode, constant bitrate, no B-frames, a keyframe every 2 s and whenever the guest
  reports a loss. The sound is the final FMOD mix, taken by a pass-through DSP on the master
  channel group and sent as 48 kHz stereo PCM. Everything travels as UDP packets of at most 1200
  bytes (`stream.h`); video frames are split into fragments, and the guest skips decoding after a
  lost fragment until the next keyframe. The guest's position and buttons arrive about 60 times a
  second and are fed to the emulated I/O board as player 2 (`stream_host.cpp`, `input.c`). The
  guest (`stream_client.cpp`) is the same program without the game: an SDL window, Media
  Foundation's H.264 decoder, SDL audio with a small jitter buffer, and the F1 menu.

</details>

## Development

<details>
<summary><b>Source layout</b></summary>

```
src/main.c        launcher, configuration, startup sequence, crash reporter
src/elf.c         ELF64 loader: mapping, symbols, relocations, TLS, dl_iterate_phdr
src/loader.c      on-demand loading of Linux .so files (libstdc++, LAPACK, ...)
src/game.c        version-specific fixes for 3.11 (import table, HASP and SDL redirects, entry point)
src/sdl.c         SDL bridge to SDL2.dll, display modes, frame pacing, quitting, debug screenshots
src/vfb.c         off-screen buffer the game draws into, scaled to the window
src/input.c       emulated RIO2 I/O board, bindings, gun calibration, scripted input
src/overlay.cpp   F1 settings menu (Dear ImGui)
src/adj.c         the game's operator settings: list, read, write
src/netplay.c     online play transport: UDP, UPnP port forwarding, STUN, join and reply codes
src/stream_host.cpp    online play, host: frame capture, encoding, sending, player 2 input
src/stream_client.cpp  online play, guest: the --join window, decoding, sound, input
src/mfcodec.cpp   H.264 encoder and decoder (Media Foundation)
src/wiimote.c     Wii Remotes as light guns: HID, the IR camera, aiming, calibration, self-test
src/snapshot.c    checkpoints: saving and loading the game's whole state
src/gameheap.c    the game's heap (dlmalloc in one address range checkpoints can copy)
src/det.c         deterministic test mode (research for lockstep play, see below)
src/fmt.c         printf/scanf engines over a System V va_list
src/vfs.c         generated /proc, /sys and /dev files
src/gl_sigs.inc   argument classes of every OpenGL function (generated)
src/shim/*.c      libc, libm, pthread, sockets, dl, locale, GL, udev and FMOD replacements
res/fireteam.rc   embeds the icon in fireteam.exe (SDL gives it to the window too)
tools/elfinfo.py  dumps imports, relocations and init arrays of a section-less ELF
tools/xref.py     call and string cross-references for `game` (needs capstone)
tools/gen_glsigs.py  regenerates src/gl_sigs.inc from glext.h
tools/make_icon.ps1  draws res/fireteam.ico, the icon (claw slashes through a ring; -NoRing without it)
tools/make_banner.ps1  draws docs/images/banner.png (-Social <png>: GitHub's 1280x640 social preview)
docs/images/      the banner and the screenshots in this README
third_party/imgui Dear ImGui 1.93.1 (core, OpenGL3 and Win32 backends)
```

</details>

<details>
<summary><b>Debugging aids</b> (environment variables read by <code>fireteam.exe</code>)</summary>

- `FIRETEAM_SHOT=<seconds>` saves the back buffer to `pm\g7\halo\env\shot.bmp` at that interval
  (`FIRETEAM_SHOT_SEQ=1` numbers the files instead).
- `FIRETEAM_SCRIPT="<ms>:<control>[+|-],<ms>:aim=<x>,<y>,..."` presses and releases controls and
  moves player 1's gun (`aim2=` for player 2) at times after the first frame, for unattended tests.
  For example: `20000:test,20300:test-`.
- `FIRETEAM_INI=<path>` reads (and saves) another settings file instead of `fireteam.ini`, and
  `FIRETEAM_NOSOUND=1` opens no audio device (in the game and the online player), for unattended
  test runs.
- Online play: `FIRETEAM_HOST=1` starts hosting 15 s in (`FIRETEAM_HOST_SHOW=1` then opens the
  Online tab), `FIRETEAM_HOST_CODEFILE=<path>` writes the join code to a file,
  `FIRETEAM_LANONLY=1` uses neither the router nor STUN, `FIRETEAM_NOUPNP=1` leaves the router
  alone, `FIRETEAM_NOLAN=1` leaves the LAN address out of the code, and
  `FIRETEAM_HOST_REPLYFILE=<path>` takes a reply code from that file. The online player's
  `FIRETEAM_REPLY_FILE=<path>` writes its reply code to a file.
- Paths tab: `FIRETEAM_SETUP_SAVE=1` presses **Save and start the game** as soon as both folders
  are found, and `FIRETEAM_TEST_BROWSE=1` presses its first **Browse...** button once.
- `FIRETEAM_DET=<tag>` runs the game in a deterministic test mode: its clocks advance per frame,
  its random numbers and input are fixed, and every frame's picture is hashed into
  `pm\g7\halo\env\det_<tag>.txt`, so two runs can be compared frame by frame
  (`FIRETEAM_DET_SAVE=<frame>,...` also saves those frames). Written to find out whether two PCs
  could each run the game in lockstep; so far they can't: video playback and per-frame time
  budgets make even two runs on one PC drift apart.
- `FIRETEAM_INPUTPROBE=1` logs each input ID the game polls and dumps its input mapping table.
- `fireteam.exe --wiimote-selftest` checks the Wii Remote code without a remote: turning IR dots
  into an aim (with the remote rolled, a stray reflection, one light out of view), calibration,
  and reading buttons and the battery level from input reports.
- `FIRETEAM_OVERLAY_TAB=<0-5>` opens the F1 menu at startup on that tab (0 Display, 1 Controls,
  2 Operator, 3 System, 4 Online, 5 Paths).
- `FIRETEAM_ADJDUMP=1` logs every operator setting with its range 40 s in.
- `FIRETEAM_ADJSET=<group>/<name>=<value>`, `FIRETEAM_SAVECFG=1`, `FIRETEAM_TESTFS=1` and
  `FIRETEAM_TESTSIZE=<w>x<h>` exercise the menu's write paths 30 s in (set an operator setting,
  save `fireteam.ini`, switch to fullscreen and back, change the window size), and
  `FIRETEAM_TESTRESET=<seconds>` presses **Reset to title** that many seconds in.
- `FIRETEAM_TESTSNAP=<s>:save,<s>:load,...` saves and loads checkpoints at those times (seconds
  after the first frame), and `FIRETEAM_SNAPTRACE=1` traces checkpoints into
  `pm\g7\halo\snapshot_trace.txt`.

</details>

## Third-party code

- [Dear ImGui](https://github.com/ocornut/imgui) 1.93.1, MIT license, in `third_party/imgui`
  (see its `LICENSE.txt`).
- `src/gl_sigs.inc` is generated from the Khronos Group's `glext.h` (MIT license).
- [dlmalloc](https://gee.cs.oswego.edu/dl/html/malloc.html) 2.8.6 by Doug Lea, MIT-0 license, in
  `third_party/dlmalloc` (with a small change to allow `MORECORE` on Windows).
- The release zip includes `SDL2.dll`, the [Simple DirectMedia Layer](https://libsdl.org) 2.32.0
  library (zlib license).
- At run time the game also uses TeknoParrot's copies of FMOD and the Linux C++ runtime; none of
  them are included here.

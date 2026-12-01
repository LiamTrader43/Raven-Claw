# Raven Claw

A native Windows port of the Linux arcade build of **Halo: Fireteam Raven** (Raw Thrills, v3.11).

There is no source code to recompile. The cabinet runs a 64-bit Linux executable, and x86-64 code
runs unchanged on a Windows PC. What differs is the operating system around it. Fireteam is a
Windows program that loads the Linux `game` binary into its own process and supplies every Linux
library call the game makes (libc, pthreads, sockets, OpenGL, FMOD, ...) as a function built on
Win32. Nothing is emulated or translated at the instruction level.

You need your own dump of the game (the TeknoParrot `[TP]` release) and TeknoParrot's
`ElfLdr2\x64\libs` folder, which holds the 64-bit Linux C++ runtime the game was built against.

## Status

The game runs and is playable: boot, attract mode, coin-up, mission select, cutscenes and
gameplay, with the mouse as player 1's gun and a game controller as player 2's.

| Stage | State |
|---|---|
| Map `game` at 0x400000, relocate, rebuild the HASP envelope's 654-entry import table | done |
| Load the real Linux `libstdc++.so.6` / `libgcc_s.so.1` (C++ exceptions, iostreams, locale) | done |
| Patch the 9,591 `%fs:0x28` stack-guard reads (Windows has no Linux TLS segment) | done |
| HASP dongle calls redirected to `halo.so`'s existing emulation (same as TeknoParrot) | done |
| libc / pthread / sockets / files / time / locale / `/proc` replacements | done |
| Window + OpenGL 3.3 context: the game's 23 SDL calls redirected to TeknoParrot's `SDL2.dll` | done |
| OpenGL extensions: `glXGetProcAddressARB` returns generated thunks around the driver's functions | done |
| Cabinet I/O: emulated RIO2 board (buttons, coins, gun buttons, analog gun positions) | done |
| Gun calibration applied automatically for the emulated guns | done |
| FMOD 1.10 bridge to `fmod64.dll` / `fmodstudio64.dll` (59 C++ methods) | done |
| LAPACK: TeknoParrot's Linux `liblapack.so.3` (+ BLAS, gfortran) loaded by the ELF loader | done |

Known limitations:

- Only the two-player mounted-gun cabinet (cabinet type 4, TeknoParrot's default setup) is
  emulated. Players 3 and 4 and the IR-tracked gun cabinets are not.
- The attract screen shows "Factory Setup Has Not Been Completed" and "QR scanner not detected".
  These are cabinet-operator notices and don't stop the game; factory setup can be done in the
  operator menu (TEST). The QR scanners and online features have no PC equivalent.
- The game's filesystem integrity test always fails on a dump (the dumped `game` differs from the
  original and two cabinet scripts are missing), so it is skipped by default (`skipfiletest`).

## Build

Requirements: Visual Studio 2022 or newer with the **C++ Clang Compiler for Windows** component.
MSVC's `cl.exe` can't be used: every replacement function must use the Linux (System V) calling
convention, `__attribute__((sysv_abi))`, which only Clang supports on Windows.

```powershell
.\build.ps1            # RelWithDebInfo -> build\RelWithDebInfo\fireteam.exe
.\build.ps1 -Clean     # from scratch
```

## Run

Copy `fireteam.example.ini` to `fireteam.ini` next to `fireteam.exe`, then set:

```ini
root=C:\path\to\Halo Fireteam Raven (3.11)(2018)[Raw Thrills][TP]
tplibs=C:\path\to\TPBootstrapper\ElfLdr2\x64\libs
loglevel=2
```

Optional settings:

| Key | Default | Meaning |
|---|---|---|
| `windowed` | `1` | `1` = a window; `0` = exclusive fullscreen at the monitor's resolution |
| `borderless` | `0` | with `windowed=1`: a frameless window covering the monitor, at its resolution |
| `vsync` | `1` | `1` on, `0` off, `-1` whatever the game asks for (it asks for off) |
| `fpscap` | `60` | frame rate limit, `0` = none (some drivers ignore vsync for windowed OpenGL) |
| `width`, `height` | `1920`, `1080` | size of a (framed) window, which is also the resolution the game draws at; borderless and fullscreen use the monitor's resolution and the game draws at the largest 16:9 size that fits it |
| `guncal` | `1` | apply the emulated guns' calibration and skip the calibration screen; `0` = calibrate in the game |
| `hidecursor` | `1` | hide the Windows cursor over the game window (the game draws crosshairs) |
| `lockmouse` | `1` | keep the cursor on the game's picture while the window has focus (freed while the F1 overlay is open) |
| `skipfiletest` | `1` | skip the boot-time filesystem integrity test |
| `pausemenu` | `1` | the F1 settings overlay pauses the game while it is open |
| `bind_<control>` | see below | replace a control's inputs |

## Settings overlay

Press **F1** in the game for the settings overlay (F1 or Esc closes it). The game is paused while
it is open: picture, game clock and sound stand still until it closes (`pausemenu=0` turns this
off; the game then keeps running but doesn't receive the cabinet controls, so clicking in the
overlay doesn't shoot).

- **Display**: window (with a size), borderless window or fullscreen, vsync, frame-rate cap,
  cursor, keeping the mouse inside the game; all apply immediately. Borderless and fullscreen use the monitor's resolution, and the
  game draws at the largest 16:9 size that fits it (the monitor's own on a 16:9 screen; on a
  2560x1080 ultrawide, 1920x1080 with black bars at the sides: the game is made for 16:9 cabinets
  and doesn't start at ultrawide sizes). A framed window can also be resized or maximised. The game
  keeps drawing at the resolution it started with and the picture is scaled to fit (aiming follows
  the picture); a different resolution becomes the game's own at the next start. A window too big
  for the screen with its title bar is shrunk to fit.
- **Controls**: click a binding and press a key, mouse button or controller button; right-click a
  binding to remove it; `+` adds one.
- **Operator**: Insert coin, Service credit, and Open operator menu (the game's own TEST menu with
  diagnostics and factory setup), the common operator settings (free play, prices, coin values,
  volumes, subtitles, ...) and every one of the game's 84 operator adjustments, grouped. These are
  the game's own settings: changes are saved by the game into `pm\g7\halo\pmuser\adj` right away.
- **System**: pause while the overlay is open, skip the integrity check, automatic gun calibration.
- **Quit game** (bottom right) ends the game after a confirmation. Closing the window also quits;
  Esc doesn't.

Display, controls and system settings are written to `fireteam.ini` when the overlay closes
(comments and other lines in the file are kept).

## Controls

| Control | Default | `bind_` name |
|---|---|---|
| Test (operator menu, continue past boot screens) | F2 | `test` |
| Service | F3 | `service` |
| Volume up / down | Page Up / Page Down, keypad + / - | `volup`, `voldown` |
| Coin | 5, Left Shift, pad Back | `coin1` (`coin2`: 6) |
| Start player 1 / 2 | Enter or 1 / 2 or pad Start | `start1`, `start2` |
| Player 1 aim | mouse | |
| Player 1 trigger / reload / grenade | left / right / middle mouse; Space / R / C | `trigger1`, `reload1`, `grenade1` |
| Player 2 aim | game controller left stick (right stick for fine aim) | |
| Player 2 trigger / reload / grenade | A or RB / X / B or LB | `trigger2`, `reload2`, `grenade2` |

A binding is a comma-separated list of up to four inputs: SDL key names (`Return`, `Left Shift`,
`F2`), `mouse1`-`mouse5` (left, middle, right, back, forward), or `pad_<button>` (`pad_a`,
`pad_start`, `pad_rightshoulder`, ...). `none` clears a control. For example:

```ini
bind_coin1=Left Shift, 5
bind_reload1=mouse3, R
```

## Logs and debugging

The command-line options `--root`, `--tplibs` and `--log N` override the ini. The loader writes
`fireteam.log` into `pm\g7\halo`. The game writes its own log to `pm\g7\halo\pmuser\gamelog.txt`.
At log level 3 or higher, every import that is still unimplemented is listed at startup; calling
one stops the game with `unimplemented import called: <name>`.

Debugging aids, set as environment variables:

- `FIRETEAM_SHOT=<seconds>` saves the back buffer to `pm\g7\halo\env\shot.bmp` at that interval
  (`FIRETEAM_SHOT_SEQ=1` numbers the files instead).
- `FIRETEAM_SCRIPT="<ms>:<control>[+|-],<ms>:aim=<x>,<y>,..."` presses and releases controls and
  moves player 1's gun (`aim2=` for player 2) at times after the first frame, for unattended tests.
  For example: `20000:test,20300:test-`.
- `FIRETEAM_INPUTPROBE=1` logs each input ID the game polls and dumps its input mapping table.
- `FIRETEAM_OVERLAY_TAB=<0-3>` opens the overlay at startup on that tab.
- `FIRETEAM_INI=<path>` reads (and saves) another settings file instead of `fireteam.ini`, and
  `FIRETEAM_NOSOUND=1` opens no audio device, for unattended test runs.
- `FIRETEAM_ADJDUMP=1` logs every operator adjustment with its range 40 s in.
- `FIRETEAM_ADJSET=<group>/<name>=<value>`, `FIRETEAM_SAVECFG=1`, `FIRETEAM_TESTFS=1` and
  `FIRETEAM_TESTSIZE=<w>x<h>` exercise the overlay's write paths 30 s in (set an adjustment, save
  `fireteam.ini`, toggle fullscreen and back, change the resolution).

## How it works

- **Fixed address.** `game` is a non-PIE executable linked at `0x400000`. Windows maps its own data
  there while a process starts up, so `fireteam.exe` relaunches itself suspended, reserves
  `0x400000-0x2500000` in the child, and then lets it run (`main.c`).
- **The HASP envelope.** The dump is the decrypted program with Sentinel's loader still attached.
  Its real imports live in a table of 36-byte records at `0x1f4d938`, and the GOT still holds
  addresses from the cabinet it was dumped on. `game.c` rebuilds every slot, as `halo.so`'s
  `parseStruct` does on Linux.
- **Calling convention.** Every shim is `SYSV` (`src/common.h`). Variadic functions (`printf`,
  `open`, `fcntl`, ...) use a naked stub that builds a System V `va_list`, because Clang refuses
  `va_start` in `sysv_abi` functions on Windows (`src/sysv_va.h`). The same `va_list` arrives from
  the game's `vprintf`-style calls.
- **Data layouts.** Linux `long` and `wchar_t` differ from Windows, and so do `struct stat`,
  `dirent`, `tm`, `addrinfo`, errno values, `open` flags and socket options. Each shim translates
  them (`src/lx.h`).
- **Stack guard.** `mov %fs:0x28, reg` / `xor %fs:0x28, reg` are rewritten to read an absolute
  address below 2 GiB (`elf_patch_stack_guard`).
- **Stacks.** Linux code doesn't probe guard pages in order, so every game thread gets a fully
  committed stack.
- **SDL.** SDL 2.0.3 is linked into `game` statically, with X11 as its only real video backend.
  `game.c` patches the 23 SDL functions the game's own code calls (found by listing every call
  from outside SDL's code block into it, then matching each target against SDL 2.0.3's source) with
  jumps to `sdl.c`, which forwards them to a Windows `SDL2.dll`. SDL 2.x keeps its ABI stable, so
  events and enums need no translation; event types newer than 2.0.3 are filtered out.
- **OpenGL.** The 66 GL 1.1 functions the game links directly are wrapped in `shim/gl.c`.
  Everything GLEW looks up through `glXGetProcAddressARB` gets a thunk generated at runtime that
  converts System V arguments to the Microsoft convention. A thunk only needs to know which
  arguments are floating point; `gl_sigs.inc` lists that for all 2,948 GL functions (generated
  from Khronos' `glext.h` by `tools/gen_glsigs.py`).
- **Cabinet I/O.** The game reads its I/O through device modules (a table at `0x16f8380`: type,
  init, quit, `update(ms)`), enabled per cabinet type. For type 4 these are SDL (keyboard, mouse
  and joystick events) and RIO2, Raw Thrills' USB I/O board. `input.c` replaces the RIO2 module:
  every frame it fills the board's 32 switch slots the way the real module does, so the game's own
  input mappings turn them into TEST, coins, starts, gun buttons and gun positions. The guns are
  potentiometers in a real cabinet. Here they report 0-1023 across the window, and the matching
  calibration is applied through the game's own routine (`0x44bbc0`). The game's SDL module looks
  inside SDL 2.0.3's joystick object, so it gets a small object with that layout around each
  `SDL2.dll` joystick.
- **FMOD.** Each C++ method the game imports is forwarded to the equivalent function of FMOD's C
  API in TeknoParrot's Windows DLLs (`shim/fmod.c`). Sound and bank paths are translated, and the
  game's callbacks get Microsoft-convention trampolines.
- **Settings overlay.** Dear ImGui (`third_party/imgui`, v1.93.1, MIT) with its OpenGL3 and Win32
  backends, drawn in the SDL swap hook with the default framebuffer bound; input comes from
  subclassing the game window's message handler. Operator adjustments are the game's two-level hash
  tables of values (`0x1cc3cc0`) and definitions (`0x1cc3e00`, with default/min/max/step);
  `adj.c` enumerates them and saves through the game's own `0x540770`. The integrity check is
  skipped through the game's own skip flag (`0x1766d98`).
- **Resizing.** The game sizes its render targets once, from the window it creates, so it draws
  into an off-screen framebuffer of that size instead of the window (`vfb.c`), and the swap hook
  scales it into the window with a blit. Every GL call that names the window's framebuffer is
  redirected (`glBindFramebuffer(..., 0)`, `glDrawBuffer`/`glReadBuffer(GL_BACK)`,
  `glGetIntegerv` of the bindings, ...), `SDL_GetWindowSize` keeps returning the original size and
  window resize events are dropped, so the game never notices. The buffer copies the window's
  format, including its sRGB encoding.
- **Pausing.** While the overlay is open the swap hook doesn't return to the game: it keeps
  presenting the game's last frame (still in the off-screen buffer) under the overlay and handles
  window messages. The game's `CLOCK_MONOTONIC` and `CLOCK_REALTIME` stop meanwhile and afterwards
  run behind by the time paused (`shim/misc.c`), so the game sees no jump; FMOD's mixer is
  suspended. The overlay's Insert coin and Service credit buttons let the game run until the
  pulse is over.
- **Paths.** `/pm/...` maps to `<root>\pm\...`, and `/tmp` and `/home` map to `pm\g7\halo\env\...`.
  `/proc/cpuinfo`, `/proc/meminfo`, `/dev/urandom` and a few `/sys` files are generated
  (`src/vfs.c`).

## Layout

```
src/main.c        launcher, configuration, startup sequence, crash reporter
src/elf.c         ELF64 loader: mapping, symbols, relocations, TLS, dl_iterate_phdr
src/game.c        version-specific fixes for 3.11 (import table, HASP and SDL redirects, entry point)
src/sdl.c         SDL bridge to SDL2.dll, frame pacing, quit handling, debug screenshots
src/input.c       emulated RIO2 I/O board, bindings, gun calibration, scripted input
src/overlay.cpp   F1 settings overlay (Dear ImGui)
src/vfb.c         off-screen buffer the game draws into, scaled to the window
src/adj.c         the game's operator adjustments: list, read, write
src/loader.c      on-demand loading of Linux .so files (libstdc++, LAPACK, ...)
src/fmt.c         printf/scanf engines over a System V va_list
src/vfs.c         synthesised /proc, /sys and /dev files
src/gl_sigs.inc   argument classes of every OpenGL function (generated)
src/shim/*.c      libc, libm, pthread, sockets, dl, locale, GL, udev, FMOD replacements
tools/elfinfo.py  dumps imports, relocations and init arrays of a section-less ELF
tools/xref.py     call/string cross-references for `game` (uses capstone)
tools/gen_glsigs.py  regenerates src/gl_sigs.inc from glext.h
third_party/imgui Dear ImGui 1.93.1 (core + OpenGL3 and Win32 backends), MIT license
```

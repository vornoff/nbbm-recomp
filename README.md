# nbbm-recomp

A launcher for the arcade game *Ninja Baseball Bat Man* (Irem, 1993, World version) on Linux and Windows.

No game data is included. You need your own copy of the World ROM set (`nbbatman`).

> **Early status.** This is an experimental project at an early stage (version 0.1). It has seen little play
> by people so far. Expect rough edges: timing and sound are approximate, and settings or save state formats
> may change between versions. Bug reports are welcome; please include the message the launcher shows and
> the log file `translate.log` (see below).

## Features

- Start menu and in-game menu (Esc or F1; Back+Start or Guide on a gamepad).
- CRT shaders through librashader, with presets bundled: Sonkun, guest, crt-royale and more. Integer or fit scaling, aspect ratio, window or fullscreen, original 60.01 Hz for VRR displays or 60 Hz
  with vsync.
- Keyboard and gamepad mapping for up to four players; 2- or 4-player cabinet. The launcher's own keys
  (menu, save, load, slot, rewind, fast forward, fullscreen, screenshot) can be rebound as well (SETTINGS →
  CONTROLS → LAUNCHER KEYS); the keys below are the defaults.
- Save states (10 slots, F5 save, F8 load, F6/F7 slot), CONTINUE from the newest state.
- Rewind (hold R or R3), run-ahead (1–2 frames), fast forward (hold Tab), screenshots (F12).
- Cabinet settings (DIP switches): lives, difficulty, coins or free play, bonus rounds, demo sound.
- High scores are kept between sessions (not after loading a state, rewinding or practicing).
- Practice: start the game at any of the seven stages.

## Getting started (Linux)

1. Download `NBBMLauncher-<version>-x86_64.AppImage` and make it executable:
   `chmod +x NBBMLauncher-*.AppImage`.
2. Start it, open SETTINGS → ROM FOLDER and select the folder that holds your `nbbatman.zip`. The launcher
   finds the needed files by checksum in any zip of that folder, so other file names are fine.
3. Choose PLAY. The first start prepares the game, which takes about half a minute; the menu shows the
   progress.

Requirements: x86-64 Linux with OpenGL, `python3` and a C compiler available as `cc` (GCC or Clang). Most
distributions ship `python3`. A compiler comes with packages such as `gcc` (Fedora), `build-essential`
(Debian, Ubuntu) or `base-devel` (Arch). Everything else is inside the AppImage.

## Getting started (Windows)

1. Download `NBBMLauncher-<version>-windows-x64.zip` and unpack it into a folder of your choice.
2. Start `nbbm-launcher.exe`, open SETTINGS → ROM FOLDER and select the folder with your `nbbatman.zip`.
3. Choose PLAY. The first start prepares the game (about half a minute).

Requirements: 64-bit Windows 10 or 11 with OpenGL 3.3. Nothing has to be installed; everything needed is in
the package. Windows may ask for confirmation at the first start because the program is not signed.

The Windows package is portable: settings, the prepared game, save states, high scores and screenshots are
kept in the `user` folder next to `nbbm-launcher.exe` (`user\config`, `user\cache`, `user\data`; the same
names as in the table below). To uninstall, delete the folder.

## Where your data is stored (Linux)

| What | Location (default) | Notes |
| --- | --- | --- |
| Settings | `~/.config/nbbm-launcher/launcher.ini` | ROM folder, display, controls |
| Prepared game | `~/.cache/nbbm-launcher/game/` | about 30 to 50 MB |
| Log | `~/.cache/nbbm-launcher/translate.log` | output of the last preparation |
| Save states | `~/.local/share/nbbm-launcher/states/slotN.state` | one file per slot, with a picture |
| High scores | `~/.local/share/nbbm-launcher/hiscore.dat` | the game's score table |
| Screenshots | `~/.local/share/nbbm-launcher/screenshots/` | PNG |

`XDG_CONFIG_HOME`, `XDG_CACHE_HOME` and `XDG_DATA_HOME` move these folders as usual.

**Portable mode:** create a folder named like the AppImage plus `.home` next to it, for example
`NBBMLauncher-0.1.0-x86_64.AppImage.home`. Everything above is then kept inside that folder, so the launcher,
its settings, the prepared game and your save states can stay together, for example on a USB stick.

The prepared game is made from your ROM files. You can delete it at any time; it is created again on the next
start. Do not share it. Save states may not load after an update of the launcher; rewind history is kept in
memory only.

## Building from source

Requirements: Linux with GCC, GNU Make, Python 3 with Capstone 5, the SDL2 development files, curl and Rust
(cargo).

`make deps` (run by the other targets when needed) downloads Dear ImGui, miniz, ymfm, MAME's `irem_cpu.cpp`,
the Press Start 2P font and libretro's slang shaders at fixed versions, checks them against their SHA-256, and
builds librashader from source; everything goes to `build/deps/`.

- `make launcher` builds the launcher in `build/launcher/`;
- `make appimage` builds the AppImage;
- `make windows` cross-builds the Windows package (needs MinGW-w64, SDL2 for MinGW and the Rust target
  `x86_64-pc-windows-gnu`).

## Legal

This project contains no ROM data and no code from the game. You must own the original game to use it.
*Ninja Baseball Bat Man* is a trademark of its respective owner; this project is not affiliated with or
endorsed by it.

The project's own code is under the MIT License (`LICENSE`). Third-party parts and their licenses are listed
in [frontend/THIRD_PARTY.md](frontend/THIRD_PARTY.md).

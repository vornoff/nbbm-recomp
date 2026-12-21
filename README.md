# nbbm-recomp

Play the arcade game *Ninja Baseball Bat Man* (Irem, 1993, World version) on Linux and Windows. The game's
programs are statically recompiled to native code; the hardware around them is emulated (see
[Static recompilation and emulation](#static-recompilation-and-emulation)).

You bring your own copy of the World ROM set (`nbbatman`). No game data is included, and everything the
launcher builds stays on your computer.

![In-game menu](screenshots/ingame-menu-crt.png)

[Download](../../releases/latest) · [Getting started](#getting-started-linux) · [Online play](#online-play)

> **Early status.** This is an experimental project at an early stage (version 0.2). It has seen little play
> by people so far. Expect rough edges: timing and sound are approximate, and settings or save state formats
> may change between versions. Bug reports are welcome; please include the message the launcher shows and
> the log file `translate.log` (see below).

## Support

If you want to support the project, you can buy me a döner:

<p align="center">
  <a href="https://www.buymeacoffee.com/vornoff"><img src="https://img.buymeacoffee.com/button-api/?text=Buy%20me%20a%20d%C3%B6ner&amp;emoji=%F0%9F%A5%99&amp;slug=vornoff&amp;button_colour=941F29&amp;font_colour=FFF3D6&amp;font_family=Cookie&amp;outline_colour=000000&amp;coffee_colour=ffffff" alt="Buy me a döner" /></a>
</p>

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
- Online play with rollback for up to four players, by address or, for two players, by code (experimental).
- Updates from inside the launcher (UPDATES in the main menu), optionally checked automatically at startup.

![Game settings](screenshots/game-settings.png)

## Static recompilation and emulation

An emulator reads each game instruction while you play and works out what it does. This launcher does that
once, before you play: both programs of the board, the V33 main program and the encrypted V35 sound program,
are translated to C and compiled into native code for your computer. The launcher contains no code from the
game; the translation is made from your ROM files on the first start. No game instruction is interpreted while
the game runs. If the game ever reaches an address without compiled code, it stops with a message instead.

The hardware those programs talk to is still emulated: the video chip with its sprites and layers, the YM2151
FM chip and the sample playback, timers and interrupts, and the inputs. These models follow the original timing,
because the game depends on it.

## Online play

Online play is experimental and has not been tested widely yet. If something goes wrong, please open an issue
and say how you connected (address or code), how many players took part and which message the launcher showed.

PLAY ONLINE in the start menu plays the game with others over the network, with rollback so that the game
reacts to your own input at once. Up to four players can join; three or four need CABINET set to 4 PLAYERS
(GAME SETTINGS).

1. One player sets ROLE to HOST and chooses HOST GAME. The page shows this computer's address.
2. The others set ROLE to JOIN, type the host's address under HOST ADDRESS (or use PASTE ADDRESS) and choose
   JOIN GAME. Add `:port` when the host does not use port 7000.
3. When everyone has joined, the game starts on every computer. You play with your player 1 controls.

| Setting | What it does |
| --- | --- |
| CONNECT BY | ADDRESS (home network or forwarded port, up to 4 players) or CODE (2 players over the internet). |
| PLAYERS | How many players the host waits for. |
| PORT | UDP port of this computer, 7000 by default. |
| INPUT DELAY | Frames your input waits before it counts, 2 by default. More delay means fewer corrections. |

Everyone plays with the host's cabinet settings and the same launcher version. Save states, rewind, fast
forward, practice and high scores are off online. The in-game menu does not pause the game.

Two players can also connect over the internet without changing anything in the router: set CONNECT BY to
CODE.

1. The host chooses HOST GAME. After a moment the code is copied to the clipboard; send it to the other player,
   for example in a chat.
2. The other player copies that code, chooses JOIN WITH COPIED CODE and sends the answer code (also copied
   automatically) back.
3. The host copies the answer code and chooses PASTE ANSWER CODE. The game starts on both computers.

To find this computer's public address the launcher asks a STUN server (`stun.cloudflare.com`, setting
`net_stun` in `launcher.ini`); no game data goes there. If both routers block such connections, the code does
not connect: then the host forwards UDP port 7000 in the router and the others join by address.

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
`NBBMLauncher-0.2-x86_64.AppImage.home`. Everything above is then kept inside that folder, so the launcher,
its settings, the prepared game and your save states can stay together, for example on a USB stick.

The prepared game is made from your ROM files. You can delete it at any time; it is created again on the next
start. Do not share it. Save states may not load after an update of the launcher; rewind history is kept in
memory only.

## Building from source

Requirements: Linux with GCC, GNU Make, Python 3 with Capstone 5, the SDL2 development files, curl and Rust
(cargo).

`make deps` (run by the other targets when needed) downloads Dear ImGui, miniz, ymfm, MAME's `irem_cpu.cpp`,
GekkoNet, libjuice, the Press Start 2P font and libretro's slang shaders at fixed versions, checks them against their SHA-256, and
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

# Third-party code and data used by the launcher

## Neo Geo Launcher (MIT)

`neoui.h`, `neoui.cpp`, `fullscreen.h`, `fullscreen.cpp`, `platform.h`, `platform.c`, `netplay.h` and `netplay.c`
are adapted from Neo Geo Launcher, and so is `tools/update_launcher.py` (updates from GitHub releases); `tools/build_windows.sh` and `packaging/windows/` follow its Windows package. Parts of
`launcher.cpp` (picture path, librashader loading, preset browser, display, controls and in-game menu pages) and
the layout of `settings.h` follow its `present.cpp`, `gui.cpp`, `controls_ui.cpp` and `settings.h`.

    MIT License

    Copyright (c) 2026 Neo Geo Launcher contributors

    Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
    associated documentation files (the "Software"), to deal in the Software without restriction, including
    without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the
    following conditions:

    The above copyright notice and this permission notice shall be included in all copies or substantial
    portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT
    LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO
    EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
    IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
    USE OR OTHER DEALINGS IN THE SOFTWARE.

## Downloaded at build time (tools/fetch_deps.sh, not in this repository)

`make deps` fetches these at fixed versions (checked by SHA-256) into `build/deps/`:

| Part | License | Use |
| --- | --- | --- |
| Dear ImGui 1.93.1 | MIT | menu drawing |
| ymfm (commit ecae2f5) | BSD-3-Clause | FM synthesis, linked into the launcher |
| GekkoNet, GekkoLib only (commit 14cbd83), with zpp_bits | BSD-2-Clause; zpp_bits MIT | rollback for online play, linked into the launcher |
| libjuice (commit 933814f) | MPL-2.0 | online play by codes (ICE/STUN), linked into the launcher unchanged |
| MAME `src/mame/irem/irem_cpu.cpp` (tag mame0285) | BSD-3-Clause (Bryan McPhail) | opcode table of the encrypted sound CPU, shipped with the translator |
| miniz 3.1.2 | MIT | reading ROM zips, PNG screenshots |
| librashader 0.12.1 (built from source) | MPL-2.0 | slang shader presets, opened at run time |
| Press Start 2P (google/fonts) | SIL OFL 1.1 | menu font |
| libretro/slang-shaders | per file, see the generated `LICENSES.md` (GPL among them) | the shaders the bundled presets use |

## In this repository

| Part | License | Use |
| --- | --- | --- |
| `third_party/sonkun/` | crt-guest-advanced-hd presets | bundled CRT presets |
| `third_party/licenses/COPYING.GPL-2`, `COPYING.GPL-3` | licence texts | shipped with the shaders |

`tools/vendor_shaders.py` (adapted from Neo Geo Launcher, MIT) assembles the shader folder from both; it keeps
`LICENSES.md`, `SOURCE.txt` and the `COPYING.*` files next to the shaders.

## Bundled in the AppImage only (tools/build_appimage.sh)

| Part | License | Use |
| --- | --- | --- |
| Capstone Python binding with `libcapstone.so` | BSD-3-Clause | the translator decodes the main program |
| MAME `irem_cpu.cpp` and YMFM (see above) | BSD-3-Clause | opcode table, FM synthesis |
| SDL2 (and SDL3 behind sdl2-compat) | zlib | window, input, audio |

Their license files are copied to `usr/share/doc/nbbm-launcher/` in the image.

## Bundled in the Windows package only (tools/build_windows.sh)

| Part | License | Use |
| --- | --- | --- |
| Python embeddable package (python.org) | PSF License | runs the translator |
| Capstone Windows wheel with `capstone.dll` | BSD-3-Clause | the translator decodes the main program |
| TinyCC (built from source, `tcc.exe`, `libtcc.dll`, headers, runtime library) | LGPL-2.1 | compiles the translated game into `game.dll` |
| MinGW-w64 runtime (linked into `nbbm-launcher.exe`) | MinGW-w64 runtime licence (permissive), GCC runtime library exception | C/C++ runtime |
| the opcode table, YMFM, SDL2/SDL3 and librashader.dll | as above | as above |

Their license files are copied to `licenses\` in the package.

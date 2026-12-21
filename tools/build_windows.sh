#!/bin/sh
# Builds the portable Windows package NBBMLauncher-<version>-windows-x64.zip on Linux (cross build).
# Nothing has to be installed on the player's machine:
#
#   nbbm-launcher.exe, SDL2.dll (+ SDL3.dll behind sdl2-compat), librashader.dll
#   translator/        translate.py and its modules, the runtime headers, frontend/core.c, MAME's opcode table
#   python/            Python's official embeddable package with Capstone (decodes the main program)
#   tcc/               TinyCC: compiles the translated game into game.dll (about a second)
#   tools/             update_launcher.py: UPDATES in the main menu (run with the bundled Python)
#   shaders/, fonts/, licenses/, README.md
#
# Settings, save states, high scores and the translated game go to user\ inside the folder. No game data and
# no code derived from it is included: the launcher translates the game at the first start.
#
# Needs: x86_64-w64-mingw32-gcc/g++ and windres, SDL2 for MinGW (Fedora: mingw64-gcc-c++ mingw64-SDL2), a host
# C compiler, git, curl, pip (for the Capstone wheel), Rust with the x86_64-pc-windows-gnu target (librashader);
# TABLE and YMFM default to build/deps; everything else comes from tools/fetch_deps.sh too.
#   tools/build_windows.sh
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
VERSION="$(head -n1 "$ROOT/VERSION")"
TABLE="${TABLE:-$ROOT/build/deps/irem_cpu.cpp}"
YMFM="${YMFM:-$ROOT/build/deps/ymfm/src}"
DEPS="$ROOT/build/win-deps"
OBJ="$ROOT/build/win-obj"
PKG="$ROOT/build/win-pkg/NBBMLauncher"
OUT="$ROOT/build/NBBMLauncher-$VERSION-windows-x64.zip"
MINGW="${MINGW_ROOT:-/usr/x86_64-w64-mingw32/sys-root/mingw}"
PY_VERSION=3.15.2
TCC_COMMIT=79ba9908                  # TinyCC (mob branch, LGPL-2.1)
CAPSTONE_VERSION=5.0.7               # the version the translator is tested with
CC=x86_64-w64-mingw32-gcc CXX=x86_64-w64-mingw32-g++
mkdir -p "$DEPS" "$OBJ"
"$ROOT/tools/fetch_deps.sh" windows >/dev/null
FDEPS="$ROOT/build/deps"
[ -f "$YMFM/ymfm_opm.cpp" ] || { echo "missing YMFM sources in $YMFM (see README)" >&2; exit 1; }
[ -f "$TABLE" ] || { echo "missing $TABLE (MAME src/mame/irem/irem_cpu.cpp)" >&2; exit 1; }

# --- the launcher ---
IMGUI="$FDEPS/imgui" MINIZ="$FDEPS/miniz"
SDLF="$(PKG_CONFIG_LIBDIR="$MINGW/lib/pkgconfig" PKG_CONFIG_SYSROOT_DIR= pkg-config --cflags sdl2 2>/dev/null || echo "-I$MINGW/include/SDL2")"
FLAGS="-O2 -std=c++17 -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -DNBBM_VERSION=\"$VERSION\" -DNBBM_WITH_FM -DSDL_MAIN_HANDLED
       -DNOMINMAX -I$ROOT/frontend -I$IMGUI -I$IMGUI/backends -I$MINIZ -I$FDEPS/librashader $SDLF"
objs=""
build() {   # build <compiler> <source> <flags...>: compiles when the object is older than the source
    c="$1" src="$2"; shift 2
    o="$OBJ/$(echo "$src" | sed "s|^$ROOT/||; s|^$FDEPS/||; s|[/.]|_|g").o"
    # no build paths in the program (__FILE__ of assertions)
    [ "$o" -nt "$src" ] && [ "$o" -nt "$ROOT/VERSION" ] && [ "$o" -nt "$0" ] ||
        $c "$@" -ffile-prefix-map="$ROOT"=. -ffile-prefix-map="$FDEPS"=deps -c "$src" -o "$o"
    objs="$objs $o"
}
for f in launcher neoui settings romset fullscreen gamelib savestate; do
    build "$CXX" "$ROOT/frontend/$f.cpp" $FLAGS -Wall
done
for f in imgui imgui_draw imgui_tables imgui_widgets; do build "$CXX" "$IMGUI/$f.cpp" $FLAGS; done
for f in imgui_impl_sdl2 imgui_impl_opengl3; do build "$CXX" "$IMGUI/backends/$f.cpp" $FLAGS; done
build "$CC" "$MINIZ/miniz.c" -O2 -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -I"$MINIZ"
build "$CC" "$ROOT/frontend/platform.c" -O2 -Wall
build "$CXX" "$ROOT/frontend/fm_state.cpp" -O2 -std=c++17 -I"$YMFM"
build "$CXX" "$YMFM/ymfm_opm.cpp" -O2 -std=c++17 -I"$YMFM"
# online play: GekkoNet's GekkoLib (rollback) and libjuice (ICE), static as on Linux
GEKKO="$FDEPS/gekkonet" JUICE="$FDEPS/libjuice"
build "$CC" "$ROOT/frontend/netplay.c" -O2 -Wall -DNBBM_VERSION=\"$VERSION\" -DGEKKONET_STATIC -DJUICE_STATIC \
    -I"$GEKKO/include" -I"$JUICE/include" $SDLF
for f in "$GEKKO"/src/*.cpp; do
    build "$CXX" "$f" -O2 -std=gnu++20 -w -DGEKKONET_STATIC -DGEKKONET_NO_ASIO -I"$GEKKO/include" -I"$GEKKO/include/private" \
        -I"$GEKKO/thirdparty"
done
for f in "$JUICE"/src/*.c; do
    build "$CC" "$f" -O2 -w -DJUICE_STATIC -DNO_SERVER -DUSE_NETTLE=0 -DRELEASE=1 -DWIN32_LEAN_AND_MEAN -DNOMINMAX \
        -I"$JUICE/include" -I"$JUICE/include/juice"
done
# icon: the PNG inside an ICO container (Windows Vista and later read PNG icons)
python3 - "$ROOT/packaging/nbbm-launcher.png" "$OBJ/nbbm-launcher.ico" <<'PY'
import struct, sys
png = open(sys.argv[1], "rb").read()
w, h = struct.unpack(">II", png[16:24])
entry = struct.pack("<BBBBHHII", w % 256, h % 256, 0, 0, 1, 32, len(png), 6 + 16)
open(sys.argv[2], "wb").write(struct.pack("<HHH", 0, 1, 1) + entry + png)
PY
cp "$ROOT/packaging/windows/nbbm-launcher.manifest" "$ROOT/packaging/windows/nbbm-launcher.rc" "$OBJ/"
x86_64-w64-mingw32-windres "$OBJ/nbbm-launcher.rc" -O coff -o "$OBJ/resources.o"
# no console window; MinGW's runtime linked in, only SDL2.dll and system DLLs stay dynamic
$CXX -mwindows -static $objs "$OBJ/resources.o" "$MINGW/lib/libSDL2.dll.a" -lopengl32 -lwinmm -lws2_32 -lbcrypt -liphlpapi -o "$OBJ/nbbm-launcher.exe"
x86_64-w64-mingw32-strip "$OBJ/nbbm-launcher.exe"

# --- TinyCC for Windows, built from source (a Linux-hosted cross tcc compiles its runtime) ---
if [ ! -x "$DEPS/tcc-stage/tcc.exe" ]; then
    [ -d "$DEPS/tinycc" ] || git clone -q https://repo.or.cz/tinycc.git "$DEPS/tinycc"
    git -C "$DEPS/tinycc" checkout -q "$TCC_COMMIT"
    rm -rf "$DEPS/tcc-host" "$DEPS/tcc-win" && cp -r "$DEPS/tinycc" "$DEPS/tcc-host" && cp -r "$DEPS/tinycc" "$DEPS/tcc-win"
    (cd "$DEPS/tcc-host" && git clean -qfdx && ./configure >/dev/null && make -j"$(nproc)" cross-x86_64-win32 >/dev/null)
    (cd "$DEPS/tcc-win" && git clean -qfdx && \
     ./configure --targetos=WIN32 --cpu=x86_64 --cross-prefix=x86_64-w64-mingw32- --prefix=/ \
                 --config-predefs=no --config-bcheck=no --config-backtrace=no >/dev/null && \
     make -j"$(nproc)" XTCC="$DEPS/tcc-host/x86_64-win32-tcc" >/dev/null && \
     rm -rf "$DEPS/tcc-stage" && make install XTCC="$DEPS/tcc-host/x86_64-win32-tcc" DESTDIR="$DEPS/tcc-stage" >/dev/null)
fi

# --- Python's embeddable package and Capstone's Windows wheel (pure Python with its own capstone.dll) ---
PYZIP="$DEPS/python-$PY_VERSION-embed-amd64.zip"
[ -f "$PYZIP" ] || curl -fsSL -o "$PYZIP" "https://www.python.org/ftp/python/$PY_VERSION/python-$PY_VERSION-embed-amd64.zip"
WHEEL="$DEPS/capstone-$CAPSTONE_VERSION-py3-none-win_amd64.whl"
[ -f "$WHEEL" ] || pip download -q "capstone==$CAPSTONE_VERSION" --platform win_amd64 --only-binary=:all: --no-deps -d "$DEPS"

# --- assemble ---
rm -rf "$PKG" && mkdir -p "$PKG/translator/frontend" "$PKG/licenses" "$PKG/fonts" "$PKG/tcc" "$PKG/python" "$PKG/tools"
cp "$ROOT/tools/update_launcher.py" "$PKG/tools/"   # UPDATES in the main menu
cp "$OBJ/nbbm-launcher.exe" "$PKG/"
cp "$MINGW/bin/SDL2.dll" "$PKG/"
if strings "$MINGW/bin/SDL2.dll" | grep -q 'SDL3.dll'; then cp "$MINGW/bin/SDL3.dll" "$PKG/"; fi   # sdl2-compat
cp "$FDEPS/librashader-windows/librashader.dll" "$PKG/"
cp "$FDEPS/fonts/PressStart2P-Regular.ttf" "$FDEPS/fonts/OFL.txt" "$PKG/fonts/"
cp -R "$FDEPS/shaders" "$PKG/shaders"
# the translator: every module translate.py and samples.py import, and what the game library is built from
python3 - "$ROOT" "$PKG/translator" <<'PY'
import ast, os, shutil, sys
root, dest = sys.argv[1:]
todo, seen = ["translate.py", "samples.py"], set()
while todo:
    f = todo.pop()
    if f in seen:
        continue
    seen.add(f)
    for n in ast.walk(ast.parse(open(os.path.join(root, f)).read())):
        names = [a.name for a in n.names] if isinstance(n, ast.Import) else [n.module] if isinstance(n, ast.ImportFrom) and n.module else []
        for m in names:
            if os.path.exists(os.path.join(root, m.split(".")[0] + ".py")):
                todo.append(m.split(".")[0] + ".py")
for f in sorted(seen) + ["cpu.h", "board.h", "v35.h", "replay.h", "pcm.h", "audio.c", "frontend/core.c", "frontend/core.h"]:
    shutil.copy(os.path.join(root, f), os.path.join(dest, f))
PY
{ head -n1 "$TABLE" | grep -q "^// license:" || { echo "// license:BSD-3-Clause"; echo "// copyright-holders:Bryan McPhail"; echo "// From MAME src/mame/irem/irem_cpu.cpp"; }; cat "$TABLE"; } \
    > "$PKG/translator/irem_cpu.cpp"
cp "$DEPS/tcc-stage/tcc.exe" "$DEPS/tcc-stage/libtcc.dll" "$PKG/tcc/"
cp -r "$DEPS/tcc-stage/include" "$DEPS/tcc-stage/lib" "$PKG/tcc/"
rm -f "$PKG/tcc/lib/"*.o          # only for tcc's -b/-bt debugging options; they contain build paths
python3 - "$PYZIP" "$WHEEL" "$PKG/python" <<'PY'
import glob, os, sys, zipfile
pyzip, wheel, dest = sys.argv[1:]
zipfile.ZipFile(pyzip).extractall(dest)
with zipfile.ZipFile(wheel) as z:
    for n in z.namelist():
        if n.startswith("capstone/") and "/include/" not in n:
            z.extract(n, dest)
# the module path: the standard library, the translator and Capstone (python -I ignores PYTHONPATH)
pth, = glob.glob(os.path.join(dest, "python*._pth"))
zipname = os.path.basename(pth)[:-5] + ".zip"
open(pth, "w").write(f"{zipname}\n.\n../translator\n")
PY

# licences and notes
cp "$ROOT/README.md" "$PKG/"
cp "$ROOT/LICENSE" "$PKG/licenses/nbbm-launcher-LICENSE.txt"
cp "$ROOT/frontend/THIRD_PARTY.md" "$PKG/licenses/THIRD_PARTY.md"
notice() { [ -f "$2" ] && cp "$2" "$PKG/licenses/$1" || { echo "missing licence file: $2" >&2; exit 1; }; }
notice imgui-LICENSE.txt "$IMGUI/LICENSE.txt"
notice python-LICENSE.txt "$PKG/python/LICENSE.txt"
notice tinycc-COPYING-LGPL-2.1.txt "$DEPS/tinycc/COPYING"
python3 -c "import zipfile,sys; z=zipfile.ZipFile(sys.argv[1]); n=[x for x in z.namelist() if x.endswith('/LICENSE.TXT') or x.endswith('/LICENSE')][0]; open(sys.argv[2],'wb').write(z.read(n))" \
    "$WHEEL" "$PKG/licenses/capstone-LICENSE.txt"
[ -f "$(dirname "$YMFM")/LICENSE" ] && cp "$(dirname "$YMFM")/LICENSE" "$PKG/licenses/ymfm-LICENSE.txt"
for f in "$MINIZ"/LICENSE*; do [ -f "$f" ] && cp "$f" "$PKG/licenses/miniz-$(basename "$f").txt"; done
for d in mingw64-SDL2 mingw64-sdl2-compat mingw64-SDL3; do
    [ -f "/usr/share/licenses/$d/LICENSE.txt" ] && cp "/usr/share/licenses/$d/LICENSE.txt" "$PKG/licenses/${d#mingw64-}-LICENSE.txt"
done
notice librashader-LICENSE-MPL-2.0.md "$FDEPS/librashader/LICENSE.md"
notice gekkonet-LICENSE.txt "$FDEPS/gekkonet/LICENSE"
notice zpp_bits-LICENSE.txt "$FDEPS/gekkonet/thirdparty/zpp/LICENSE"
notice libjuice-LICENSE-MPL-2.0.txt "$FDEPS/libjuice/LICENSE"
# the MinGW-w64 runtime and GCC's C++ runtime (runtime library exception) are linked into nbbm-launcher.exe
# (and librashader.dll)
for f in COPYING3 COPYING.RUNTIME; do
    [ -f "/usr/share/licenses/mingw64-libstdc++/$f" ] && cp "/usr/share/licenses/mingw64-libstdc++/$f" "$PKG/licenses/gcc-runtime-$f.txt"
done
[ -f /usr/share/licenses/mingw64-winpthreads/COPYING ] && cp /usr/share/licenses/mingw64-winpthreads/COPYING "$PKG/licenses/winpthreads-COPYING.txt"
for f in COPYING DISCLAIMER DISCLAIMER.PD; do
    [ -f "/usr/share/licenses/mingw64-crt/$f" ] && cp "/usr/share/licenses/mingw64-crt/$f" "$PKG/licenses/mingw-w64-runtime-$f.txt"
done
cat > "$PKG/README.txt" <<TXT
NBBM Launcher $VERSION for Windows (64-bit)

Start nbbm-launcher.exe and choose the folder with the ROM set (nbbatman.zip) in the settings.
The first start prepares the game (about a minute); everything needed for this is included.
Everything stays in this folder: settings, save states, high scores and the prepared
game are kept in user\\. To uninstall, delete the folder. No game data is included.

Licences of the included components: licenses\\
TXT

# no game data and nothing generated from it may end up in the package
for f in main.c sound.c rom gfx samples sound.rom game.dll game.o libgame.so nbbatman.zip; do
    if find "$PKG" -name "$f" | grep .; then echo "error: game-derived file $f in the package" >&2; exit 1; fi
done
# nothing from this machine may end up in the package
fail=0
for pat in "$HOME" "$ROOT" "/home/$(id -un)"; do
    if grep -rIl --binary-files=text -F "$pat" "$PKG" 2>/dev/null | head -5 | grep .; then
        echo "error: '$pat' found in the files above" >&2; fail=1
    fi
done
[ "$fail" = 0 ] || exit 1

rm -f "$OUT"
(cd "$(dirname "$PKG")" && python3 -c "
import os, sys, zipfile
with zipfile.ZipFile(sys.argv[1], 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for root, _, files in os.walk('NBBMLauncher'):
        for f in sorted(files): z.write(os.path.join(root, f))
" "$OUT")
echo "$OUT"

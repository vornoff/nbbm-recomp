#!/bin/sh
# Builds NBBMLauncher-<version>-x86_64.AppImage (version from VERSION).
#
# Contents: the launcher, librashader, the bundled shader presets and font (tools/fetch_deps.sh, build/deps),
# the translator (translate.py and its modules, the runtime headers, frontend/core.c) with MAME's leagueman
# opcode table, and SDL2 (plus SDL3 when the system's SDL2 is sdl2-compat). No game data and no code derived from
# it: the launcher translates and compiles the game on the player's machine at the first start, which needs
# python3 and a C compiler (cc) there. OpenGL, X11/Wayland and libc come from the system.
#
# The result runs on systems with the same or a newer glibc than the build machine.
#
#   tools/build_appimage.sh        needs make, a C/C++ compiler, appimagetool; TABLE and YMFM default to build/deps
#   APPIMAGETOOL=/path/to/appimagetool TABLE=/path/to/irem_cpu.cpp tools/build_appimage.sh
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
APPDIR="$ROOT/build/AppDir"
VERSION="$(head -n1 "$ROOT/VERSION")"
OUT="$ROOT/build/NBBMLauncher-$VERSION-x86_64.AppImage"
TOOL="${APPIMAGETOOL:-$(command -v appimagetool || true)}"
TABLE="${TABLE:-$ROOT/build/deps/irem_cpu.cpp}"
YMFM="${YMFM:-$ROOT/build/deps/ymfm/src}"
DEPS="$ROOT/build/deps"

"$ROOT/tools/fetch_deps.sh" >/dev/null
make -C "$ROOT" YMFM="$YMFM" launcher >/dev/null
rm -rf "$APPDIR"
BIN="$APPDIR/usr/bin" LIB="$APPDIR/usr/lib" SHARE="$APPDIR/usr/share/nbbm-launcher"
DOC="$APPDIR/usr/share/doc/nbbm-launcher"
mkdir -p "$BIN" "$LIB/nbbm-launcher" "$SHARE/fonts" "$SHARE/translator/frontend" "$DOC"
cp "$ROOT/build/launcher/nbbm-launcher" "$BIN/"
strip --strip-debug "$BIN/nbbm-launcher"   # keep the exported symbols (FM synthesis) the game library links to
cp "$DEPS/librashader/librashader.so" "$LIB/nbbm-launcher/"
cp "$DEPS/fonts/PressStart2P-Regular.ttf" "$DEPS/fonts/OFL.txt" "$SHARE/fonts/"
cp -R "$DEPS/shaders" "$SHARE/shaders"
mkdir -p "$SHARE/tools" && cp "$ROOT/tools/update_launcher.py" "$SHARE/tools/"   # UPDATES in the main menu

# the translator: every module translate.py and samples.py import, and what the game library is built from
python3 - "$ROOT" "$SHARE/translator" <<'PY'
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
# Capstone's Python binding (BSD-3-Clause; pure Python with its own libcapstone.so, so any Python 3 can load it):
# the translator decodes the main program with it
CAPSTONE="$(python3 -c 'import capstone, os; print(os.path.dirname(capstone.__file__))')"
mkdir -p "$SHARE/python"
cp -R "$CAPSTONE" "$SHARE/python/capstone"
rm -rf "$SHARE/python/capstone/__pycache__" "$SHARE/python/capstone/include"
for f in "$(dirname "$CAPSTONE")"/capstone-*.dist-info/LICENSE*; do [ -f "$f" ] && cp "$f" "$DOC/capstone-$(basename "$f")"; done
# MAME's opcode table for the encrypted sound CPU (BSD-3-Clause); the parser ignores the comment lines
[ -f "$TABLE" ] || { echo "missing $TABLE (MAME src/mame/irem/irem_cpu.cpp)" >&2; exit 1; }
{ head -n1 "$TABLE" | grep -q "^// license:" || { echo "// license:BSD-3-Clause"; echo "// copyright-holders:Bryan McPhail"; echo "// From MAME src/mame/irem/irem_cpu.cpp"; }; cat "$TABLE"; } \
    > "$SHARE/translator/irem_cpu.cpp"

# SDL2 (and SDL3 behind sdl2-compat): copied from the build system
sdl2="$(ldd "$BIN/nbbm-launcher" | awk '/libSDL2-2.0.so.0/ {print $3}')"
[ -n "$sdl2" ] || { echo "libSDL2 not found" >&2; exit 1; }
cp -L "$sdl2" "$LIB/libSDL2-2.0.so.0"
if strings "$sdl2" | grep -q 'libSDL3.so.0'; then
    sdl3="$(ldconfig -p | awk '/libSDL3.so.0 .*x86-64/ {print $NF; exit}')"
    [ -n "$sdl3" ] || { echo "sdl2-compat needs libSDL3.so.0" >&2; exit 1; }
    cp -L "$sdl3" "$LIB/libSDL3.so.0"
fi

# desktop integration and notices
cp "$ROOT/packaging/AppRun" "$APPDIR/AppRun"
cp "$ROOT/packaging/nbbm-launcher.desktop" "$ROOT/packaging/nbbm-launcher.png" "$APPDIR/"
mkdir -p "$APPDIR/usr/share/applications" "$APPDIR/usr/share/icons/hicolor/256x256/apps"
cp "$ROOT/packaging/nbbm-launcher.desktop" "$APPDIR/usr/share/applications/"
cp "$ROOT/packaging/nbbm-launcher.png" "$APPDIR/usr/share/icons/hicolor/256x256/apps/"
cp "$ROOT/README.md" "$ROOT/LICENSE" "$ROOT/frontend/THIRD_PARTY.md" "$DOC/"
notice() { [ -f "$2" ] && cp "$2" "$DOC/$1" || { echo "missing licence file: $2" >&2; exit 1; }; }
notice imgui-LICENSE.txt "$DEPS/imgui/LICENSE.txt"
notice librashader-LICENSE.md "$DEPS/librashader/LICENSE.md"
notice miniz-LICENSE "$DEPS/miniz/LICENSE"
notice gekkonet-LICENSE "$DEPS/gekkonet/LICENSE"
notice zpp_bits-LICENSE "$DEPS/gekkonet/thirdparty/zpp/LICENSE"
notice libjuice-LICENSE-MPL-2.0 "$DEPS/libjuice/LICENSE"
if [ -f "$(dirname "$YMFM")/LICENSE" ]; then cp "$(dirname "$YMFM")/LICENSE" "$DOC/ymfm-LICENSE"; fi
for n in SDL2 sdl2-compat SDL3; do
    for f in /usr/share/licenses/$n/LICENSE* /usr/share/doc/libsdl*/copyright; do [ -f "$f" ] && cp "$f" "$DOC/$n-$(basename "$f")"; done
done
# font licence and shader licences are installed next to the font and shaders

# no game data and nothing generated from it may end up in the image
for f in main.c sound.c rom gfx samples sound.rom libgame.so nbbatman.zip; do
    if find "$APPDIR" -name "$f" | grep .; then echo "error: game-derived file $f in the image" >&2; exit 1; fi
done
# nothing from this machine may end up in the image: home folder, user name, source location
fail=0
for pat in "$HOME" "$ROOT" "/home/$(id -un)"; do
    if grep -rIl --binary-files=text -F "$pat" "$APPDIR" 2>/dev/null | head -5 | grep .; then
        echo "error: '$pat' found in the files above" >&2; fail=1
    fi
done
[ "$fail" = 0 ] || exit 1

if [ -z "$TOOL" ]; then
    echo "AppDir ready: $APPDIR (appimagetool not found; set APPIMAGETOOL to pack it)" >&2
    exit 2
fi
rm -f "$OUT"
ARCH=x86_64 VERSION="$VERSION" "$TOOL" --no-appstream "$APPDIR" "$OUT"
echo "$OUT"

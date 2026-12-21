#!/bin/sh
# Downloads and prepares the third-party parts of the launcher in build/deps/ (pinned versions, checked by
# SHA-256). Nothing of this is in the repository; see frontend/THIRD_PARTY.md for the licences.
#
#   build/deps/imgui/          Dear ImGui (MIT)
#   build/deps/miniz/          miniz (MIT)
#   build/deps/fonts/          Press Start 2P (SIL OFL 1.1)
#   build/deps/shaders/        the bundled slang presets (tools/vendor_shaders.py; libretro/slang-shaders)
#   build/deps/ymfm/           ymfm (BSD-3-Clause), the YM2151 (FM) synthesis
#   build/deps/irem_cpu.cpp    MAME's src/mame/irem/irem_cpu.cpp (BSD-3-Clause): the sound CPU's opcode table
#   build/deps/gekkonet/       GekkoNet's GekkoLib (BSD-2-Clause, with zpp_bits, MIT): rollback for online play
#   build/deps/libjuice/       libjuice (MPL-2.0): ICE/STUN for online play by codes
#   build/deps/librashader/    librashader.h and librashader.so (MPL-2.0), built from source with cargo
#   build/deps/librashader-windows/librashader.dll   with "windows" as argument (MinGW cross build)
#
# Needs curl, unzip, tar, python3; for librashader Rust (cargo), for the Windows library also the Rust target
# x86_64-pc-windows-gnu and MinGW-w64. Each part is skipped when it is already there.
#   tools/fetch_deps.sh [windows]
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEPS="$ROOT/build/deps"
DL="$DEPS/downloads"
mkdir -p "$DL"

IMGUI_VERSION=1.93.1
IMGUI_SHA256=ab054563b427b32d3096a1bd975813d355aaabecfeb537f13cfda9d1dedfe2af
MINIZ_VERSION=3.1.2
MINIZ_SHA256=f0446d863f9c19926ad9483c523fdc42e42b8d4a6a431d27e09d49c79a140d9a
FONTS_COMMIT=main
SLANG_COMMIT=5abc83746610d90cced73d6fbe66538a2335fee1
SLANG_SHA256=1729b3c42eecda83747d02b32716aa4b3a6f91726ae2c0925b2dd9a7c46b8bf9
YMFM_COMMIT=ecae2f5e6ff2a1d35f0bf062b4ec0f019e31ee26
YMFM_SHA256=41e090d315d7f7eb7bb6ddeccfd8c661f4837e9170329885e36c7daf014ca72b
MAME_TAG=mame0285
IREM_CPU_SHA256=ec10edd0116e39793ee4b27af3fec5d8506f0af12bbf443d29fbd588c055410c
GEKKONET_COMMIT=14cbd83db794049fab0ab7940d83345298117b7d
GEKKONET_SHA256=3138dbbce69f37125b544541ca4b174cf67ccddb7a200dad0e2a6ec488c344ba
LIBJUICE_COMMIT=933814f4ebf9cbe5546e705dafec9c72d12214c9
LIBJUICE_SHA256=4586912d94fe819ed1a1262d954895b350018f307f64e63712d10080ac568510
LIBRASHADER_VERSION=0.12.1
LIBRASHADER_SHA256=dfa1098ac5bda745bf0e0fc4797b0af441baaaae4b3c7f2982503d468cec9548

get() {   # get <url> <file> <sha256 or empty>
    [ -f "$DL/$2" ] || { curl -fsSL --retry 3 -o "$DL/$2.part" "$1" && mv "$DL/$2.part" "$DL/$2"; } || { echo "download failed: $1" >&2; exit 1; }
    if [ -n "$3" ]; then echo "$3  $DL/$2" | sha256sum -c - >/dev/null || { echo "checksum mismatch: $2" >&2; exit 1; }
    else echo "unpinned: $2 $(sha256sum "$DL/$2" | cut -d' ' -f1)" >&2; fi
}

if [ ! -f "$DEPS/imgui/imgui.h" ]; then
    get "https://github.com/ocornut/imgui/archive/refs/tags/v$IMGUI_VERSION.tar.gz" "imgui-$IMGUI_VERSION.tar.gz" "$IMGUI_SHA256"
    rm -rf "$DEPS/imgui" "$DEPS/imgui-$IMGUI_VERSION"
    tar -xzf "$DL/imgui-$IMGUI_VERSION.tar.gz" -C "$DEPS" && mv "$DEPS/imgui-$IMGUI_VERSION" "$DEPS/imgui"
fi

if [ ! -f "$DEPS/miniz/miniz.h" ]; then
    get "https://github.com/richgel999/miniz/releases/download/$MINIZ_VERSION/miniz-$MINIZ_VERSION.zip" "miniz-$MINIZ_VERSION.zip" "$MINIZ_SHA256"
    rm -rf "$DEPS/miniz" && mkdir -p "$DEPS/miniz"
    unzip -q "$DL/miniz-$MINIZ_VERSION.zip" -d "$DEPS/miniz"
fi

if [ ! -f "$DEPS/ymfm/src/ymfm_opm.cpp" ]; then
    get "https://github.com/aaronsgiles/ymfm/archive/$YMFM_COMMIT.tar.gz" "ymfm-$YMFM_COMMIT.tar.gz" "$YMFM_SHA256"
    rm -rf "$DEPS/ymfm" "$DEPS/ymfm-$YMFM_COMMIT"
    tar -xzf "$DL/ymfm-$YMFM_COMMIT.tar.gz" -C "$DEPS" && mv "$DEPS/ymfm-$YMFM_COMMIT" "$DEPS/ymfm"
fi

if [ ! -f "$DEPS/irem_cpu.cpp" ]; then
    get "https://raw.githubusercontent.com/mamedev/mame/$MAME_TAG/src/mame/irem/irem_cpu.cpp" "irem_cpu-$MAME_TAG.cpp" "$IREM_CPU_SHA256"
    cp "$DL/irem_cpu-$MAME_TAG.cpp" "$DEPS/irem_cpu.cpp"
fi

if [ ! -f "$DEPS/gekkonet/include/gekkonet.h" ]; then
    get "https://github.com/HeatXD/GekkoNet/archive/$GEKKONET_COMMIT.tar.gz" "gekkonet-$GEKKONET_COMMIT.tar.gz" "$GEKKONET_SHA256"
    rm -rf "$DEPS/gekkonet" "$DEPS/GekkoNet-$GEKKONET_COMMIT"
    tar -xzf "$DL/gekkonet-$GEKKONET_COMMIT.tar.gz" -C "$DEPS"
    # GekkoLib only, without its asio copy (the launcher brings its own UDP socket)
    mkdir -p "$DEPS/gekkonet/thirdparty"
    G="$DEPS/GekkoNet-$GEKKONET_COMMIT"
    mv "$G/GekkoLib/include" "$G/GekkoLib/src" "$DEPS/gekkonet/"
    mv "$G/GekkoLib/thirdparty/zpp" "$DEPS/gekkonet/thirdparty/"
    cp "$G/LICENSE" "$DEPS/gekkonet/LICENSE"
    rm -rf "$G"
fi

if [ ! -f "$DEPS/libjuice/include/juice/juice.h" ]; then
    get "https://github.com/paullouisageneau/libjuice/archive/$LIBJUICE_COMMIT.tar.gz" "libjuice-$LIBJUICE_COMMIT.tar.gz" "$LIBJUICE_SHA256"
    rm -rf "$DEPS/libjuice" "$DEPS/libjuice-$LIBJUICE_COMMIT"
    tar -xzf "$DL/libjuice-$LIBJUICE_COMMIT.tar.gz" -C "$DEPS"
    mkdir -p "$DEPS/libjuice"
    J="$DEPS/libjuice-$LIBJUICE_COMMIT"
    mv "$J/include" "$J/src" "$J/LICENSE" "$DEPS/libjuice/"
    rm -rf "$J"
fi

if [ ! -f "$DEPS/fonts/PressStart2P-Regular.ttf" ]; then
    mkdir -p "$DEPS/fonts"
    for f in PressStart2P-Regular.ttf OFL.txt; do
        curl -fsSL -o "$DEPS/fonts/$f" "https://raw.githubusercontent.com/google/fonts/$FONTS_COMMIT/ofl/pressstart2p/$f"
    done
fi

if [ ! -f "$DEPS/shaders/SOURCE.txt" ]; then   # written last
    get "https://github.com/libretro/slang-shaders/archive/$SLANG_COMMIT.tar.gz" "slang-shaders-$SLANG_COMMIT.tar.gz" "$SLANG_SHA256"
    rm -rf "$DEPS/slang-shaders-$SLANG_COMMIT"
    tar -xzf "$DL/slang-shaders-$SLANG_COMMIT.tar.gz" -C "$DEPS"
    python3 "$ROOT/tools/vendor_shaders.py" --slang-shaders "$DEPS/slang-shaders-$SLANG_COMMIT" --commit "$SLANG_COMMIT" \
        --out "$DEPS/shaders" --licences "$ROOT/third_party/licenses"
    rm -rf "$DEPS/slang-shaders-$SLANG_COMMIT"
fi

# librashader: the C API with only the OpenGL runtime. Build paths are remapped, so the library holds no
# local paths.
TARGET="${1:-}"
OUT="$DEPS/librashader${TARGET:+-$TARGET}"
LIB=librashader.so
[ "$TARGET" = windows ] && LIB=librashader.dll
if [ ! -f "$OUT/$LIB" ]; then
    get "https://github.com/SnowflakePowered/librashader/archive/refs/tags/librashader-v$LIBRASHADER_VERSION.tar.gz" \
        "librashader-$LIBRASHADER_VERSION.tar.gz" "$LIBRASHADER_SHA256"
    SRC="$DEPS/librashader-librashader-v$LIBRASHADER_VERSION"
    [ -d "$SRC" ] || tar -xzf "$DL/librashader-$LIBRASHADER_VERSION.tar.gz" -C "$DEPS"
    command -v cargo >/dev/null || { echo "cargo (Rust) is required for librashader" >&2; exit 1; }
    CH="${CARGO_HOME:-$HOME/.cargo}" RH="${RUSTUP_HOME:-$HOME/.rustup}"
    # rustc applies the last matching rule: general first, specific last
    RF="--remap-path-prefix=$HOME=/home --remap-path-prefix=$CH=/cargo --remap-path-prefix=$RH=/rustup --remap-path-prefix=$SRC=/librashader"
    mkdir -p "$OUT"
    if [ "$TARGET" = windows ]; then
        # the C++ runtime of librashader's shader compilers linked in: no libstdc++/libgcc DLLs needed
        STDCXX="$(dirname "$(x86_64-w64-mingw32-g++ -print-file-name=libstdc++.a)")"
        (cd "$SRC" && CARGO_TARGET_X86_64_PC_WINDOWS_GNU_LINKER=x86_64-w64-mingw32-gcc CXXSTDLIB_x86_64_pc_windows_gnu=static=stdc++ \
         RUSTFLAGS="$RF -C link-arg=-static -L native=$STDCXX" \
         cargo build --quiet --release --locked --target x86_64-pc-windows-gnu -p librashader-capi --lib \
             --no-default-features --features runtime-opengl)
        cp "$SRC/target/x86_64-pc-windows-gnu/release/librashader_capi.dll" "$OUT/$LIB"
        x86_64-w64-mingw32-strip --strip-unneeded "$OUT/$LIB" 2>/dev/null || true
    else
        (cd "$SRC" && RUSTFLAGS="$RF" cargo build --quiet --release --locked -p librashader-capi --lib \
             --no-default-features --features runtime-opengl)
        cp "$SRC/target/release/liblibrashader_capi.so" "$OUT/$LIB"
        strip --strip-unneeded "$OUT/$LIB" 2>/dev/null || true
    fi
    cp "$SRC/include/librashader.h" "$OUT/" 2>/dev/null || find "$SRC" -name librashader.h -path '*include*' -exec cp {} "$OUT/" \; -quit
    cp "$SRC/LICENSE.md" "$OUT/LICENSE.md" 2>/dev/null || true
fi
# the header is the same for every target; the Makefile and the Windows build read it from librashader/
mkdir -p "$DEPS/librashader"
[ -f "$DEPS/librashader/librashader.h" ] || cp "$OUT/librashader.h" "$DEPS/librashader/"
[ -f "$DEPS/librashader/LICENSE.md" ] || cp "$OUT/LICENSE.md" "$DEPS/librashader/"
echo "$DEPS"

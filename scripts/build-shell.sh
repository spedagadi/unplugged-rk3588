#!/bin/bash
# Cross-build the Unplugged shell for aarch64 against an arm64 sysroot and an
# extracted SDK prefix (libmpv, libzion_render, headers).
#
#   SYSROOT      arm64 sysroot        (default /home/builder/arm64-dev/sysroot)
#   SDK_PREFIX   extracted SDK prefix (default /home/builder/arm64-dev/sdk/arm64)
#   OUT          output dir           (default ./build)
#
set -eu
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
SYSROOT=${SYSROOT:-/home/builder/arm64-dev/sysroot}
SDK_PREFIX=${SDK_PREFIX:-/home/builder/arm64-dev/sdk/arm64}
OUT=${OUT:-$REPO/build}
CXX=${CXX:-aarch64-linux-gnu-g++}

[ -d "$SYSROOT/usr/include" ] || { echo "no sysroot at $SYSROOT (set SYSROOT)" >&2; exit 1; }
[ -d "$SDK_PREFIX/include" ] || { echo "no SDK prefix at $SDK_PREFIX (set SDK_PREFIX)" >&2; exit 1; }
command -v "$CXX" >/dev/null || { echo "no $CXX (install the aarch64 cross toolchain)" >&2; exit 1; }

mkdir -p "$OUT"
SRC="$OUT/src-shell"
rm -rf "$SRC"
cp -a "$REPO/native/shell" "$SRC"
mkdir -p "$OUT/render"
cp -a "$REPO/native/render/." "$OUT/render/"
cd "$SRC"

INC="-I$OUT/render -I$SDK_PREFIX/include \
 -I$SYSROOT/usr/include -I$SYSROOT/usr/include/SDL2 -I$SYSROOT/usr/include/cairo \
 -I$SYSROOT/usr/include/pango-1.0 -I$SYSROOT/usr/include/glib-2.0 \
 -I$SYSROOT/usr/lib/aarch64-linux-gnu/glib-2.0/include -I$SYSROOT/usr/include/libdrm \
 -I$SYSROOT/usr/include/harfbuzz -I$SYSROOT/usr/include/freetype2 \
 -I$SYSROOT/usr/include/fribidi -I$SYSROOT/usr/include/graphite2 \
 -I$SYSROOT/usr/include/aarch64-linux-gnu -I."
LF="-L$SYSROOT/usr/lib/aarch64-linux-gnu -L$SDK_PREFIX/lib -L$SDK_PREFIX/lib/aarch64-linux-gnu \
 -lSDL2 -lcairo -lpangocairo-1.0 -lpango-1.0 -lgobject-2.0 -lglib-2.0 -ljpeg \
 -l:libsqlite3.so.0 -lGLESv2 -lEGL -ldrm -lmpv -lzion_render -lpthread \
 -Wl,--allow-shlib-undefined \
 -Wl,-rpath,/opt/unplugged-sdk/arm64/lib \
 -Wl,-rpath,/opt/unplugged-sdk/arm64/lib/aarch64-linux-gnu"
SOURCES="unplugged_shell.cpp vp_engine.cpp ui_osd.cpp schema_dump.cpp \
capabilities.cpp router.cpp http_api.cpp config_store.cpp mpv_ipc.cpp \
bdmv_lang.cpp sub_place.cpp wifi.cpp catalog.cpp artwork.cpp facts.cpp ui.cpp \
info_card.cpp third_party/qrcodegen/qrcodegen.cpp"

$CXX -O2 -std=c++17 -pthread -o "$OUT/unplugged_shell" $SOURCES $INC $LF \
  > "$OUT/shell-build.log" 2>&1 || {
    grep -En 'error:|undefined reference|cannot find' "$OUT/shell-build.log" | head -20
    echo "Full build log: $OUT/shell-build.log" >&2
    exit 1
  }

file "$OUT/unplugged_shell"
sha256sum "$OUT/unplugged_shell"
echo "built -> $OUT/unplugged_shell"
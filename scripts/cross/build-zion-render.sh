#!/bin/bash
# Build libzion_render for aarch64 and install it into the SHARED cross SDK
# prefix with headers and a pkg-config file (mpv's vo_zion needs it).
# Run AFTER build-ffmpeg.sh/build-libplacebo.sh (they create $W/sdk/arm64),
# and BEFORE install-sdk-into-sysroot.sh. Validated 2026-11-30.
set -eu
S=${SYSROOT:-/home/builder/arm64-dev/sysroot}
W=${W:-/home/builder/cross}
PREFIX=$W/sdk/arm64
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
OUT=$W/render SYSROOT=$S bash "$REPO/scripts/build-render.sh" > "$W/zion-render.log" 2>&1 \
  || { tail -20 "$W/zion-render.log"; exit 1; }
mkdir -p "$PREFIX/lib" "$PREFIX/include" "$PREFIX/lib/pkgconfig"
install -m 755 "$W/render/libzion_render.so" "$PREFIX/lib/"
install -m 644 "$REPO/native/render/zion_render.h" "$REPO/native/render/info_bitmap.h" "$PREFIX/include/"
cat > "$PREFIX/lib/pkgconfig/zion_render.pc" <<EOF
prefix=$PREFIX
exec_prefix=\${prefix}
libdir=\${prefix}/lib
includedir=\${prefix}/include

Name: zion_render
Description: Zion fused renderer (DV compose, tone map, grade, post chain)
Version: 1.0.0
Libs: -L\${libdir} -lzion_render -lGLESv2
Cflags: -I\${includedir}
EOF
echo "ZION RENDER CROSS BUILD OK"
file "$W/render/libzion_render.so" | head -1
#!/bin/bash
# Build libzion_render.so for aarch64 (the renderer shared by the shell and
# vo_zion). No sources are modified; output lands in $OUT.
#
#   SYSROOT     arm64 sysroot with EGL/GLESv2/libdrm/zlib (default below)
#   OUT         output dir (default ./build)
#
set -eu
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
SYSROOT=${SYSROOT:-/home/builder/arm64-dev/sysroot}
OUT=${OUT:-$REPO/build}
CXX=${CXX:-aarch64-linux-gnu-g++}

[ -d "$SYSROOT/usr/include" ] || { echo "no sysroot at $SYSROOT (set SYSROOT)" >&2; exit 1; }
command -v "$CXX" >/dev/null || { echo "no $CXX (install the aarch64 cross toolchain)" >&2; exit 1; }

mkdir -p "$OUT"
SRC="$OUT/src-render"
rm -rf "$SRC"
cp -a "$REPO/native/render" "$SRC"
cp -a "$REPO/native/ml" "$SRC/../ml" 2>/dev/null || true
cd "$SRC"

CORE="fused_pass.cpp pq_lut.cpp zion_render.cpp yuv_input.cpp krig_pass.cpp \
scene_features.cpp auto_grade.cpp ../ml/ml_features.cpp ../ml/tone_spline.cpp \
../ml/plxgb.cpp ../ml/scene_state.cpp"
POST="nls_pass.cpp nls_geometry.cpp nls_bars.cpp sub_lift.cpp deband_pass.cpp \
mc_pass.cpp sdr_targets.cpp orchestrate.cpp render_types.cpp present_kms.cpp \
overlay_pass.cpp post_field.cpp"

$CXX -O2 -std=c++17 -pthread -fPIC -shared \
  -I"$SYSROOT/usr/include" -I"$SYSROOT/usr/include/libdrm" \
  -I"$SYSROOT/usr/include/aarch64-linux-gnu" -I. \
  -Wl,-soname,libzion_render.so \
  -o "$OUT/libzion_render.so" \
  $CORE $POST \
  -L"$SYSROOT/usr/lib/aarch64-linux-gnu" -lEGL -lGLESv2 -ldrm \
  "$SYSROOT/usr/lib/aarch64-linux-gnu/libz.a"

file "$OUT/libzion_render.so"
sha256sum "$OUT/libzion_render.so"
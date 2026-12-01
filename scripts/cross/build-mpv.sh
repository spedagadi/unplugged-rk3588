#!/bin/bash
# Cross-build mpv (with vo_zion + our 7 patches) for aarch64 on x86_64.
# Requires: FFmpeg + libplacebo cross-built (build-ffmpeg.sh,
# build-libplacebo.sh), libzion_render installed (build-zion-render.sh), and
# install-sdk-into-sysroot.sh already run. Validated 2026-11-30.
set -eu
S=${SYSROOT:-/home/builder/arm64-dev/sysroot}
W=${W:-/home/builder/cross}
IP=/opt/unplugged-sdk/arm64
SRC=$W/src
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
export PATH=$W/bin:$PATH
export PKG_CONFIG_SYSROOT_DIR=$S
export PKG_CONFIG_LIBDIR=$S/usr/lib/aarch64-linux-gnu/pkgconfig:$S/usr/share/pkgconfig
export PKG_CONFIG_PATH=$S$IP/lib/pkgconfig:$S$IP/lib/aarch64-linux-gnu/pkgconfig
mkdir -p $SRC
cd $SRC
if [ ! -d mpv ]; then
  curl -fsSL --retry 3 -o mpv.tar.gz \
    https://codeload.github.com/mpv-player/mpv/tar.gz/55d3feb45c3dda1afd02b3087d3463c57d6514f7
  tar xzf mpv.tar.gz
  mv mpv-* mpv
  cd mpv
  for p in "$REPO"/sdk/patches/mpv/*.patch; do
    echo "apply $(basename "$p")"; patch -p1 --batch -i "$p" || exit 1
  done
fi
cd $SRC/mpv
rm -rf build
meson setup build --cross-file "$W/aarch64.cross" --prefix="$IP" \
  -Dgpl=false \
  -Dx11=disabled -Dwayland=disabled -Ddmabuf-wayland=disabled -Degl-wayland=disabled \
  -Dvulkan=disabled -Dshaderc=disabled \
  -Dgbm=enabled -Ddrm=enabled -Degl-drm=enabled \
  -Dalsa=enabled -Dzlib=enabled \
  -Dpulse=disabled -Dpipewire=disabled -Djack=disabled -Dsndio=disabled \
  -Dvaapi=disabled -Dvdpau=disabled -Dcuda-hwaccel=disabled -Dcuda-interop=disabled \
  -Dcaca=disabled -Dlibbluray=disabled -Ddvdnav=disabled -Dlibarchive=disabled \
  -Duchardet=disabled -Dlua=disabled -Dzimg=disabled -Dsixel=disabled \
  -Djavascript=disabled -Drubberband=disabled -Dvapoursynth=disabled \
  -Dmanpage-build=disabled -Dhtml-build=disabled -Dpdf-build=disabled \
  > "$W/mpv-configure.log" 2>&1 || { tail -40 "$W/mpv-configure.log"; exit 1; }
ninja -C build -j"$(nproc)" > "$W/mpv-build.log" 2>&1 || { tail -60 "$W/mpv-build.log"; exit 1; }
DESTDIR=$S ninja -C build install > "$W/mpv-install.log" 2>&1 || { tail -25 "$W/mpv-install.log"; exit 1; }
echo "MPV CROSS BUILD OK"
file "$S$IP/bin/mpv" | head -1
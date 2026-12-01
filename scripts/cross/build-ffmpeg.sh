#!/bin/bash
# Cross-build FFmpeg-rockchip for aarch64 on x86_64. Validated 2026-11-30.
#   SYSROOT  arm64 sysroot (default below)   W  work dir   REPO  this checkout
set -eu
S=${SYSROOT:-/home/builder/arm64-dev/sysroot}
W=${W:-/home/builder/cross}
PREFIX=$W/sdk/arm64
SRC=$W/src
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
export PATH=$W/bin:$PATH
export PKG_CONFIG_SYSROOT_DIR=$S
export PKG_CONFIG_LIBDIR=$S/usr/lib/aarch64-linux-gnu/pkgconfig:$S/usr/share/pkgconfig
mkdir -p $SRC $PREFIX
cd $SRC
rm -rf ffmpeg-rockchip ffmpeg-rockchip-*
curl -fsSL --retry 3 -o ffmpeg-rockchip.tar.gz \
  https://codeload.github.com/nyanmisaka/ffmpeg-rockchip/tar.gz/e6fd228e1e2be00f9a4e1f003b287a72d252a55d
tar xzf ffmpeg-rockchip.tar.gz
mv ffmpeg-rockchip-* ffmpeg-rockchip
cd ffmpeg-rockchip
for p in "$REPO"/sdk/patches/ffmpeg-rockchip/*.patch; do
  echo "apply $(basename "$p")"; patch -p1 --batch -i "$p" || exit 1
done
# NOTE: no --sysroot here; a dev-only sysroot has no libc for the linker.
./configure \
  --prefix="$PREFIX" \
  --enable-cross-compile --arch=aarch64 --target-os=linux \
  --cross-prefix=aarch64-linux-gnu- \
  --enable-shared --disable-static \
  --enable-gpl --enable-version3 \
  --enable-rkmpp --enable-rkrga --enable-libdrm \
  --disable-doc --disable-debug \
  --extra-cflags="-I$S/usr/include" \
  --extra-ldflags="-L$S/usr/lib/aarch64-linux-gnu -Wl,-rpath-link,$S/usr/lib/aarch64-linux-gnu" \
  > configure.log 2>&1 || { tail -40 configure.log; exit 1; }
make -j"$(nproc)" > build.log 2>&1 || { tail -40 build.log; exit 1; }
make install > install.log 2>&1 || { tail -20 install.log; exit 1; }
echo "FFMPEG CROSS BUILD OK"
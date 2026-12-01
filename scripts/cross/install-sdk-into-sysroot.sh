#!/bin/bash
# Install the cross SDK prefix into the sysroot at the IMAGE path
# (/opt/unplugged-sdk/arm64), rewrite the .pc prefixes, and fix multiarch
# headers. Validated 2026-11-30.
#
# Why: PKG_CONFIG_SYSROOT_DIR rewrites every .pc path. With the prefix outside
# the sysroot, pkg-config emits -I<sysroot>/home/.../include and mpv cannot
# find libavutil/hwcontext.h. The prefix must live inside the sysroot.
set -eu
S=${SYSROOT:-/home/builder/arm64-dev/sysroot}
W=${W:-/home/builder/cross}
IP=/opt/unplugged-sdk/arm64
mkdir -p "$S/opt/unplugged-sdk"
rm -rf "$S$IP"
cp -a "$W/sdk/arm64" "$S$IP"
for pc in "$S$IP"/lib/pkgconfig/*.pc "$S$IP"/lib/aarch64-linux-gnu/pkgconfig/*.pc; do
  [ -f "$pc" ] || continue
  sed -i "s|^prefix=.*|prefix=$IP|" "$pc"
done
# multiarch config headers
for h in jconfig.h; do
  f=$(find "$S" -name "$h" -not -path "$S/usr/include/$h" | head -1)
  [ -n "$f" ] && cp -f "$f" "$S/usr/include/$h"
done
echo "prefix installed: $S$IP"
ls "$S$IP/lib/pkgconfig" | head
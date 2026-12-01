#!/bin/bash
#
# Build a flashable CM3588 SD image that already contains the Unplugged SDK
# and the Unplugged application.
#
#   ./build-image.sh <unplugged-sdk-arm64-*.tgz> <unplugged-app-arm64-*.tgz>
#
#   BOARD=ubuntu-noble-minimal-arm64   (default: desktopless)
#   BOARD=ubuntu-noble-desktop-arm64   (fallback; carries GNOME we never use)
#   VERSION=0.1.0                      the release the image reports
#   SKIP_KERNEL=1                      reuse an already-built kernel
#   SKIP_ROOTFS=1                      reuse the existing rootfs.img
#
# Stages:
#   1. rootfs   (extract the released images tarball's rootfs.img)
#   2. kernel   (sd-fuse build-kernel.sh)  -- custom rk_hdmirx + modules INTO
#                                              the rootfs; rootfs must exist first
#   3. bootargs (patch-dtbo.py)            -- mem=4G cma=512M in the SD overlay
#   4. overlay  (inject-rootfs.sh)         -- ssh, hostname, DHCP, hdmirx_hdr
#   5. SDK      (inject-sdk.sh)            -- pinned FFmpeg/libplacebo/mpv + defaults
#   6. app      (inject-app.sh)            -- shell, page, models, units, udev,
#                                             8821cu Wi-Fi module, release stamp
#   7. verify   (verify-image.sh, verify-app.sh) -- fail the build, not the card
#   8. image    (sd-fuse mk-sd-image.sh)   -- raw .img (NOT xz: etcher fails on xz)
#
# Run from WSL/Ubuntu as the `builder` user.  Stages 1 and 2 are slow (tens of
# minutes); 3-6 are minutes.  Re-running is safe: each stage is idempotent.
#
set -euo pipefail

SD_FUSE=${SD_FUSE:-/home/builder/cm3588/sd-fuse}
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
BOARD=${BOARD:-ubuntu-noble-minimal-arm64}
VERSION=${VERSION:-0.1.0}
SKIP_KERNEL=${SKIP_KERNEL:-0}
SKIP_ROOTFS=${SKIP_ROOTFS:-0}
ENABLE_SSH=${ENABLE_SSH:-1}

SDK_TGZ=${1:-}
APP_TGZ=${2:-}
[ -n "$SDK_TGZ" ] || { echo "usage: $0 <unplugged-sdk-arm64-*.tgz> <unplugged-app-arm64-*.tgz>" >&2; exit 2; }
[ -f "$SDK_TGZ" ] || { echo "no such artifact: $SDK_TGZ" >&2; exit 2; }
SDK_TGZ=$(cd "$(dirname "$SDK_TGZ")" && pwd)/$(basename "$SDK_TGZ")
[ -n "$APP_TGZ" ] || { echo "usage: $0 <unplugged-sdk-arm64-*.tgz> <unplugged-app-arm64-*.tgz>" >&2; exit 2; }
[ -f "$APP_TGZ" ] || { echo "no such artifact: $APP_TGZ" >&2; exit 2; }
APP_TGZ=$(cd "$(dirname "$APP_TGZ")" && pwd)/$(basename "$APP_TGZ")

[ -d "$SD_FUSE" ] || { echo "no sd-fuse tree at $SD_FUSE" >&2; exit 1; }
OSDIR=$SD_FUSE/$BOARD
[ -d "$OSDIR" ] || { echo "no board dir $OSDIR" >&2; exit 1; }

banner() { printf '\n\033[1m### %s\033[0m\n' "$*"; }

banner "0. inputs"
echo "  board:   $BOARD"
echo "  version: $VERSION"
echo "  sdk:     $SDK_TGZ"
echo "           $(sha256sum "$SDK_TGZ" | cut -d' ' -f1)"
echo "  app:     $APP_TGZ"
echo "           $(sha256sum "$APP_TGZ" | cut -d' ' -f1)"
echo "  sd-fuse: $SD_FUSE"

# ROOTFS FIRST. The kernel stage installs its modules INTO rootfs.img, so the
# rootfs has to exist before it. (The old order only worked when a rootfs from
# a previous build happened to be lying around.)
if [ "$SKIP_ROOTFS" != "1" ] || [ ! -f "$OSDIR/rootfs.img" ]; then
    banner "1. rootfs"
    # `|| true`: no tarball for this board is a CASE, not a failure — and with
    # set -e a bare command substitution dies before the fallback below runs.
    TGZ=$(ls "$SD_FUSE"/${BOARD}-images-*.tgz 2>/dev/null | head -1 || true)
    if [ -z "$TGZ" ] && [ -f "$OSDIR/rootfs.img" ]; then
        # The minimal board has a rootfs but no images tarball was ever
        # downloaded for it. Reusing what is on disk is the honest option; the
        # overlay/SDK/app stages below all run again on top of it.
        echo "  no ${BOARD}-images-*.tgz; reusing $OSDIR/rootfs.img"
        sudo rm -f "$OSDIR/rootfs.img.pre-sdk"
        TGZ=
    fi
    if [ -n "$TGZ" ]; then
    echo "  extracting rootfs.img from $(basename "$TGZ")"
    # Extraction goes to a temp dir and only rootfs.img is taken: the tarball
    # also carries stock boot artefacts, and copying those over a custom kernel
    # is exactly how the first attempt lost the patched HDMI receiver.
    TMP=$(mktemp -d)
    ( cd "$SD_FUSE" && sudo ./tools/extract-rootfs-tar.sh "$TGZ" "$TMP" >/dev/null )
    sudo install -m 644 "$TMP/$BOARD/rootfs.img" "$OSDIR/rootfs.img"
    sudo rm -rf "$TMP"
    # Any saved pristine copy is now stale and would silently undo this. They
    # are root-owned (written by the injection stages under sudo), so the
    # cleanup needs sudo even though the rest of this script runs as builder.
    sudo rm -f "$OSDIR"/rootfs.img.pre-overlay "$OSDIR"/rootfs.img.pre-sdk \
               "$OSDIR"/rootfs.img.stock
    fi
else
    banner "1. rootfs (skipped, reusing $OSDIR/rootfs.img)"
    # A REUSED ROOTFS INVALIDATES inject-sdk's pristine base. The overlay below
    # runs again on the current image, but inject-sdk would re-apply the SDK on
    # top of an older pre-overlay copy and silently discard it — measured: the
    # rebuilt image lost /etc/asound.conf and the PipeWire masks. Drop the base
    # so the SDK stage saves the OVERLAYED image before applying the SDK.
    sudo rm -f "$OSDIR/rootfs.img.pre-sdk"
fi

if [ "$SKIP_KERNEL" != "1" ]; then
    banner "2. kernel (custom rk_hdmirx; modules go into rootfs.img)"
    ( cd "$SD_FUSE" && \
      KERNEL_SRC=${KERNEL_SRC:-/home/builder/cm3588/kernel} \
      SKIP_DISTCLEAN=${SKIP_DISTCLEAN:-1} \
      BUILD_THIRD_PARTY_DRIVER=${BUILD_THIRD_PARTY_DRIVER:-0} \
      LOGO=${LOGO:-$HERE/boot-logo.bmp} \
      KERNEL_LOGO=${KERNEL_LOGO:-$HERE/boot-logo-kernel.bmp} \
      ./build-kernel.sh "$BOARD" )
else
    banner "2. kernel (skipped — rootfs must already carry matching modules)"
fi

banner "3. bootargs (mem=4G cma=1G in the SD overlay)"
sudo python3 "$HERE/patch-dtbo.py" "$OSDIR/dtbo.img"

# A stock rootfs is sized to its content with no margin; the payload below is
# ~62 MB and needs room. This runs BEFORE the inject stages for that reason.
banner "3b. rootfs free space"
sudo env SD_FUSE="$SD_FUSE" bash "$HERE/grow-rootfs.sh" "$OSDIR" "$BOARD" ${ROOTFS_GROW_MB:-1536}

banner "4. rootfs overlay"
sudo env SD_FUSE="$SD_FUSE" ENABLE_SSH="$ENABLE_SSH" \
    bash "$HERE/inject-rootfs.sh" --osdir "$OSDIR"

banner "5. SDK"
sudo env SD_FUSE="$SD_FUSE" bash "$HERE/inject-sdk.sh" --sdk "$SDK_TGZ" --board "$BOARD"

banner "6. application"
sudo env SD_FUSE="$SD_FUSE" bash "$HERE/inject-app.sh" --app "$APP_TGZ" --version "$VERSION" \
    --board "$BOARD"

banner "7. verify"
# Gate the image now: a card that boots to a dark panel is the expensive way
# to find out that the payload never made it in.
sudo env SD_FUSE="$SD_FUSE" bash "$HERE/verify-image.sh" --board "$BOARD"
sudo env SD_FUSE="$SD_FUSE" ENABLE_SSH="$ENABLE_SSH" \
    bash "$HERE/verify-app.sh" --board "$BOARD" --version "$VERSION"

banner "8. SD image"
# 7800 MB (friendlyelec's ubuntu default) is SMALLER than this layout: the
# rootfs partition is 0x00f80000 sectors at 0x46000 and userdata starts at
# 0xfc6000, i.e. 8468 MB — mk-sd-image then dies with "Partitions layout
# exceeds disk size" AFTER a full successful verify. 8789 MB is the value the
# previous good image used.
( cd "$SD_FUSE" && RAW_SIZE_MB=${RAW_SIZE_MB:-8789} ./mk-sd-image.sh "$BOARD" )

banner "result"
IMG=$(ls -t "$SD_FUSE"/out/*.img 2>/dev/null | head -1)
[ -n "$IMG" ] || { echo "no .img produced" >&2; exit 1; }
echo "  image:  $IMG"
echo "  size:   $(du -h "$IMG" | cut -f1)"
echo "  sha256: $(sha256sum "$IMG" | cut -d' ' -f1)"
echo
echo "Flash the raw .img (do not xz it -- balenaEtcher fails on .xz here)."

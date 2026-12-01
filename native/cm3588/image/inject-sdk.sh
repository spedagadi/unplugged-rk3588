#!/bin/bash
#
# Inject a packaged Unplugged SDK into the SD image rootfs.
#
#   sudo ./inject-sdk.sh --sdk <unplugged-sdk-arm64-*.tgz> [--board ubuntu-noble-desktop-arm64]
#
# Result: the flashed card boots with
#   /opt/unplugged-sdk/arm64/...        the whole pinned SDK, with RPATH baked in
#   /usr/local/bin/mpv -> the SDK mpv   wins over /usr/bin/mpv (0.37) by PATH order
#   /etc/mpv/mpv.conf                   hwdec=rkmpp-copy
#   /usr/local/bin/hwaccel-check        one-command proof on the board
#   /etc/unplugged-sdk-version          which SDK this image carries
#
# Idempotent: the first run saves the untouched image as rootfs.img.pre-sdk and
# every later run starts from that copy.
#
set -euo pipefail

SD_FUSE=${SD_FUSE:-/home/builder/cm3588/sd-fuse}
BOARD=${BOARD:-ubuntu-noble-desktop-arm64}
SDK_TGZ=""
MNT=${MNT:-/mnt/cmroot}

while [ $# -gt 0 ]; do
    case "$1" in
        --sdk)   SDK_TGZ=$2; shift 2 ;;
        --board) BOARD=$2; shift 2 ;;
        -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

[ -n "$SDK_TGZ" ] || { echo "--sdk <tarball> is required" >&2; exit 2; }
[ -f "$SDK_TGZ" ] || { echo "no such artifact: $SDK_TGZ" >&2; exit 2; }

OSDIR=$SD_FUSE/$BOARD
IMG=$OSDIR/rootfs.img
BASE=$IMG.pre-sdk
RAW=$OSDIR/rootfs.inject.raw

[ -f "$IMG" ] || { echo "no rootfs image at $IMG" >&2; exit 1; }

# Keep one pristine copy so re-running does not stack injections.
if [ ! -f "$BASE" ]; then
    echo "saving pristine rootfs.img -> $(basename "$BASE")"
    cp --sparse=always "$IMG" "$BASE"
fi

echo "unpacking rootfs"
simg2img "$BASE" "$RAW"

sudo mkdir -p "$MNT"
sudo mount -o loop "$RAW" "$MNT"
trap 'sync; sudo umount "$MNT" || true' EXIT

echo "installing SDK"
sudo mkdir -p "$MNT/opt/unplugged-sdk"
sudo tar -xzf "$SDK_TGZ" -C "$MNT/opt/unplugged-sdk"
[ -x "$MNT/opt/unplugged-sdk/arm64/bin/mpv" ] || { echo "artifact has no bin/mpv" >&2; exit 1; }

# THE SDK CLOSURE MUST BE ON THE DEFAULT SEARCH PATH. DT_RUNPATH is not
# transitive: libmpv's dependency is resolved with libmpv's RUNPATH, but
# libass -> libunibreak is resolved with libass's, so a closure that lives only
# in the prefix works on a machine that also has those libs in /usr/lib and
# fails in a desktopless image (measured: "libunibreak.so.5: cannot open shared
# object file" from the verify stage). Two belts:
#   1. /etc/ld.so.conf.d entry + a cache built with the IMAGE's ldconfig
#   2. the small closure libs copied into the image's own library directory
sudo install -d "$MNT/etc/ld.so.conf.d"
printf '%s\n' "/opt/unplugged-sdk/arm64/lib" \
              "/opt/unplugged-sdk/arm64/lib/aarch64-linux-gnu" \
    | sudo tee "$MNT/etc/ld.so.conf.d/unplugged-sdk.conf" >/dev/null
sudo install -d "$MNT/usr/lib/aarch64-linux-gnu"
for f in "$MNT/opt/unplugged-sdk/arm64/lib/aarch64-linux-gnu"/*.so*; do
    [ -f "$f" ] || continue
    case "$(basename "$f")" in
        libmpv*|libzion_render*|libplacebo*) continue ;;   # prefix-only
    esac
    sudo cp -f "$f" "$MNT/usr/lib/aarch64-linux-gnu/"
done
QEMU=$(command -v qemu-aarch64-static || true)
if [ -n "$QEMU" ] && [ -x "$MNT/sbin/ldconfig" ]; then
    sudo cp "$QEMU" "$MNT/usr/bin/qemu-aarch64-static"
    sudo chroot "$MNT" /usr/bin/qemu-aarch64-static /sbin/ldconfig 2>/dev/null \
        || echo "WARNING: ldconfig did not run; the copied libs still cover the closure"
    sudo rm -f "$MNT/usr/bin/qemu-aarch64-static"
fi

# Put the SDK's players first on PATH. /usr/local/bin precedes /usr/bin in the
# default PATH, so this shadows the distro mpv 0.37 without removing it.
sudo install -d "$MNT/usr/local/bin"
for tool in mpv ffmpeg ffprobe; do
    sudo ln -sf "/opt/unplugged-sdk/arm64/bin/$tool" "$MNT/usr/local/bin/$tool"
done

# Appliance default: hardware decode via the copy path (the direct path needs
# zwp_linux_dmabuf_v1 v4, which Mutter does not provide).  --hwdec=auto does
# NOT select rkmpp, so this must be explicit.
#
# IMPORTANT: this mpv was built with meson's prefix, so its sysconfdir is
# $PREFIX/etc -- it does NOT read /etc/mpv/mpv.conf.  Write the config where
# the binary actually looks, and keep /etc/mpv/mpv.conf for the distro mpv.
MPV_CONF='# Unplugged CM3588 appliance defaults.
# RK3588/MPP decode has no GPU-importable NV15, so use the copy path.
hwdec=rkmpp-copy
# GLES on this stack exposes no compute queues; static metadata / CPU peak only.
hdr-compute-peak=no
'
sudo install -d "$MNT/opt/unplugged-sdk/arm64/etc/mpv"
printf '%s' "$MPV_CONF" | sudo tee "$MNT/opt/unplugged-sdk/arm64/etc/mpv/mpv.conf" >/dev/null

sudo install -d "$MNT/etc/mpv"
printf '%s' "$MPV_CONF" | sudo tee "$MNT/etc/mpv/mpv.conf" >/dev/null

# The base desktop image ships /home/pi/.config/mpv/mpv.conf with
# "hwdec=rkmpp" (the direct path, which cannot import NV15).  Per-user config
# wins over both system locations, so it silently overrides the appliance
# default and playback fails at texture creation.  Neutralise it.
sudo install -d -o 1000 -g 1000 "$MNT/home/pi/.config/mpv"
printf '%s\n' \
    '# Intentionally empty: the appliance defaults live in' \
    '# /opt/unplugged-sdk/arm64/etc/mpv/mpv.conf (hwdec=rkmpp-copy).' \
    | sudo tee "$MNT/home/pi/.config/mpv/mpv.conf" >/dev/null
sudo chown 1000:1000 "$MNT/home/pi/.config/mpv/mpv.conf"
sudo chmod 644 "$MNT/home/pi/.config/mpv/mpv.conf"

# Environment for interactive shells and for anything we build on the board.
sudo tee "$MNT/etc/profile.d/unplugged-sdk.sh" >/dev/null <<'EOF'
export PATH=/opt/unplugged-sdk/arm64/bin:$PATH
export PKG_CONFIG_PATH=/opt/unplugged-sdk/arm64/lib/pkgconfig:/opt/unplugged-sdk/arm64/lib/aarch64-linux-gnu/pkgconfig:$PKG_CONFIG_PATH
EOF
sudo chmod 644 "$MNT/etc/profile.d/unplugged-sdk.sh"

# Provenance: which SDK, from which commits, is on this card.
{
    echo "image built with: $(basename "$SDK_TGZ")"
    cat "$MNT/opt/unplugged-sdk/arm64/BUILD-MANIFEST.txt"
} | sudo tee "$MNT/etc/unplugged-sdk-version" >/dev/null

# One-command on-board proof, so a freshly flashed card can answer
# "is hardware decode actually there?" without any setup.
sudo tee "$MNT/usr/local/bin/hwaccel-check" >/dev/null <<'EOF'
#!/bin/sh
# Is the SDK present and is hardware decode wired up?
set -u
fail=0
printf 'mpv:     '
/opt/unplugged-sdk/arm64/bin/mpv --version 2>/dev/null | head -1 || fail=1
printf 'ffmpeg:  '
/opt/unplugged-sdk/arm64/bin/ffmpeg -hide_banner -hwaccels 2>&1 | grep -qx rkmpp \
    && echo "rkmpp present" || { echo "rkmpp MISSING"; fail=1; }
printf 'device:  '
[ -e /dev/mpp_service ] && echo "/dev/mpp_service present" || { echo "missing"; fail=1; }
printf 'config:  '
# The SDK mpv reads its own sysconfdir, not /etc/mpv.
grep -q '^hwdec=rkmpp-copy' /opt/unplugged-sdk/arm64/etc/mpv/mpv.conf \
    && echo "hwdec=rkmpp-copy" || { echo "not set"; fail=1; }
printf 'user:    '
if grep -qs '^hwdec=' /home/pi/.config/mpv/mpv.conf; then
    echo "WARNING: ~/.config/mpv/mpv.conf overrides the appliance config"; fail=1
else
    echo "no overriding user config"
fi
[ "$fail" -eq 0 ] && echo "OK" || echo "PROBLEMS FOUND"
exit "$fail"
EOF
sudo chmod 755 "$MNT/usr/local/bin/hwaccel-check"

sync
sudo umount "$MNT"
trap - EXIT

echo "repacking rootfs"
img2simg "$RAW" "$IMG.new"
mv "$IMG.new" "$IMG"
rm -f "$RAW"

echo "SDK injected into $IMG"
echo "  artifact: $(basename "$SDK_TGZ")"
echo "  sha256:   $(sha256sum "$SDK_TGZ" | cut -d' ' -f1)"
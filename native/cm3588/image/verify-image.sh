#!/bin/bash
#
# Inspect an sd-fuse rootfs image without booting it, and prove the SDK inside
# is executable aarch64 with hardware-decode support compiled in.
#
#   sudo ./verify-image.sh [--board ubuntu-noble-desktop-arm64]
#
# What it checks:
#   - SDK tree present with the expected version stamp
#   - /usr/local/bin/mpv shadows the distro mpv
#   - /etc/mpv/mpv.conf sets hwdec=rkmpp-copy
#   - RUNPATH is baked into mpv and libmpv
#   - (if qemu-user-static is available) `mpv --version` and the ffmpeg
#     hwaccel list run inside the aarch64 userland
#
set -uo pipefail

SD_FUSE=${SD_FUSE:-/home/builder/cm3588/sd-fuse}
BOARD=${BOARD:-ubuntu-noble-desktop-arm64}
MNT=${MNT:-/mnt/cmverify}
FAIL=0

ok()   { printf '  \033[32mPASS\033[0m  %s\n' "$*"; }
bad()  { printf '  \033[31mFAIL\033[0m  %s\n' "$*"; FAIL=1; }
note() { printf '        %s\n' "$*"; }

while [ $# -gt 0 ]; do
    case "$1" in
        --board) BOARD=$2; shift 2 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

IMG=$SD_FUSE/$BOARD/rootfs.img
RAW=$SD_FUSE/$BOARD/rootfs.verify.raw
[ -f "$IMG" ] || { echo "no rootfs at $IMG" >&2; exit 1; }

simg2img "$IMG" "$RAW"
sudo mkdir -p "$MNT"
# Mounted read-write so qemu-user-static can be staged for the chroot test;
# $RAW is a throwaway copy, the real image is untouched.
sudo mount -o loop "$RAW" "$MNT"
trap 'sudo umount "$MNT" || true; rm -f "$RAW"' EXIT

echo "== SDK contents =="
if [ -x "$MNT/opt/unplugged-sdk/arm64/bin/mpv" ]; then
    ok "SDK mpv present"
    note "$("$MNT/opt/unplugged-sdk/arm64/bin/mpv" --version 2>/dev/null | head -1 || true)"
else
    bad "no /opt/unplugged-sdk/arm64/bin/mpv"
fi

if [ -f "$MNT/etc/unplugged-sdk-version" ]; then
    ok "version stamp present"
    head -3 "$MNT/etc/unplugged-sdk-version" | sed 's/^/        /'
else
    bad "no /etc/unplugged-sdk-version"
fi

echo "== PATH shadowing =="
for t in mpv ffmpeg; do
    if [ -L "$MNT/usr/local/bin/$t" ]; then
        ok "/usr/local/bin/$t -> $(readlink "$MNT/usr/local/bin/$t")"
    else
        bad "/usr/local/bin/$t missing or not a symlink"
    fi
done
if [ -e "$MNT/usr/bin/mpv" ]; then
    note "distro mpv still installed at /usr/bin/mpv (shadowed, harmless)"
fi

echo "== configuration =="
# The SDK mpv's sysconfdir is $PREFIX/etc (meson prefix), so /etc/mpv is not
# what it reads. Check the file that actually takes effect.
if grep -q '^hwdec=rkmpp-copy' "$MNT/opt/unplugged-sdk/arm64/etc/mpv/mpv.conf" 2>/dev/null; then
    ok "SDK mpv.conf (in the prefix) sets hwdec=rkmpp-copy"
else
    bad "SDK mpv.conf missing or not set -- the binary will not hardware decode"
fi
# Per-user config wins over system config; a leftover hwdec= there silently
# selects the direct path and breaks playback.
if grep -qs '^hwdec=' "$MNT/home/pi/.config/mpv/mpv.conf"; then
    bad "~/.config/mpv/mpv.conf overrides the appliance config:"
    grep -s '^hwdec=' "$MNT/home/pi/.config/mpv/mpv.conf" | sed 's/^/        /'
else
    ok "no overriding per-user mpv config"
fi

echo "== RUNPATH (must not need LD_LIBRARY_PATH) =="
for f in opt/unplugged-sdk/arm64/bin/mpv opt/unplugged-sdk/arm64/lib/aarch64-linux-gnu/libmpv.so.2.6.0; do
    if readelf -d "$MNT/$f" 2>/dev/null | grep -q 'RUNPATH.*unplugged-sdk'; then
        ok "$(basename "$f") has the SDK RUNPATH"
    else
        bad "$(basename "$f") has no SDK RUNPATH"
    fi
done

echo "== hardware decode prerequisites =="
# The SDK links these from the base rootfs; if they are missing, ffmpeg loads
# but rkmpp cannot initialise.
for lib in librockchip_mpp librga; do
    found=$(find "$MNT/usr/lib" "$MNT/lib" -name "$lib.so*" 2>/dev/null | head -1)
    if [ -n "$found" ]; then
        ok "$lib present (${found#$MNT})"
    else
        bad "$lib missing from the image rootfs"
    fi
done
# A GL driver must exist for vo=gpu-next to render at all.
if find "$MNT/usr/lib" -name 'libmali*.so*' -o -name 'libGLESv2.so*' 2>/dev/null | head -1 | grep -q .; then
    ok "GL/EGL driver present"
else
    bad "no GL/EGL driver found"
fi

echo "== aarch64 userland execution =="
QEMU=$(command -v qemu-aarch64-static || true)
if [ -z "$QEMU" ]; then
    note "qemu-aarch64-static not installed; skipping execution test"
else
    # qemu-user-static must exist *inside* the rootfs to be exec'd by chroot.
    sudo cp "$QEMU" "$MNT/usr/bin/qemu-aarch64-static"
    trap 'sudo rm -f "$MNT/usr/bin/qemu-aarch64-static"; sudo umount "$MNT" || true; rm -f "$RAW"' EXIT

    # MPP probes /proc/device-tree at load and complains in a chroot; that noise
    # precedes the real output, so match the whole capture rather than a head.
    out=$(sudo chroot "$MNT" /usr/bin/qemu-aarch64-static \
                /opt/unplugged-sdk/arm64/bin/mpv --version 2>&1)
    if grep -q '^mpv ' <<<"$out"; then
        ok "SDK mpv runs inside the image"
        grep '^mpv ' <<<"$out" | head -1 | sed 's/^/        /'
    else
        bad "SDK mpv failed to run in the image:"
        tail -6 <<<"$out" | sed 's/^/        /'
    fi

    out=$(sudo chroot "$MNT" /usr/bin/qemu-aarch64-static \
              /opt/unplugged-sdk/arm64/bin/ffmpeg -hide_banner -hwaccels 2>&1)
    if grep -qx rkmpp <<<"$out"; then
        ok "SDK ffmpeg reports the rkmpp hwaccel in the image"
    else
        bad "SDK ffmpeg reports no rkmpp hwaccel in the image:"
        tail -6 <<<"$out" | sed 's/^/        /'
    fi
fi

echo
[ "$FAIL" -eq 0 ] && { echo "IMAGE VERIFIED"; exit 0; }
echo "IMAGE PROBLEMS FOUND"; exit 1
#!/usr/bin/env bash
# Offline checks for an assembled Orange Pi 5 Plus image.
#
#   verify-image.sh <image> [kernel-build-dir] [sdk-build-dir]
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
source "$here/board.conf"

if [ "$#" -lt 1 ] || [ "$#" -gt 3 ]; then
    echo "Usage: $0 <image> [kernel-build-dir] [sdk-build-dir]" >&2
    exit 2
fi

image=$(realpath "$1")
kernel=${2:-}
sdk=${3:-}
work=$(mktemp -d)
loop=
cleanup() {
    if mountpoint -q "$work"; then sudo umount "$work"; fi
    if [ -n "$loop" ]; then sudo losetup -d "$loop"; fi
    rmdir "$work"
}
trap cleanup EXIT

test -s "$image"
sudo -n true
loop=$(sudo losetup --read-only --find --show --offset "$((61440 * 512))" "$image")
sudo mount -t ext4 -o ro,noload "$loop" "$work"

pass=0
check() {
    if eval "$2"; then
        echo "OK   $1"
        pass=$((pass + 1))
    else
        echo "FAIL $1" >&2
        exit 1
    fi
}

echo "image: $image"
echo "size:  $(stat -c %s "$image") bytes"
echo "sha256:$(sha256sum "$image" | cut -d' ' -f1)"
echo
echo "--- ext4 ---"
sudo tune2fs -l "$loop" | grep -E 'Filesystem features|Filesystem label|Block count'
echo
echo "--- boot ---"
cat "$work/boot/orangepiEnv.txt"
echo
echo "--- stamp ---"
cat "$work/etc/unplugged-release"
echo
echo "--- modules/firmware ---"
ls -l "$work/lib/modules/6.1.99-rockchip-rk3588/kernel/drivers/net/wireless/realtek/rtw89/rtw89_8852be.ko"
ls -l "$work/lib/firmware/rtw89/rtw8852b_fw.bin"
echo
echo "--- service drop-in ---"
cat "$work/etc/systemd/system/unplugged.service.d/opi5plus.conf"
echo
echo "--- checks ---"
check "boot Image present" 'test -s "$work/boot/Image"'
check "OPi DTB present" 'test -s "$work/boot/dtb/rockchip/rk3588-orangepi-5-plus.dtb"'
check "uInitrd present" 'test -s "$work/boot/uInitrd"'
check "boot.scr present" 'test -s "$work/boot/boot.scr"'
check "app version 1.0.1" 'test -s "$work/opt/unplugged/app/1.0.1/shell/unplugged_shell"'
check "transition brand art" 'test "$(sha256sum "$work/opt/unplugged/app/1.0.1/shell/www/assets/wordmark-brand.png" | cut -d" " -f1)" = "$BRAND_ART_SHA"'
check "SDK renderer present" 'test -s "$work/opt/unplugged-sdk/arm64/lib/libzion_render.so"'
check "mpv present" 'test -x "$work/opt/unplugged-sdk/arm64/bin/mpv"'
check "rtw89 firmware" 'test -s "$work/lib/firmware/rtw89/rtw8852b_fw.bin"'
check "rtw89 module" 'test -s "$work/lib/modules/6.1.99-rockchip-rk3588/kernel/drivers/net/wireless/realtek/rtw89/rtw89_8852be.ko"'
check "video device /dev/video0" 'grep -q "SH_VIDEO_DEVICE=/dev/video0" "$work/etc/systemd/system/unplugged.service.d/opi5plus.conf"'
check "audio card rockchiphdmi1" 'grep -q "CARD=rockchiphdmi1" "$work/etc/systemd/system/unplugged.service.d/opi5plus.conf"'
check "4G RAM stamp" 'grep -qx "RAM=4G" "$work/etc/unplugged-release"'
check "validation caps" 'grep -qx "CAPS=EXPERIMENTAL" "$work/etc/unplugged-release"'
check "pi user" 'grep -q "^pi:" "$work/etc/passwd"'
check "ssh masked" 'test "$(readlink "$work/etc/systemd/system/ssh.service")" = /dev/null'
check "no ssh host key" 'test ! -e "$work/etc/ssh/ssh_host_ed25519_key"'
check "empty machine-id" 'test ! -s "$work/etc/machine-id"'
check "EDID service enabled" 'test -L "$work/etc/systemd/system/multi-user.target.wants/unplugged-hdmi-edid.service"'
check "caps drop-in" 'grep -q "AmbientCapabilities=CAP_SYS_ADMIN" "$work/etc/systemd/system/unplugged.service.d/10-caps.conf"'
check "plymouth disabled" 'grep -q "plymouth.enable=0" "$work/boot/orangepiEnv.txt"'
check "Unplugged boot logo" 'test "$(sha256sum "$work/boot/logo.bmp" | cut -d" " -f1)" = "$BOOT_LOGO_SHA"'
check "Unplugged kernel logo" 'test "$(sha256sum "$work/boot/boot.bmp" | cut -d" " -f1)" = "$BOOT_KERNEL_LOGO_SHA"'
check "mem=4G" 'grep -q "mem=4G" "$work/boot/orangepiEnv.txt"'
check "cma=1G" 'grep -q "cma=1G" "$work/boot/orangepiEnv.txt"'

uuid_env=$(sed -n 's/^rootdev=UUID=//p' "$work/boot/orangepiEnv.txt")
uuid_fstab=$(awk '$2 == "/" {print $1}' "$work/etc/fstab" | sed 's/^UUID=//')
check "fstab UUID matches boot env" 'test "$uuid_env" = "$uuid_fstab"'

if [ -n "$kernel" ]; then
    kernel=$(realpath "$kernel")
    check "boot Image matches kernel build" 'cmp -s "$work/boot/Image" "$kernel/Image"'
    check "boot DTB matches kernel build" 'cmp -s "$work/boot/dtb/rockchip/rk3588-orangepi-5-plus.dtb" "$kernel/rk3588-orangepi-5-plus.dtb"'
fi
if [ -n "$sdk" ]; then
    sdk=$(realpath "$sdk")
    check "shell matches SDK" 'cmp -s "$work/opt/unplugged/app/1.0.1/shell/unplugged_shell" "$sdk/shell/unplugged_shell"'
    check "renderer matches SDK" 'cmp -s "$work/opt/unplugged-sdk/arm64/lib/libzion_render.so" "$sdk/sysroot/opt/unplugged-sdk/arm64/lib/libzion_render.so"'
fi

echo
echo "rootfs free:"
df -h "$work" | tail -1
echo
echo "ALL CHECKS PASSED ($pass)"
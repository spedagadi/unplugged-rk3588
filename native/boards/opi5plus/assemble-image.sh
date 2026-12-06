#!/usr/bin/env bash
# Assemble an Orange Pi 5 Plus image from the pinned vendor rootfs, the vendor
# U-Boot head and the board build outputs.
#
#   assemble-image.sh <vendor-os-archive> <boot-head> <boot-stage-dir> \
#                     <firmware-dir> <kernel-build> <sdk-build> <new-work-dir>
#
# The vendor head is the first 30 MiB of the Orange Pi 1.2.2 image (U-Boot
# 2017.09 + MBR). The rootfs partition starts at sector 61440 and uses the
# vendor ext4 feature set so that U-Boot can read it.
set -euo pipefail

if [ "$#" -ne 7 ]; then
    echo "Usage: $0 <vendor-os-archive> <boot-head> <boot-stage-dir> <firmware-dir> <kernel-build> <sdk-build> <new-work-directory>" >&2
    exit 2
fi

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
source "$here/board.conf"
repo=$(cd "$here/../../.." && pwd)
vendor=$(realpath "$1")
boot_head=$(realpath "$2")
boot_stage=$(realpath "$3")
firmware=$(realpath "$4")
kernel=$(realpath "$5")
sdk=$(realpath "$6")
work=$7
kver=$KERNEL_RELEASE
prefix=/opt/unplugged-sdk/arm64
version=$(tr -d '[:space:]' < "$repo/native/shell/version.txt")
[[ $version =~ ^[0-9A-Za-z._-]+$ ]] || { echo "Invalid application version" >&2; exit 1; }

for cmd in awk curl depmod dpkg-deb e2fsck losetup mkfs.ext4 mount mountpoint openssl \
    python3 qemu-aarch64-static realpath rsync sha256sum simg2img ssh-keygen sudo tar xz; do
    command -v "$cmd" >/dev/null || { echo "Missing required command: $cmd" >&2; exit 1; }
done
sudo -n true || { echo "Passwordless sudo is required for image assembly" >&2; exit 1; }

printf '%s  %s\n' "$VENDOR_SHA" "$vendor" "$BOOT_HEAD_SHA" "$boot_head" | sha256sum -c -
(
    cd "$boot_stage"
    sha256sum -c - <<EOF
$BOOT_STAGE_UINITRD_SHA  $BOOT_STAGE_UINITRD
$BOOT_STAGE_INITRD_SHA  $BOOT_STAGE_INITRD
$BOOT_STAGE_BOOT_SCR_SHA  $BOOT_STAGE_BOOT_SCR
$BOOT_STAGE_BOOT_CMD_SHA  $BOOT_STAGE_BOOT_CMD
EOF
)
printf '%s  %s\n' "$BOOT_LOGO_SHA" "$repo/$BOOT_LOGO_SRC" \
                  "$BOOT_KERNEL_LOGO_SHA" "$repo/$BOOT_KERNEL_LOGO_SRC" | sha256sum -c -
printf '%s  %s\n' "$BRAND_ART_SHA" "$repo/native/shell/www/assets/wordmark-brand.png" | sha256sum -c -
(cd "$kernel" && sha256sum -c SHA256SUMS)
(cd "$sdk" && sha256sum -c SHA256SUMS)
test -s "$kernel/rootfs/lib/modules/$kver/modules.dep"
test -x "$sdk/shell/unplugged_shell"
test -f "$sdk/sysroot$prefix/lib/libmpv.so.2"
test -s "$firmware/$WIFI_FIRMWARE_DIR/rtw8852b_fw.bin"
keyhash=$(openssl pkey -pubin -in "$repo/native/shell/release_pub.pem" -outform DER | sha256sum | cut -d ' ' -f1)
test "$keyhash" = bab8b7b5a9a5046a8386cfbc2b2e1fc05b4337c1a510b037bbc6e5f854c4394a ||
    { echo "Release public key fingerprint mismatch" >&2; exit 1; }

mkdir "$work" || { echo "Work directory must not already exist: $work" >&2; exit 1; }
work=$(cd "$work" && pwd)
mkdir "$work/vendor-root" "$work/image-root"
vendor_loop=
image_loop=
cleanup() {
    if mountpoint -q "$work/image-root"; then sudo umount "$work/image-root"; fi
    if mountpoint -q "$work/vendor-root"; then sudo umount "$work/vendor-root"; fi
    if [ -n "$image_loop" ]; then sudo losetup -d "$image_loop"; fi
    if [ -n "$vendor_loop" ]; then sudo losetup -d "$vendor_loop"; fi
}
trap cleanup EXIT

tar -xOzf "$vendor" ubuntu-noble-minimal-arm64/rootfs.img > "$work/vendor-rootfs.img"
simg2img "$work/vendor-rootfs.img" "$work/vendor-rootfs.raw"
rm -f "$work/vendor-rootfs.img"
vendor_loop=$(sudo losetup --read-only --find --show "$work/vendor-rootfs.raw")
sudo mount -t ext4 -o ro,noload,nodev,nosuid "$vendor_loop" "$work/vendor-root"

image="$work/$IMAGE_NAME"
truncate -s "$IMAGE_SIZE" "$image"
dd if="$boot_head" of="$image" bs=1M conv=notrunc status=none
total=$(( $(stat -c %s "$image") / 512 ))
python3 - "$image" "$ROOT_START_SECTOR" "$total" <<'PY'
import struct, sys
img, start, total = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
with open(img, "r+b") as f:
    f.seek(446)
    f.write(struct.pack("<B3sB3sII", 0x00, b"\x03\xd2\x10", 0x83,
                        b"\xfe\xff\xff", start, total - start))
    f.seek(510)
    f.write(b"\x55\xaa")
PY

image_loop=$(sudo losetup --find --show --offset "$((ROOT_START_SECTOR * 512))" \
    --sizelimit "$(((total - ROOT_START_SECTOR) * 512))" "$image")
uuid=$(cat /proc/sys/kernel/random/uuid)
sudo mkfs.ext4 -F -q -U "$uuid" -L rootfs \
    -O ^64bit,^metadata_csum,^metadata_csum_seed,^uninit_bg,^orphan_file "$image_loop"
sudo mount -o nodev,nosuid "$image_loop" "$work/image-root"
root="$work/image-root"

sudo rsync -aHAX --numeric-ids \
    --exclude='/boot/***' --exclude='/usr/lib/modules/***' \
    --exclude='/home/*' --exclude='/root/***' \
    --exclude='/etc/ssh/ssh_host_*' --exclude='/etc/ssl/private/***' \
    --exclude='/etc/NetworkManager/system-connections/***' \
    --exclude='/var/lib/NetworkManager/***' --exclude='/var/lib/systemd/random-seed' \
    --exclude='/var/log/***' --exclude='/var/cache/***' --exclude='/tmp/***' \
    --exclude='/run/***' "$work/vendor-root/" "$root/"
sudo umount "$work/vendor-root"
sudo losetup -d "$vendor_loop"
vendor_loop=
rm -f "$work/vendor-rootfs.raw"

sudo install -d "$root/boot/dtb/rockchip" "$root/usr/lib/modules" \
    "$root/etc/ld.so.conf.d" "$root/etc/unplugged" \
    "$root/etc/systemd/system/multi-user.target.wants" "$root/etc/udev/rules.d" \
    "$root/etc/modules-load.d" "$root/etc/modprobe.d" "$root/usr/local/sbin" \
    "$root/home/pi" "$root/root" "$root/var/log" "$root/var/cache" "$root/run"
sudo chmod 700 "$root/root"
sudo install -d -m 1777 "$root/tmp" "$root/var/tmp"
grep -q '^pi:' "$root/etc/passwd" || { echo "Vendor rootfs has no pi user" >&2; exit 1; }
grep -q '^pi:' "$root/etc/group" || { echo "Vendor rootfs has no pi group" >&2; exit 1; }

sudo rsync -a "$kernel/rootfs/lib/modules/$kver/" "$root/usr/lib/modules/$kver/"
sudo install -m 644 "$kernel/Image" "$root/boot/Image"
sudo install -m 644 "$kernel/$DTB" "$root/boot/dtb/rockchip/$DTB"
sudo depmod -b "$root" "$kver"

# Vendor boot chain: U-Boot 2017.09 loads uInitrd, Image and the DTB named in
# orangepiEnv.txt. Keep the vendor boot.scr/boot.cmd and only rewrite the env.
sudo install -m 644 "$boot_stage/$BOOT_STAGE_UINITRD" "$root/boot/uInitrd"
sudo install -m 644 "$boot_stage/$BOOT_STAGE_INITRD" "$root/boot/$BOOT_STAGE_INITRD"
sudo install -m 644 "$boot_stage/$BOOT_STAGE_BOOT_SCR" "$root/boot/boot.scr"
sudo install -m 644 "$boot_stage/$BOOT_STAGE_BOOT_CMD" "$root/boot/boot.cmd"
sudo install -m 644 "$repo/$BOOT_LOGO_SRC" "$root/boot/logo.bmp"
sudo install -m 644 "$repo/$BOOT_KERNEL_LOGO_SRC" "$root/boot/boot.bmp"
sudo tee "$root/boot/orangepiEnv.txt" >/dev/null <<EOF
verbosity=1
bootlogo=true
extraargs=$CMDLINE_EXTRA
overlay_prefix=rk3588
fdtfile=rockchip/$DTB
rootdev=UUID=$uuid
rootfstype=ext4
EOF

sudo install -m 644 "$here/asound.conf" "$root/etc/asound.conf"
sudo install -m 644 "$here/$CPUFREQ_CONF" "$root/etc/modules-load.d/"
printf 'GOVERNOR="performance"\n' | sudo tee "$root/etc/default/cpufrequtils" >/dev/null
printf 'UUID=%s / ext4 defaults,noatime,commit=600,errors=remount-ro 0 1\ntmpfs /tmp tmpfs defaults,nosuid 0 0\n' \
    "$uuid" | sudo tee "$root/etc/fstab" >/dev/null

sudo install -d "$root$prefix"
sudo rsync -a "$sdk/sysroot$prefix/" "$root$prefix/"
printf '%s\n' "$prefix/lib" "$prefix/lib/aarch64-linux-gnu" |
    sudo tee "$root/etc/ld.so.conf.d/unplugged-sdk.conf" >/dev/null
app="$root/opt/unplugged/app/$version"
sudo install -d "$app/shell/www" "$app/shell/unplugged_mpv/media" "$app/models"
sudo install -m 755 "$sdk/shell/unplugged_shell" "$app/shell/"
sudo install -m 644 "$repo/native/shell/version.txt" "$repo/native/shell/release_pub.pem" "$app/shell/"
sudo install -m 644 "$repo/native/shell/release_pub.pem" "$root/etc/unplugged/release_pub.pem"
sudo install -d "$app/shell/docs"
sudo install -m 644 "$repo/docs/WEBPAGE-SETUP-GUIDE.md" "$app/shell/docs/"
for f in index.html remote.html source_types.json; do
    sudo install -m 644 "$repo/native/shell/www/$f" "$app/shell/www/"
done
sudo cp -a "$repo/native/shell/www/assets" "$app/shell/www/"
for f in diag_bundle.sh settings_backup.sh rescan_library.sh update_check.sh \
    unplugged-update.sh art_backfill.py plex_sync.py plex_link.py library_wipe.sh \
    wifi_ctl.sh wifi_scan.py wifi_revert.sh unplugged-usb-mount.sh unplugged-usb-umount.sh; do
    sudo install -m 755 "$repo/native/shell/$f" "$app/shell/$f"
done
sudo install -m 644 "$repo/src/unplugged_mpv/__init__.py" "$app/shell/unplugged_mpv/"
for f in __init__.py artwork.py library.py scanner.py; do
    sudo install -m 644 "$repo/src/unplugged_mpv/media/$f" "$app/shell/unplugged_mpv/media/"
done
for f in "$repo"/native/models/*.plxgb; do sudo install -m 644 "$f" "$app/models/"; done
sudo ln -s "../../opt/unplugged/app/$version/shell" "$root/home/pi/shell"
sudo ln -s "../../opt/unplugged/app/$version/models" "$root/home/pi/models"
sudo install -d -o 1000 -g 1000 "$root/home/pi/.unplugged/presets" \
    "$root/home/pi/.unplugged/run" "$root/home/pi/.unplugged_mpv/assets"
sudo install -m 644 -o 1000 -g 1000 "$repo/native/shell/assets/brand/unplugged-mark-64.png" \
    "$root/home/pi/.unplugged_mpv/assets/"
sudo chown -R 1000:1000 "$root/home/pi"

for unit in unplugged.service unplugged-update.service unplugged-usb-mount@.service \
    unplugged-identity.service unplugged-performance.service unplugged-sources.service; do
    sudo install -m 644 "$repo/native/shell/$unit" "$root/etc/systemd/system/"
done
for unit in unplugged.service unplugged-identity.service unplugged-performance.service \
    unplugged-sources.service; do
    sudo ln -sfn "/etc/systemd/system/$unit" "$root/etc/systemd/system/multi-user.target.wants/$unit"
done
sudo install -m 644 "$repo/native/shell/99-unplugged-usb.rules" "$root/etc/udev/rules.d/"
for helper in unplugged-identity unplugged-performance unplugged-usb-mount unplugged-usb-umount \
    unplugged-set-timezone unplugged-power unplugged-sources-apply unplugged-update; do
    sudo install -m 755 "$repo/native/shell/$helper.sh" "$root/usr/local/sbin/$helper"
done
sudo install -m 440 "$repo/native/rk3588/image/020-unplugged.sudoers" "$root/etc/sudoers.d/020-unplugged"
sudo visudo -c -f "$root/etc/sudoers.d/020-unplugged"

sudo install -d "$root/etc/systemd/system/unplugged.service.d" \
    "$root/etc/systemd/system/unplugged-identity.service.d" \
    "$root/etc/NetworkManager/conf.d" "$root/etc/NetworkManager/system-connections" \
    "$root/etc/systemd/user"
sudo tee "$root/etc/systemd/system/unplugged.service.d/opi5plus.conf" >/dev/null <<EOF
[Service]
Environment=SH_VIDEO_DEVICE=$VIDEO_DEVICE
Environment=SH_AUDIO_DEVICE=$AUDIO_DEVICE
Environment=SH_AUDIO_PCM_DEVICE=$AUDIO_PCM_DEVICE
EOF
printf '[Service]\nEnvironment=UNPLUGGED_IDENTITY_PREFIX=%s\n' "$HOSTNAME" |
    sudo tee "$root/etc/systemd/system/unplugged-identity.service.d/opi5plus.conf" >/dev/null
printf '[connection]\nwifi.powersave = 2\n' | sudo tee "$root/etc/NetworkManager/conf.d/wifi-powersave-off.conf" >/dev/null
sudo tee "$root/etc/NetworkManager/system-connections/unplugged-eth.nmconnection" >/dev/null <<'EOF'
[connection]
id=unplugged-eth
type=ethernet
autoconnect=true
[ipv4]
method=auto
[ipv6]
method=auto
EOF
sudo chmod 600 "$root/etc/NetworkManager/system-connections/unplugged-eth.nmconnection"

# rtw89 firmware for the onboard RTL8852BE.
sudo install -d "$root/lib/firmware/$WIFI_FIRMWARE_DIR"
sudo rsync -a "$firmware/$WIFI_FIRMWARE_DIR/" "$root/lib/firmware/$WIFI_FIRMWARE_DIR/"
test -s "$root/lib/firmware/$WIFI_FIRMWARE_DIR/rtw8852b_fw.bin"

# HDR EDID selection and DRM/Plymouth robustness.
sudo tee "$root/etc/systemd/system/unplugged-hdmi-edid.service" >/dev/null <<'EOF'
[Unit]
Description=Select HDR EDID on rk_hdmirx
Before=unplugged.service
After=systemd-udev-settle.service

[Service]
Type=oneshot
ExecStart=/bin/sh -c 'echo 3 > /sys/class/hdmirx/hdmirx/edid 2>/dev/null || true'
RemainAfterExit=yes

[Install]
WantedBy=multi-user.target
EOF
sudo ln -sfn /etc/systemd/system/unplugged-hdmi-edid.service \
    "$root/etc/systemd/system/multi-user.target.wants/unplugged-hdmi-edid.service"
sudo tee "$root/etc/systemd/system/unplugged.service.d/10-caps.conf" >/dev/null <<'EOF'
[Service]
AmbientCapabilities=CAP_SYS_ADMIN
ExecStartPre=+/bin/sh -c 'pkill -x plymouthd 2>/dev/null || true; sleep 1'
EOF

for unit in pipewire.service pipewire.socket pipewire-pulse.service pipewire-pulse.socket wireplumber.service; do
    sudo ln -sfn /dev/null "$root/etc/systemd/user/$unit"
done
sudo ln -sfn /lib/systemd/system/multi-user.target "$root/etc/systemd/system/default.target"
for unit in gdm.service lightdm.service display-manager.service; do
    sudo ln -sfn /dev/null "$root/etc/systemd/system/$unit"
done
for unit in friendlyelec_firstuse.service friendlyelec_leds.service brcm_patchram_plus.service \
    lcd2usb.service setup-eth-smp.service networking.service \
    orangepi-firstrun.service orangepi-kernel.service orangepi-lcd.service; do
    sudo rm -f "$root/etc/systemd/system/multi-user.target.wants/$unit"
done

sudo ln -sfn /dev/null "$root/etc/systemd/system/ssh.service"
sudo ln -sfn /dev/null "$root/etc/systemd/system/ssh.socket"
sudo rm -f "$root/etc/systemd/system/display-manager.service" \
    "$root/etc/systemd/system/multi-user.target.wants/ssh.service" \
    "$root/etc/systemd/system/sockets.target.wants/ssh.socket"

printf '%s\n' "$HOSTNAME" | sudo tee "$root/etc/hostname" >/dev/null
printf '127.0.0.1 localhost\n127.0.1.1 %s\n::1 localhost ip6-localhost ip6-loopback\n' "$HOSTNAME" |
    sudo tee "$root/etc/hosts" >/dev/null
sudo truncate -s 0 "$root/etc/machine-id"
sudo ln -sfn /etc/machine-id "$root/var/lib/dbus/machine-id"
printf 'HW=%s\nRAM=%s\nBUILT=%s\nCAPS=%s\nSDK=%s\nBUILD=%s\n' \
    "$STAMP_HW" "$STAMP_RAM" "$(date -u +%Y-%m-%dT%H:%M:%SZ)" \
    "$STAMP_CAPS" "OPI5PLUS-VALIDATION" "$STAMP_BUILD" |
    sudo tee "$root/etc/unplugged-release" >/dev/null

sudo install -m 755 "$(command -v qemu-aarch64-static)" "$root/usr/bin/qemu-aarch64-static"
for user in pi root; do
    sudo chroot "$root" /usr/bin/qemu-aarch64-static /usr/sbin/usermod -L "$user" 2>/dev/null || true
done

loader=/lib/ld-linux-aarch64.so.1
libpath="$prefix/lib:$prefix/lib/aarch64-linux-gnu:/usr/lib/aarch64-linux-gnu:/lib/aarch64-linux-gnu"
for binary in /home/pi/shell/unplugged_shell "$prefix/bin/mpv"; do
    for attempt in $(seq 1 100); do
        if sudo chroot "$root" /usr/bin/qemu-aarch64-static "$loader" --library-path "$libpath" \
            --list "$binary" > "$work/dependencies.log" 2>&1; then break; fi
        missing=$(sed -n 's/.*error while loading shared libraries: \([^: ]*\):.*/\1/p' "$work/dependencies.log" | head -1)
        if [ -z "$missing" ]; then cat "$work/dependencies.log" >&2; exit 1; fi
        case "$missing" in */*|.*|'') echo "Invalid missing library: $missing" >&2; exit 1 ;; esac
        source_lib="$sdk/sysroot/usr/lib/aarch64-linux-gnu/$missing"
        test -f "$source_lib" || { cat "$work/dependencies.log" >&2; echo "Missing runtime library: $missing" >&2; exit 1; }
        test ! -e "$root/usr/lib/aarch64-linux-gnu/$missing" ||
            { cat "$work/dependencies.log" >&2; exit 1; }
        sudo install -m 755 "$(realpath "$source_lib")" "$root/usr/lib/aarch64-linux-gnu/$missing"
    done
    sudo chroot "$root" /usr/bin/qemu-aarch64-static "$loader" --library-path "$libpath" \
        --list "$binary" > "$work/$(basename "$binary")-dependencies.log"
done
sudo chroot "$root" /usr/bin/qemu-aarch64-static /sbin/ldconfig.real
sudo chroot "$root" /usr/bin/qemu-aarch64-static "$loader" --list /home/pi/shell/unplugged_shell \
    > "$work/shell-final-dependencies.log"
sudo chroot "$root" /usr/bin/qemu-aarch64-static "$loader" --list "$prefix/bin/mpv" \
    > "$work/mpv-final-dependencies.log"
sudo chroot "$root" /usr/bin/qemu-aarch64-static /usr/bin/aplay -L > "$work/alsa-check.log" 2>&1 ||
    { cat "$work/alsa-check.log" >&2; exit 1; }
if grep -q '^ALSA lib .*conf' "$work/alsa-check.log"; then cat "$work/alsa-check.log" >&2; exit 1; fi
sudo rm -f "$root/usr/bin/qemu-aarch64-static"
test ! -s "$root/etc/machine-id"
test -L "$root/etc/systemd/system/ssh.service"

sync
sudo umount "$root"
sudo e2fsck -fn "$image_loop"
sudo losetup -d "$image_loop"
image_loop=

python3 - "$image" "$ROOT_START_SECTOR" <<'PY'
import struct, sys
img, start = sys.argv[1], int(sys.argv[2])
with open(img, "rb") as f:
    f.seek(446)
    entry = f.read(16)
boot, chs, ptype, endchs, lba, sectors = struct.unpack("<B3sB3sII", entry)
assert boot == 0 and ptype == 0x83 and lba == start and sectors > 0, (
    boot, ptype, lba, sectors)
with open(img, "rb") as f:
    f.seek(510)
    assert f.read(2) == b"\x55\xaa"
PY
(cd "$work" && sha256sum "$(basename "$image")" > SHA256SUMS)
echo "IMAGE_READY=$image"
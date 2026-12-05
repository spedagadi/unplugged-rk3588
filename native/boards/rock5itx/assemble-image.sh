#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 5 ]; then
    echo "Usage: $0 <vendor-os-archive> <radxa-image-xz> <kernel-build> <sdk-build> <new-work-directory>" >&2
    exit 2
fi

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
source "$here/board.conf"
repo=$(cd "$here/../../.." && pwd)
vendor=$(realpath "$1")
boot=$(realpath "$2")
kernel=$(realpath "$3")
sdk=$(realpath "$4")
work=$5
kver=$KERNEL_RELEASE
prefix=/opt/unplugged-sdk/arm64
version=$(tr -d '[:space:]' < "$repo/native/shell/version.txt")
[[ $version =~ ^[0-9A-Za-z._-]+$ ]] || { echo "Invalid application version" >&2; exit 1; }

for cmd in awk curl depmod dpkg-deb e2fsck losetup mkfs.ext4 mount mountpoint openssl \
    python3 qemu-aarch64-static realpath rsync sgdisk sha256sum simg2img ssh-keygen sudo tar xz; do
    command -v "$cmd" >/dev/null || { echo "Missing required command: $cmd" >&2; exit 1; }
done
sudo -n true || { echo "Passwordless sudo is required for image assembly" >&2; exit 1; }
printf '%s  %s\n' "$VENDOR_SHA" "$vendor" "$BOOT_IMAGE_SHA" "$boot" | sha256sum -c -
(cd "$kernel" && sha256sum -c SHA256SUMS)
(cd "$sdk" && sha256sum -c SHA256SUMS)
test -s "$kernel/rootfs/lib/modules/$kver/modules.dep"
test -x "$sdk/shell/unplugged_shell"
test -f "$sdk/sysroot$prefix/lib/libmpv.so.2"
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

set +o pipefail
xz -dc "$boot" | dd of="$work/boot-region.bin" bs=1M count="$BOOT_REGION_MIB" iflag=fullblock status=none
dd_status=$?
set -o pipefail
test "$dd_status" -eq 0
test "$(stat -c %s "$work/boot-region.bin")" -eq $((BOOT_REGION_MIB * 1048576)) ||
    { echo "Incomplete Radxa boot region" >&2; exit 1; }
image="$work/$IMAGE_NAME"
truncate -s "$IMAGE_SIZE" "$image"
dd if="$work/boot-region.bin" of="$image" bs=1M conv=notrunc status=none
sgdisk -e -G "$image" >/dev/null
sgdisk -d 3 -n "3:$ROOT_START_SECTOR:0" -t 3:8300 -c 3:rootfs -A 3:set:2 "$image" >/dev/null
start=$(sgdisk -i 3 "$image" | awk '/First sector/ {print $3}')
last=$(sgdisk -i 3 "$image" | awk '/Last sector/ {print $3}')
partuuid=$(sgdisk -i 3 "$image" | awk -F ': ' '/Partition unique GUID/ {print tolower($2)}')
test "$start" = "$ROOT_START_SECTOR" && test -n "$last" && test -n "$partuuid"
sgdisk -i 3 "$image" | grep -q '^Attribute flags: 0000000000000004$'
image_loop=$(sudo losetup --find --show --offset "$((start * 512))" \
    --sizelimit "$(((last - start + 1) * 512))" "$image")
sudo mkfs.ext4 -q -L rootfs "$image_loop"
sudo mount -o nodev,nosuid "$image_loop" "$work/image-root"
root="$work/image-root"

sudo rsync -aHAX --numeric-ids \
    --exclude='/boot/***' --exclude='/usr/lib/modules/***' \
    --exclude='/home/pi/***' --exclude='/root/***' \
    --exclude='/etc/ssh/ssh_host_*' --exclude='/etc/ssl/private/***' \
    --exclude='/etc/NetworkManager/system-connections/***' \
    --exclude='/var/lib/NetworkManager/***' --exclude='/var/lib/systemd/random-seed' \
    --exclude='/var/log/***' --exclude='/var/cache/***' --exclude='/tmp/***' \
    --exclude='/run/***' "$work/vendor-root/" "$root/"
sudo umount "$work/vendor-root"
sudo losetup -d "$vendor_loop"
vendor_loop=
rm -f "$work/vendor-rootfs.raw"

sudo install -d "$root/boot/extlinux" "$root/usr/lib/linux-image-$kver/rockchip" \
    "$root/usr/lib/modules" "$root/etc/ld.so.conf.d" "$root/etc/unplugged" \
    "$root/etc/systemd/system/multi-user.target.wants" "$root/etc/udev/rules.d" \
    "$root/etc/modules-load.d" "$root/etc/modprobe.d" "$root/usr/local/sbin" \
    "$root/home/pi" "$root/root" "$root/var/log" "$root/var/cache" "$root/run"
sudo chmod 700 "$root/root"
sudo install -d -m 1777 "$root/tmp" "$root/var/tmp"
sudo rsync -a "$kernel/rootfs/lib/modules/$kver/" "$root/usr/lib/modules/$kver/"
sudo install -m 644 "$kernel/build/arch/arm64/boot/Image" "$root/boot/vmlinuz-$kver"
sudo install -m 644 "$kernel/build/arch/arm64/boot/dts/rockchip/$DTB" \
    "$root/usr/lib/linux-image-$kver/rockchip/$DTB"
sudo depmod -b "$root" "$kver"
modinfo -b "$root" -k "$kver" -F alias mt76x2u | grep -qi 'v0E8Dp7612'
modinfo -b "$root" -k "$kver" -F alias 8821cu | grep -qi 'v0BDApC820'
sudo install -m 644 "$here/$CPUFREQ_CONF" "$root/etc/modules-load.d/"
sudo install -m 644 "$repo/native/shell/8821cu.conf" "$root/etc/modprobe.d/"
sudo install -m 644 "$here/asound.conf" "$root/etc/asound.conf"
printf 'GOVERNOR="performance"\n' | sudo tee "$root/etc/default/cpufrequtils" >/dev/null
printf 'PARTUUID=%s / ext4 defaults 0 1\n' "$partuuid" | sudo tee "$root/etc/fstab" >/dev/null
sudo tee "$root/boot/extlinux/extlinux.conf" >/dev/null <<EOF
default unplugged
menu title $BOARD_MENU_TITLE
prompt 0
timeout 10
label unplugged
    linux /boot/vmlinuz-$kver
    fdt /usr/lib/linux-image-$kver/rockchip/$DTB
    append root=PARTUUID=$partuuid rootwait rw console=$CONSOLE console=tty1 earlycon coherent_pool=2M irqchip.gicv3_pseudo_nmi=0 $CMDLINE_EXTRA
EOF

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

for unit in unplugged.service unplugged-update.service unplugged-usb-mount@.service unplugged-identity.service \
    unplugged-performance.service unplugged-sources.service unplugged-wifi-watchdog.service; do
    sudo install -m 644 "$repo/native/shell/$unit" "$root/etc/systemd/system/"
done
for unit in unplugged.service unplugged-identity.service unplugged-performance.service unplugged-sources.service \
    unplugged-wifi-watchdog.service; do
    sudo ln -sfn "/etc/systemd/system/$unit" "$root/etc/systemd/system/multi-user.target.wants/$unit"
done
for rule in 99-unplugged-usb.rules 41-unplugged-wifi.rules; do
    sudo install -m 644 "$repo/native/shell/$rule" "$root/etc/udev/rules.d/"
done
for helper in unplugged-identity unplugged-performance unplugged-usb-mount unplugged-usb-umount \
    unplugged-set-timezone unplugged-power unplugged-sources-apply unplugged-wifi-watchdog unplugged-update; do
    sudo install -m 755 "$repo/native/shell/$helper.sh" "$root/usr/local/sbin/$helper"
done
sudo install -m 440 "$repo/native/rk3588/image/020-unplugged.sudoers" "$root/etc/sudoers.d/020-unplugged"
sudo visudo -c -f "$root/etc/sudoers.d/020-unplugged"
sudo install -d "$root/etc/systemd/system/unplugged.service.d" "$root/etc/systemd/system/unplugged-identity.service.d" "$root/etc/NetworkManager/conf.d" \
    "$root/etc/NetworkManager/system-connections" "$root/etc/systemd/user"
sudo tee "$root/etc/systemd/system/unplugged.service.d/radxa.conf" >/dev/null <<EOF
[Service]
Environment=SH_VIDEO_DEVICE=$VIDEO_DEVICE
Environment=SH_AUDIO_DEVICE=$AUDIO_DEVICE
Environment=SH_AUDIO_PCM_DEVICE=$AUDIO_PCM_DEVICE
EOF
printf '[Service]\nEnvironment=UNPLUGGED_IDENTITY_PREFIX=%s\n' "$HOSTNAME" |
    sudo tee "$root/etc/systemd/system/unplugged-identity.service.d/radxa.conf" >/dev/null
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
for unit in pipewire.service pipewire.socket pipewire-pulse.service pipewire-pulse.socket wireplumber.service; do
    sudo ln -sfn /dev/null "$root/etc/systemd/user/$unit"
done
sudo ln -sfn /lib/systemd/system/multi-user.target "$root/etc/systemd/system/default.target"
sudo ln -sfn /dev/null "$root/etc/systemd/system/gdm.service"
if [ -n "${SSH_AUTHORIZED_KEY:-}" ]; then
    # Debug images only: key-only root SSH. Password auth stays off.
    key=$(realpath "$SSH_AUTHORIZED_KEY")
    test -s "$key" || { echo "SSH_AUTHORIZED_KEY is empty or missing" >&2; exit 1; }
    sudo install -d -m 700 -o 0 -g 0 "$root/root/.ssh"
    sudo install -m 600 -o 0 -g 0 "$key" "$root/root/.ssh/authorized_keys"
    sudo ssh-keygen -q -t ed25519 -N '' -f "$root/etc/ssh/ssh_host_ed25519_key"
    sudo ssh-keygen -q -t rsa -b 3072 -N '' -f "$root/etc/ssh/ssh_host_rsa_key"
    sudo ssh-keygen -q -t ecdsa -N '' -f "$root/etc/ssh/ssh_host_ecdsa_key"
    sudo install -d "$root/etc/ssh/sshd_config.d"
    if ! sudo grep -q '^Include /etc/ssh/sshd_config.d/' "$root/etc/ssh/sshd_config"; then
        sudo sed -i '1i Include /etc/ssh/sshd_config.d/*.conf' "$root/etc/ssh/sshd_config"
    fi
    sudo tee "$root/etc/ssh/sshd_config.d/99-unplugged-debug.conf" >/dev/null <<'EOF'
# Debug access. Key-only; never enable password authentication.
PermitRootLogin prohibit-password
PubkeyAuthentication yes
PasswordAuthentication no
KbdInteractiveAuthentication no
EOF
    # A locked password is refused by some PAM account stacks even for key
    # logins. Give root a random hash; password authentication is off above.
    hash=$(openssl rand -base64 24 | openssl passwd -6 -stdin)
    sudo python3 - "$root/etc/shadow" "$hash" <<'PY'
import sys
path, h = sys.argv[1], sys.argv[2]
lines = open(path, encoding="utf-8").read().splitlines(True)
for i, line in enumerate(lines):
    if line.startswith("root:"):
        f = line.rstrip("\n").split(":")
        f[1] = h
        lines[i] = ":".join(f) + "\n"
        break
else:
    raise SystemExit("no root entry in shadow")
open(path, "w", encoding="utf-8").write("".join(lines))
PY
    sudo install -d "$root/etc/systemd/system/multi-user.target.wants"
    sudo ln -sfn /usr/lib/systemd/system/ssh.service \
        "$root/etc/systemd/system/multi-user.target.wants/ssh.service"
    sudo rm -f "$root/etc/systemd/system/display-manager.service" \
        "$root/etc/systemd/system/sockets.target.wants/ssh.socket"
else
    sudo ln -sfn /dev/null "$root/etc/systemd/system/ssh.service"
    sudo ln -sfn /dev/null "$root/etc/systemd/system/ssh.socket"
    sudo rm -f "$root/etc/systemd/system/display-manager.service" \
        "$root/etc/systemd/system/multi-user.target.wants/ssh.service" \
        "$root/etc/systemd/system/sockets.target.wants/ssh.socket"
fi
for unit in friendlyelec_firstuse.service friendlyelec_leds.service brcm_patchram_plus.service lcd2usb.service setup-eth-smp.service; do
    sudo rm -f "$root/etc/systemd/system/multi-user.target.wants/$unit"
done
printf '%s\n' "$HOSTNAME" | sudo tee "$root/etc/hostname" >/dev/null
printf '127.0.0.1 localhost\n127.0.1.1 %s\n::1 localhost ip6-localhost ip6-loopback\n' "$HOSTNAME" |
    sudo tee "$root/etc/hosts" >/dev/null
sudo truncate -s 0 "$root/etc/machine-id"
sudo ln -sfn /etc/machine-id "$root/var/lib/dbus/machine-id"
printf 'HW=%s\nRAM=%s\nCAPS=%s\nBUILD=%s\n' \
    "$STAMP_HW" "$STAMP_RAM" "$STAMP_CAPS" "$STAMP_BUILD" |
    sudo tee "$root/etc/unplugged-release" >/dev/null

sudo install -m 755 "$(command -v qemu-aarch64-static)" "$root/usr/bin/qemu-aarch64-static"
for user in pi root; do sudo chroot "$root" /usr/bin/qemu-aarch64-static /usr/sbin/usermod -L "$user"; done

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
if [ -n "${SSH_AUTHORIZED_KEY:-}" ]; then
    test -s "$root/etc/ssh/ssh_host_ed25519_key"
else
    test ! -e "$root/etc/ssh/ssh_host_ed25519_key"
    test -L "$root/etc/systemd/system/ssh.service"
fi
test -s "$root/usr/lib/firmware/mt7662.bin"
test -s "$root/usr/lib/firmware/mt7662_rom_patch.bin"
sync
sudo umount "$root"
sudo e2fsck -fn "$image_loop"
sudo losetup -d "$image_loop"
image_loop=
sgdisk -v "$image"
(cd "$work" && sha256sum "$(basename "$image")" > SHA256SUMS)
echo "IMAGE_READY=$image"

#!/bin/bash
#
# Board-level rootfs overlay: ssh access, hostname, static network, HDR probe.
#
#   sudo ./inject-rootfs.sh [--board ubuntu-noble-desktop-arm64] [--osdir <dir>]
#
# Idempotent: the untouched image is saved as rootfs.img.pre-overlay on the
# first run and reused afterwards.
#
set -euo pipefail

SD_FUSE=${SD_FUSE:-/home/builder/cm3588/sd-fuse}
BOARD=${BOARD:-ubuntu-noble-desktop-arm64}
OSDIR=""
MNT=${MNT:-/mnt/cmroot}
PUBKEY=${PUBKEY:-'ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIJGhAfnAqciwEnCMSwFweEGKQdvlG5qpd3t4apsnqbal builder@HTPC'}
HDR_PROBE=${HDR_PROBE:-/home/builder/cm3588/hdmirx_hdr}
ENABLE_SSH=${ENABLE_SSH:-1}
case "$ENABLE_SSH" in 0|1) ;; *) echo "ENABLE_SSH must be 0 or 1" >&2; exit 2 ;; esac

while [ $# -gt 0 ]; do
    case "$1" in
        --board) BOARD=$2; shift 2 ;;
        --osdir) OSDIR=$2; shift 2 ;;
        -h|--help) sed -n '2,12p' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done
OSDIR=${OSDIR:-$SD_FUSE/$BOARD}

IMG=$OSDIR/rootfs.img
BASE=$IMG.pre-overlay
RAW=$OSDIR/rootfs.inject.raw

[ -f "$IMG" ] || { echo "no rootfs image at $IMG" >&2; exit 1; }

if [ ! -f "$BASE" ]; then
    echo "saving pristine rootfs.img -> $(basename "$BASE")"
    cp --sparse=always "$IMG" "$BASE"
fi

echo "unpacking rootfs"
simg2img "$BASE" "$RAW"

sudo mkdir -p "$MNT"
sudo mount -o loop "$RAW" "$MNT"
trap 'sync; sudo umount "$MNT" || true' EXIT

# Developer images can retain SSH; customer images explicitly disable it.
if [ "$ENABLE_SSH" = "1" ]; then
    sudo install -d -m 700 -o 1000 -g 1000 "$MNT/home/pi/.ssh"
    printf '%s\n' "$PUBKEY" | sudo tee "$MNT/home/pi/.ssh/authorized_keys" >/dev/null
    sudo chown 1000:1000 "$MNT/home/pi/.ssh/authorized_keys"
    sudo chmod 600 "$MNT/home/pi/.ssh/authorized_keys"

    sudo mkdir -p "$MNT/etc/systemd/system/multi-user.target.wants"
    sudo ln -sf /lib/systemd/system/ssh.service "$MNT/etc/systemd/system/multi-user.target.wants/ssh.service"
    for unit in ssh.service ssh.socket; do
        if [ -L "$MNT/etc/systemd/system/$unit" ] &&
           [ "$(readlink "$MNT/etc/systemd/system/$unit")" = /dev/null ]; then
            sudo rm "$MNT/etc/systemd/system/$unit"
        fi
    done
else
    sudo rm -f "$MNT/home/pi/.ssh/authorized_keys" "$MNT/root/.ssh/authorized_keys" \
        "$MNT/etc/systemd/system/multi-user.target.wants/ssh.service" \
        "$MNT/etc/systemd/system/sockets.target.wants/ssh.socket" \
        "$MNT/etc/systemd/system/sshd.service"
    sudo install -d "$MNT/etc/systemd/system"
    sudo ln -sf /dev/null "$MNT/etc/systemd/system/ssh.service"
    sudo ln -sf /dev/null "$MNT/etc/systemd/system/ssh.socket"
    for kind in rsa ecdsa ed25519 dsa; do
        sudo rm -f "$MNT/etc/ssh/ssh_host_${kind}_key" \
            "$MNT/etc/ssh/ssh_host_${kind}_key.pub"
    done
    echo "  SSH disabled; developer access and cloned host keys removed"
    # An empty machine-id is populated by systemd on each device's first boot.
    printf '' | sudo tee "$MNT/etc/machine-id" >/dev/null
    sudo install -d "$MNT/var/lib/dbus"
    sudo ln -sf /etc/machine-id "$MNT/var/lib/dbus/machine-id"
fi

# Hostname. A placeholder only: unplugged-identity.service replaces it at first
# boot with unplugged-cm3588-<SoC serial>, which is the one identifier that is
# unique per board and survives a reflash.
printf 'cm3588\n' | sudo tee "$MNT/etc/hostname" >/dev/null
if grep -q '^127\.0\.1\.1' "$MNT/etc/hosts"; then
    sudo sed -i 's/^127\.0\.1\.1.*/127.0.1.1 cm3588/' "$MNT/etc/hosts"
else
    printf '127.0.1.1 cm3588\n' | sudo tee -a "$MNT/etc/hosts" >/dev/null
fi

# HDR metadata probe (static aarch64)
if [ -f "$HDR_PROBE" ]; then
    sudo install -m 755 "$HDR_PROBE" "$MNT/usr/local/bin/hdmirx_hdr"
fi

# --- Audio -------------------------------------------------------------
# ALSA's default PCM must be the HDMI transmitter, not PipeWire.
#
# The RK3588 HDMI receiver reports no ELD to this image, so WirePlumber never
# creates an HDMI sink: PipeWire exposes only a "Dummy Output". pipewire-alsa
# symlinks /etc/alsa/conf.d/99-pipewire-default.conf, which points ALSA's
# "default" at that server — so a player that trusts "default" plays into
# nothing. The shell selects spdif_hbr for bitstream and spdif_pcm for PCM.
#
# spdif_hbr must accept the AES0..AES3 channel-status args mpv appends for
# bitstream; a compound "pcm.!default" does not inherit @args (the pipewire
# node wins), hence the alias. Card addressed by NAME: probe order assigns the
# index. HDMI-A-1 is hdmi0 on this carrier; the shell's SH_AUDIO_DEVICE
# overrides the device for a board on the second port.
sudo tee "$MNT/etc/asound.conf" >/dev/null <<'EOF'
# Unplugged: ALSA default -> HDMI output (HDMI-A-1 = rockchiphdmi0).
pcm.spdif_out {
    @args [ CARD DEV AES0 AES1 AES2 AES3 ]
    @args.CARD { type string default "rockchiphdmi0" }
    @args.DEV  { type integer default 0 }
    @args.AES0 { type integer default 0x04 }
    @args.AES1 { type integer default 0x82 }
    @args.AES2 { type integer default 0x00 }
    @args.AES3 { type integer default 0x02 }
    type hooks
    slave.pcm {
        type hw
        card $CARD
        device $DEV
    }
    hooks.0 {
        type ctl_elems
        hook_args [
            {
                name "IEC958 Playback Default"
                interface PCM
                optional true
                lock true
                preserve true
                value [ $AES0 $AES1 $AES2 $AES3 ]
            }
        ]
    }
}
pcm.spdif_hbr {
    @args [ CARD DEV AES0 AES1 AES2 AES3 ]
    @args.CARD { type string default "rockchiphdmi0" }
    @args.DEV  { type integer default 0 }
    @args.AES0 { type integer default 0x04 }
    @args.AES1 { type integer default 0x82 }
    @args.AES2 { type integer default 0x00 }
    @args.AES3 { type integer default 0x01 }
    type hooks
    slave.pcm {
        type hw
        card $CARD
        device $DEV
    }
    hooks.0 {
        type ctl_elems
        hook_args [
            {
                interface PCM
                name "IEC958 Playback Default"
                lock true
                preserve true
                value [ $AES0 $AES1 $AES2 $AES3 ]
            }
        ]
    }
}
pcm.spdif_pcm {
    @args [ CARD DEV ]
    @args.CARD { type string default "rockchiphdmi0" }
    @args.DEV  { type integer default 0 }
    type hooks
    slave.pcm {
        type hw
        card $CARD
        device $DEV
    }
    hooks.0 {
        type ctl_elems
        hook_args [
            {
                interface PCM
                name "IEC958 Playback Default"
                lock true
                preserve true
                value [ 0x04 0x82 0x00 0x01 ]
            }
        ]
    }
}
pcm.!default spdif_pcm
ctl.!default {
    type hw
    card "rockchiphdmi0"
}
EOF
sudo chmod 644 "$MNT/etc/asound.conf"

# CPUFREQ. The base image's /etc/init.d/cpufrequtils runs AFTER our early
# unplugged-performance.service and resets every policy to ITS default,
# "ondemand" — measured on 2026-11-30: the boards ran 408 MHz idle and
# 1.2-1.6 GHz under load instead of the pinned 1.8/2.3 GHz, so the CPU rows on
# the page moved. The default file makes that later run ask for the same
# governor our service already set.
sudo tee "$MNT/etc/default/cpufrequtils" >/dev/null <<'EOF'
# Unplugged: pin the CPUs; the base image's cpufrequtils default is ondemand.
GOVERNOR="performance"
EOF
sudo chmod 644 "$MNT/etc/default/cpufrequtils"

# The appliance has no sound server: PipeWire/WirePlumber are only there
# because the base image is a desktop. Their dummy sink must never win the
# player's AO, so mask them system-wide for all users.
sudo install -d "$MNT/etc/systemd/user"
for u in pipewire.service pipewire.socket pipewire-pulse.service \
         pipewire-pulse.socket wireplumber.service; do
    sudo ln -sf /dev/null "$MNT/etc/systemd/user/$u"
done

# DHCP Ethernet via NetworkManager (matches any ethernet device). The address
# is not baked: an image cannot know the network it will land on, and the panel
# and page show whatever DHCP gives. The hostname goes in the DHCP request, so
# the router's client list matches the board's own name.
sudo install -d -m 700 "$MNT/etc/NetworkManager/system-connections"
sudo tee "$MNT/etc/NetworkManager/system-connections/unplugged-eth.nmconnection" >/dev/null <<'EOF'
[connection]
id=unplugged-eth
type=ethernet
autoconnect=true
autoconnect-priority=100
dhcp-send-hostname=yes

[ipv4]
method=auto

[ipv6]
method=ignore
EOF
sudo chmod 600 "$MNT/etc/NetworkManager/system-connections/unplugged-eth.nmconnection"

sync
sudo umount "$MNT"
trap - EXIT

echo "repacking rootfs"
img2simg "$RAW" "$IMG.new"
mv "$IMG.new" "$IMG"
rm -f "$RAW"
echo INJECT_DONE

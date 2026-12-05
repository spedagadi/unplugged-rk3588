#!/bin/bash
#
# Install the Unplugged application payload into the image rootfs.
#
#   sudo ./inject-app.sh --app <unplugged-app-arm64-*.tgz> [--version 0.1.0]
#
# Runs in WSL, after inject-sdk.sh. Idempotent: the payload directory is
# replaced, never merged, so a stale file from an older build cannot survive.
#
# What it adds on top of the SDK:
#   /home/pi/shell        the shell, the page, the helper scripts, the indexer
#   /home/pi/models       the ML grade models
#   /home/pi/.unplugged   curated settings + factory presets (no library DB)
#   /etc/systemd/system   unplugged.service, the USB mount unit
#   /usr/local/sbin       the USB mount helpers the udev rule calls
#   /etc/udev/rules.d     the USB hotplug rule
#   /lib/modules/<kv>/extra/8821cu.ko + /etc/modprobe.d
#   /etc/unplugged-release, /home/pi/shell/version.txt
#
# The library database is deliberately absent: the first boot scans the drive.
# The image boots to multi-user.target with no display manager — the shell owns
# the panel.
#
set -euo pipefail

SD_FUSE=${SD_FUSE:-/home/builder/cm3588/sd-fuse}
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
BOARD=${BOARD:-ubuntu-noble-desktop-arm64}
VERSION=${VERSION:-0.1.0}
KVER=${KVER:-6.1.141}
# The RAM the image is built and gated for. patch-dtbo.py caps the kernel with
# mem=4G cma=1G, so 4G is what this card actually has; the stamp must say so or
# the board reports a hardware it is not.
PLATFORM_RAM=${PLATFORM_RAM:-4G}
MNT=${MNT:-/mnt/cmapp}
APP=""

while [ $# -gt 0 ]; do
    case "$1" in
        --app)     APP=$2; shift 2 ;;
        --version) VERSION=$2; shift 2 ;;
        --board)   BOARD=$2; shift 2 ;;
        -h|--help) sed -n '2,12p' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done
[ -n "$APP" ] && [ -f "$APP" ] || { echo "usage: $0 --app <tgz>" >&2; exit 2; }
APP=$(cd "$(dirname "$APP")" && pwd)/$(basename "$APP")

OSDIR=$SD_FUSE/$BOARD
IMG=$OSDIR/rootfs.img
RAW=$OSDIR/rootfs.app.raw
[ -f "$IMG" ] || { echo "no rootfs image at $IMG" >&2; exit 1; }

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
tar -xzf "$APP" -C "$STAGE"
[ -x "$STAGE/shell/unplugged_shell" ] || { echo "payload has no shell binary" >&2; exit 1; }
[ -f "$STAGE/shell/wifi_ctl.sh" ] || { echo "payload has no Wi-Fi scripts" >&2; exit 1; }

echo "unpacking rootfs"
simg2img "$IMG" "$RAW"
sudo mkdir -p "$MNT"
sudo mount -o loop "$RAW" "$MNT"
trap 'sync; sudo umount "$MNT" || true; rm -rf "$STAGE"; rm -f "$RAW"' EXIT

# --- payload: replaced wholesale ----------------------------------------
# VERSIONED APP LAYOUT. The updater installs a signed release BESIDE the
# running one and switches a symlink atomically; /home/pi/shell and
# /home/pi/models are the links the service runs through. The app tree is
# root-owned: the shell (pi) must not be able to rewrite itself.
echo "installing the application"
APPDIR="$MNT/opt/unplugged/app/$VERSION"
sudo rm -rf "$MNT/home/pi/shell" "$MNT/home/pi/models" "$MNT/opt/unplugged/app"
sudo install -d -o 0 -g 0 "$APPDIR"
sudo cp -a "$STAGE/shell" "$APPDIR/shell"
sudo cp -a "$STAGE/models" "$APPDIR/models"
printf '%s\n' "$VERSION" | sudo tee "$APPDIR/shell/version.txt" >/dev/null
sudo chown -R 0:0 "$MNT/opt/unplugged"
sudo chmod -R a+rX "$MNT/opt/unplugged"
# RELATIVE links on purpose: the image build (and its verify pass) reads
# through $MNT/home/pi/shell, where an absolute /opt/... target would resolve
# against the BUILD HOST and fail. ../../opt from /home/pi is /opt.
sudo ln -s "../../opt/unplugged/app/$VERSION/shell" "$MNT/home/pi/shell"
sudo ln -s "../../opt/unplugged/app/$VERSION/models" "$MNT/home/pi/models"
# THE TRUST ANCHOR LIVES IN THE IMAGE, outside the app tree: an app update can
# never replace the key that judges it. Absent = every update fails closed.
if [ -f "$STAGE/shell/release_pub.pem" ]; then
    sudo install -d "$MNT/etc/unplugged"
    sudo install -m 644 "$STAGE/shell/release_pub.pem" \
        "$MNT/etc/unplugged/release_pub.pem"
else
    echo "  WARNING: no release_pub.pem in the payload — updates fail closed"
fi
# The library database and the hidden list are user state, not image content.
sudo rm -rf "$MNT/home/pi/.unplugged_mpv"
sudo install -d -o 1000 -g 1000 "$MNT/home/pi/.unplugged/presets"
sudo rm -f "$MNT/home/pi/.unplugged/presets"/*.ini
sudo install -m 644 -o 1000 -g 1000 "$STAGE/seed/s3_shell.ini" \
    "$MNT/home/pi/.unplugged/s3_shell.ini"
sudo cp -a "$STAGE/seed/presets/." "$MNT/home/pi/.unplugged/presets/"
# The banner's brand mark, where ui.cpp looks for it. The PARENT is created
# explicitly: `install -d` on the child left ~/.unplugged_mpv owned by root,
# which meant pi could not create library.db in it and the first scan died with
# "unable to open database file" — no drive was ever indexed.
sudo install -d -o 1000 -g 1000 "$MNT/home/pi/.unplugged_mpv"
sudo install -d -o 1000 -g 1000 "$MNT/home/pi/.unplugged_mpv/assets"
sudo install -m 644 -o 1000 -g 1000 \
    "$STAGE/seed/assets/unplugged-mark-64.png" \
    "$MNT/home/pi/.unplugged_mpv/assets/unplugged-mark-64.png"
# No OMDb key FILE is installed: it ships masked inside the indexer module
# (media/omdb_key_generated.py), like the Windows renderer. A user can still
# drop ~/.unplugged_mpv/omdb.key to override it without a rebuild.
# Only USER STATE is pi-owned; the app symlinks resolve into the root-owned
# versioned tree on purpose.
sudo chown -R 1000:1000 "$MNT/home/pi/.unplugged" "$MNT/home/pi/.unplugged_mpv"

# --- system files -------------------------------------------------------
# INSTALL WHAT THE PAYLOAD CARRIES, NOT A LIST OF NAMES. This used to be a
# hardcoded list, and the Wi-Fi watchdog — present in the payload — was never
# installed because this script on the build machine was older than the
# payload. A list here and a list there is a silent-drop machine; the payload
# is the single source of truth, and the check below fails the build if a unit
# it carries was not installed and enabled.
echo "installing units, udev rules and helpers from the payload"
sudo install -d "$MNT/usr/local/sbin" "$MNT/etc/systemd/system" \
                "$MNT/etc/udev/rules.d"
for f in "$STAGE"/system/*; do
    [ -f "$f" ] || continue
    case "$(basename "$f")" in
        *.service) sudo install -m 644 "$f" "$MNT/etc/systemd/system/" ;;
        *.rules)   sudo install -m 644 "$f" "$MNT/etc/udev/rules.d/" ;;
        *)         sudo install -m 755 "$f" "$MNT/usr/local/sbin/" ;;
    esac
done

# The run directory is the SHELL's (uid 1000) in the image, not only at run
# time: the sources helper runs as root before the shell and would otherwise
# create it root-owned, and every marker the shell writes then fails — no Wi-Fi
# join feedback and no live library reload.
sudo install -d -o 1000 -g 1000 -m 755 "$MNT/home/pi/.unplugged/run"
sudo find "$MNT/home/pi/.unplugged/run" -mindepth 1 -delete 2>/dev/null || true

# The appliance's whole privilege surface, as an explicit list rather than a
# blanket rule: nmcli for Wi-Fi, one systemctl restart for a restore, and the
# diagnostics reads. Validated here so a typo cannot lock the shell out.
echo "installing the sudo policy"
sudo install -m 440 "$HERE/../../rk3588/image/020-unplugged.sudoers" \
    "$MNT/etc/sudoers.d/020-unplugged"
sudo visudo -c -f "$MNT/etc/sudoers.d/020-unplugged" || {
    echo "sudoers rule does not parse" >&2; exit 1; }

# --- Wi-Fi module -------------------------------------------------------
echo "installing 8821cu for $KVER"
# /lib is the path depmod and udev use (merged-usr makes it /usr/lib on disk).
sudo install -d "$MNT/lib/modules/$KVER/extra"
sudo install -m 644 "$STAGE/module/8821cu.ko" "$MNT/lib/modules/$KVER/extra/"
sudo install -m 644 "$STAGE/module/8821cu.conf" "$MNT/etc/modprobe.d/"
# Generate modules.dep/modules.alias INSIDE the image so udev hotplug finds
# the module by the dongle's USB id without any first-boot step.
sudo depmod -b "$MNT" "$KVER"
grep -q 'extra/8821cu.ko' "$MNT/lib/modules/$KVER/modules.dep" || {
    echo "depmod did not register 8821cu" >&2; exit 1; }

# NetworkManager's Wi-Fi power save is off for the same reason the driver's is
# (see the shell tree's 8821cu.conf): max PS parked the station and the stick
# stopped passing TCP while still answering ICMP. A connection profile can
# override this row, but a freshly joined network must get OFF by default.
sudo install -d "$MNT/etc/NetworkManager/conf.d"
printf '[connection]\nwifi.powersave = 2\n' |
    sudo tee "$MNT/etc/NetworkManager/conf.d/wifi-powersave-off.conf" >/dev/null
sudo chmod 644 "$MNT/etc/NetworkManager/conf.d/wifi-powersave-off.conf"

# --- boot policy --------------------------------------------------------
# One appliance on one panel: the shell starts on multi-user.target and no
# display manager competes for DRM master.
sudo install -d "$MNT/etc/systemd/system/multi-user.target.wants"
sudo ln -sf /etc/systemd/system/unplugged.service \
    "$MNT/etc/systemd/system/multi-user.target.wants/unplugged.service"
sudo ln -sf /etc/systemd/system/unplugged-identity.service \
    "$MNT/etc/systemd/system/multi-user.target.wants/unplugged-identity.service"
sudo ln -sf /etc/systemd/system/unplugged-performance.service \
    "$MNT/etc/systemd/system/multi-user.target.wants/unplugged-performance.service"
sudo ln -sf /etc/systemd/system/unplugged-sources.service \
    "$MNT/etc/systemd/system/multi-user.target.wants/unplugged-sources.service"
sudo ln -sf /etc/systemd/system/unplugged-wifi-watchdog.service \
    "$MNT/etc/systemd/system/multi-user.target.wants/unplugged-wifi-watchdog.service"
sudo ln -sf /lib/systemd/system/multi-user.target \
    "$MNT/etc/systemd/system/default.target"
sudo ln -sf /dev/null "$MNT/etc/systemd/system/gdm.service"
sudo rm -f "$MNT/etc/systemd/system/display-manager.service"

# EVERY UNIT THE PAYLOAD CARRIES MUST BE INSTALLED AND ENABLED, or the image
# silently ships a feature that is not there. This is the check that would have
# caught the missing Wi-Fi watchdog, and it turns a stale build script into a
# failed build instead of a broken flash.
for f in "$STAGE"/system/*.service; do
    n=$(basename "$f")
    sudo test -f "$MNT/etc/systemd/system/$n" || {
        echo "FAIL: unit carried by the payload was not installed: $n" >&2
        exit 1; }
    case "$n" in
        *@.service) continue ;;                     # templates: per instance
        # ON DEMAND ONLY: starting the updater at boot would apply releases
        # without the user asking. Its unit exists but is never enabled.
        unplugged-update.service) continue ;;
    esac
    sudo test -L "$MNT/etc/systemd/system/multi-user.target.wants/$n" || {
        echo "FAIL: unit carried by the payload was not enabled: $n" >&2
        exit 1; }
done
for f in "$STAGE"/system/*; do
    [ -f "$f" ] || continue
    n=$(basename "$f")
    case "$n" in
        *.service) sudo test -f "$MNT/etc/systemd/system/$n" ;;
        *.rules)   sudo test -f "$MNT/etc/udev/rules.d/$n" ;;
        *)         sudo test -x "$MNT/usr/local/sbin/$n" ;;
    esac || { echo "FAIL: payload system file not installed: $n" >&2; exit 1; }
done

# --- release stamp ------------------------------------------------------
# The APPLICATION reads /etc/unplugged-release and prints ONE token:
#   CM3588-8G-261123T1549-DHM-FFE6FD     (HW RAM BUILT CAPS BUILD)
# That is what identifies an image; the app version alone does not. The shell
# parses HW=/RAM=/BUILT=/CAPS=/SDK=/BUILD= — the previous lower-case summary
# made every flashed card report "firmware unknown".
echo "writing the release stamp"
# (version.txt was written into $APPDIR above and is root-owned with the app.)
SDK_ID=""
BUILD_ID=""
if [ -f "$MNT/etc/unplugged-sdk-version" ]; then
    PKG=$(sed -n -e 's/^image built with:[[:space:]]*//p' \
                 -e 's/^package:[[:space:]]*//p' \
                 "$MNT/etc/unplugged-sdk-version" | head -1)
    SDK_ID=$(printf '%s' "$PKG" | sed 's/\.tgz$//' | cut -c1-24)
    BUILD_ID=$(printf '%s' "$PKG" |
        sed -n 's/.*-\([0-9a-f]\{6\}\)[0-9a-f]\{6,\}-lp.*/\1/p')
fi
[ -n "$BUILD_ID" ] || BUILD_ID=000000
BUILD_ID=$(printf '%s' "$BUILD_ID" | tr 'a-f' 'A-F')
BUILT=$(date -u +%Y-%m-%dT%H:%M:%SZ)
{
    echo "# Unplugged image build signature — read by the application, never"
    echo "# edited by hand. Generate with tools/make_release_stamp.sh."
    echo "HW=CM3588"
    echo "RAM=$PLATFORM_RAM"
    echo "BUILT=$BUILT"
    echo "CAPS=DVFEL,HDR10OUT,ML"
    echo "SDK=$SDK_ID"
    echo "BUILD=$BUILD_ID"
    echo "# app: $(basename "$APP")"
    echo "# app sha256: $(sha256sum "$APP" | cut -d' ' -f1)"
    echo "# kernel: $KVER"
} | sudo tee "$MNT/etc/unplugged-release" >/dev/null
sudo chmod 644 "$MNT/etc/unplugged-release"

# --- preconditions the runtime depends on -------------------------------
echo "checking runtime preconditions"
fail=0
if [ -f "$MNT/etc/sudoers.d/020-unplugged" ]; then
    echo "  sudoers: narrow appliance rule present"
else
    echo "  sudoers: 020-unplugged missing — the Wi-Fi join will fail" >&2
    fail=1
fi
if [ ! -x "$MNT/usr/bin/nmcli" ]; then
    echo "  NetworkManager: nmcli missing" >&2
    fail=1
else
    echo "  NetworkManager: nmcli present"
fi
if find "$MNT/usr/lib" -name 'libnm-device-plugin-wifi.so' | grep -q .; then
    echo "  NetworkManager: Wi-Fi device plugin present"
else
    echo "  NetworkManager: Wi-Fi device plugin MISSING" >&2
    fail=1
fi
if [ -f "$MNT/usr/bin/python3" ]; then
    echo "  python3: present (library indexer)"
else
    echo "  python3: MISSING (library indexer)" >&2
    fail=1
fi
[ "$fail" -eq 0 ] || { echo "preconditions failed" >&2; exit 1; }

sync
sudo umount "$MNT"
trap - EXIT

# Pack the modified tree back. Without this the mount is discarded and the
# image silently keeps whatever it had (the verifier caught exactly that).
echo "repacking rootfs"
img2simg "$RAW" "$IMG.new"
mv "$IMG.new" "$IMG"
rm -f "$RAW"
rm -rf "$STAGE"

echo "APP INJECTED into $IMG"
echo "  version: $VERSION"
echo "  app:     $(basename "$APP")"
echo "  sha256:  $(sha256sum "$APP" | cut -d' ' -f1)"
#!/bin/bash
#
# Gate the application half of the image, without booting it.
#
#   sudo ./verify-app.sh [--board ubuntu-noble-desktop-arm64] [--version 0.1.0]
#
# Fails if the payload the build claims to have installed is not actually in
# the image, or if development leftovers rode along. This is the check that
# makes "it worked on the board" mean "it is on the card".
#
set -uo pipefail

SD_FUSE=${SD_FUSE:-/home/builder/cm3588/sd-fuse}
BOARD=${BOARD:-ubuntu-noble-desktop-arm64}
VERSION=${VERSION:-0.1.0}
KVER=${KVER:-6.1.141}
MNT=${MNT:-/mnt/cmappverify}

while [ $# -gt 0 ]; do
    case "$1" in
        --board)   BOARD=$2; shift 2 ;;
        --version) VERSION=$2; shift 2 ;;
        -h|--help) sed -n '2,10p' "$0"; exit 0 ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done

OSDIR=$SD_FUSE/$BOARD
IMG=$OSDIR/rootfs.img
RAW=/tmp/verify-app.raw
[ -f "$IMG" ] || { echo "no rootfs image at $IMG" >&2; exit 1; }

simg2img "$IMG" "$RAW"
sudo mkdir -p "$MNT"
sudo mount -o loop,ro "$RAW" "$MNT"
trap 'sudo umount "$MNT" || true; rm -f "$RAW"' EXIT

FAIL=0
ok()   { printf '  OK      %s\n' "$*"; }
bad()  { printf '  FAIL    %s\n' "$*"; FAIL=1; }
need() { [ -e "$1" ] && ok "$2" || bad "$2"; }

echo "=== application ==="
if [ -x "$MNT/home/pi/shell/unplugged_shell" ]; then
    f=$(readelf -h "$MNT/home/pi/shell/unplugged_shell" 2>/dev/null | awk '/Machine:/ {print $2}')
    [ "$f" = "AArch64" ] && ok "unplugged_shell (aarch64)" || bad "unplugged_shell not aarch64"
else
    bad "unplugged_shell missing"
fi
for s in wifi_ctl.sh wifi_scan.py wifi_revert.sh diag_bundle.sh \
         settings_backup.sh rescan_library.sh update_check.sh; do
    [ -x "$MNT/home/pi/shell/$s" ] && ok "$s" || bad "$s missing or not executable"
done
[ -f "$MNT/home/pi/shell/unplugged_mpv/media/library.py" ] \
    && ok "library indexer" || bad "library indexer missing"
n=$(ls "$MNT/home/pi/models"/*.plxgb 2>/dev/null | wc -l)
[ "$n" -ge 3 ] && ok "models ($n)" || bad "models: $n found, expected 3"
[ -f "$MNT/home/pi/.unplugged_mpv/assets/unplugged-mark-64.png" ] \
    && ok "banner brand mark" || bad "banner brand mark missing"
# pi must be able to CREATE library.db here, or the first scan dies.
if [ "$(stat -c %u "$MNT/home/pi/.unplugged_mpv" 2>/dev/null)" = "1000" ]; then
    ok "state dir owned by pi (first scan can create the database)"
else
    bad "state dir not owned by pi — the first scan cannot create library.db"
fi

echo "=== page ==="
if grep -q 'wifiSect' "$MNT/home/pi/shell/www/index.html" 2>/dev/null; then
    ok "Wi-Fi section in the page"
else
    bad "Wi-Fi section not in the page"
fi

echo "=== units and boot policy ==="
need "$MNT/etc/systemd/system/unplugged.service" "unplugged.service"
need "$MNT/etc/systemd/system/unplugged-usb-mount@.service" "USB mount unit"
need "$MNT/etc/udev/rules.d/99-unplugged-usb.rules" "USB udev rule"
if [ -f "$MNT/etc/udev/rules.d/41-unplugged-wifi.rules" ] &&
   grep -q 'usb_modeswitch' "$MNT/etc/udev/rules.d/41-unplugged-wifi.rules"; then
    ok "Wi-Fi zero-CD switch rule"
else
    bad "Wi-Fi zero-CD switch rule missing"
fi
[ -x "$MNT/usr/sbin/usb_modeswitch" ] && ok "usb_modeswitch present" \
    || bad "usb_modeswitch missing"
[ -x "$MNT/usr/local/sbin/unplugged-usb-mount" ] && ok "mount helper" \
    || bad "mount helper missing"
[ -x "$MNT/usr/local/sbin/unplugged-set-timezone" ] && ok "time-zone wrapper" \
    || bad "time-zone wrapper missing"
[ -x "$MNT/usr/local/sbin/unplugged-identity" ] && ok "first-boot identity" \
    || bad "first-boot identity helper missing"
if [ -L "$MNT/etc/systemd/system/multi-user.target.wants/unplugged-identity.service" ]; then
    ok "identity unit enabled"
else
    bad "identity unit not enabled"
fi
[ -x "$MNT/usr/local/sbin/unplugged-performance" ] && ok "clock policy helper" \
    || bad "clock policy helper missing"
[ -x "$MNT/usr/local/sbin/unplugged-power" ] && ok "power wrapper" \
    || bad "power wrapper missing"
[ -x "$MNT/usr/local/sbin/unplugged-sources-apply" ] && ok "network sources helper" \
    || bad "network sources helper missing"
if [ -L "$MNT/etc/systemd/system/multi-user.target.wants/unplugged-sources.service" ]; then
    ok "sources unit enabled"
else
    bad "sources unit not enabled"
fi
for rule in '/usr/local/sbin/unplugged-power' 'restart unplugged-sources.service'; do
    if grep -q "$rule" "$MNT/etc/sudoers.d/020-unplugged" 2>/dev/null; then
        ok "sudoers grants $rule"
    else
        bad "sudoers does not grant $rule"
    fi
done
if [ -L "$MNT/etc/systemd/system/multi-user.target.wants/unplugged-performance.service" ]; then
    ok "clock policy unit enabled"
else
    bad "clock policy unit not enabled"
fi
if [ -L "$MNT/etc/systemd/system/multi-user.target.wants/unplugged.service" ]; then
    ok "unplugged.service enabled"
else
    bad "unplugged.service not enabled"
fi
t=$(readlink "$MNT/etc/systemd/system/default.target" 2>/dev/null)
case "$t" in
    */multi-user.target) ok "default target multi-user" ;;
    *) bad "default target is '$t'" ;;
esac
if [ -L "$MNT/etc/systemd/system/gdm.service" ] &&
   [ "$(readlink "$MNT/etc/systemd/system/gdm.service")" = "/dev/null" ]; then
    ok "gdm masked"
else
    bad "gdm not masked"
fi

echo "=== Wi-Fi ==="
need "$MNT/lib/modules/$KVER/extra/8821cu.ko" "8821cu.ko"
if grep -q 'extra/8821cu.ko' "$MNT/lib/modules/$KVER/modules.dep" 2>/dev/null; then
    ok "8821cu registered in modules.dep"
else
    bad "8821cu not in modules.dep"
fi
need "$MNT/etc/modprobe.d/8821cu.conf" "8821cu modprobe options"
if grep -q 'rtw_power_mgnt=0' "$MNT/etc/modprobe.d/8821cu.conf" 2>/dev/null; then
    ok "8821cu power saving off (the 2026-11-26 wedge)"
else
    bad "8821cu power saving NOT disabled — the stick can wedge again"
fi
if [ -x "$MNT/usr/local/sbin/unplugged-wifi-watchdog" ] &&
   [ -L "$MNT/etc/systemd/system/multi-user.target.wants/unplugged-wifi-watchdog.service" ]; then
    ok "Wi-Fi watchdog installed and enabled"
else
    bad "Wi-Fi watchdog missing or not enabled"
fi
[ -x "$MNT/usr/bin/nmcli" ] && ok "nmcli" || bad "nmcli missing"
if find "$MNT/usr/lib" -name 'libnm-device-plugin-wifi.so' | grep -q .; then
    ok "NetworkManager Wi-Fi plugin"
else
    bad "NetworkManager Wi-Fi plugin missing"
fi
if [ -f "$MNT/etc/sudoers.d/020-unplugged" ]; then
    if grep -q 'NOPASSWD: /usr/bin/nmcli' "$MNT/etc/sudoers.d/020-unplugged"; then
        ok "narrow sudo rule (nmcli + named commands)"
    else
        bad "sudo rule present but does not grant nmcli"
    fi
else
    bad "no /etc/sudoers.d/020-unplugged — the Wi-Fi join will fail"
fi

echo "=== bootargs ==="
if strings -a "$OSDIR/dtbo.img" 2>/dev/null | grep -q 'cma=1G'; then
    ok "dtbo carries cma=1G"
else
    bad "dtbo has no cma=1G (bootargs stage did not run)"
fi
if strings -a "$OSDIR/dtbo.img" 2>/dev/null | grep -q 'mem=4G'; then
    ok "dtbo carries mem=4G"
else
    bad "dtbo has no mem=4G"
fi

echo "=== release ==="
# The release file is the IMAGE build signature (HW=/RAM=/BUILT=/CAPS=/SDK=/
# BUILD=), not an app version line; the app version lives in version.txt.
if grep -q '^HW=CM3588' "$MNT/etc/unplugged-release" 2>/dev/null &&
   grep -q '^BUILT=' "$MNT/etc/unplugged-release" 2>/dev/null &&
   grep -q '^BUILD=' "$MNT/etc/unplugged-release" 2>/dev/null; then
    ok "firmware stamp present"
else
    bad "/etc/unplugged-release is not a build signature (HW=/BUILT=/BUILD=)"
fi
a=$(cat "$MNT/home/pi/shell/version.txt" 2>/dev/null | tr -d '[:space:]')
[ "$a" = "$VERSION" ] && ok "app version $VERSION" \
    || bad "version.txt says '$a', expected '$VERSION'"

echo "=== cleanliness ==="
leftovers=$(find -H "$MNT/home/pi/shell" -maxdepth 3 \
    \( -name '*.o' -o -name '*.bak*' -o -name 'HANDOFF*' -o -name 'run_shell*.log' \
       -o -name '*_test' -o -name 'unplugged_asan' -o -name '*.before-*' \
       -o -name 'index.before-*' -o -name '_t.html' -o -name 'mock_home.png' \
    \) 2>/dev/null | head -5)
[ -z "$leftovers" ] && ok "no dev leftovers" || bad "leftovers: $(echo $leftovers | tr '\n' ' ')"
[ ! -e "$MNT/home/pi/.unplugged_mpv/library.db" ] && ok "no library DB (first boot scans)" \
    || bad "a library DB is baked into the image"
if [ "${ENABLE_SSH:-1}" = "0" ]; then
    for unit in ssh.service ssh.socket; do
        [ "$(readlink "$MNT/etc/systemd/system/$unit")" = /dev/null ] \
            && ok "$unit masked" || bad "$unit not masked"
    done
    if [ ! -e "$MNT/home/pi/.ssh/authorized_keys" ] &&
       [ ! -e "$MNT/root/.ssh/authorized_keys" ]; then
        ok "no developer SSH authorized keys"
    else
        bad "developer SSH authorized keys present"
    fi
    if [ -z "$(find "$MNT/etc/ssh" -maxdepth 1 -name 'ssh_host_*_key' -print -quit)" ]; then
        ok "no cloned SSH host private keys"
    else
        bad "cloned SSH host private keys present"
    fi
    if [ -f "$MNT/etc/machine-id" ] && [ ! -s "$MNT/etc/machine-id" ] &&
       [ "$(readlink "$MNT/var/lib/dbus/machine-id")" = /etc/machine-id ]; then
        ok "machine ID deferred to first boot"
    else
        bad "machine ID not reset for first boot"
    fi
fi

echo
[ "$FAIL" -eq 0 ] && echo "APP VERIFIED" || echo "APP VERIFY FAILED"
exit "$FAIL"
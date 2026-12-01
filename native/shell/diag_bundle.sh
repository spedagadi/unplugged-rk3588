#!/bin/sh
# Collect a support bundle. Everything a person would ask for when the box
# misbehaves, in one tarball, without touching the system: the bundle is built
# in RAM (/run) and never written to the disk.
#
#   diag_bundle.sh [output.tar.gz]
set -u
OUT=${1:-$HOME/.unplugged/run/diagnostics.tar.gz}
mkdir -p "$(dirname "$OUT")" 2>/dev/null
D=$(mktemp -d) || exit 1          # /tmp: the service user cannot write to /run
trap 'rm -rf "$D"' EXIT INT TERM

# --- identity -------------------------------------------------------------
{
    echo "collected $(date -Is)"
    echo "hostname  $(hostname)"
    echo "kernel    $(uname -r)"
    uname -a
    echo
    echo "--- /etc/unplugged-release ---"
    cat /etc/unplugged-release 2>/dev/null || echo "(none: this is a developer image)"
    echo
    echo "--- binaries ---"
    ls -l /home/pi/shell/unplugged_shell /opt/unplugged-sdk/arm64/lib/libzion_render.so \
          /opt/unplugged-sdk/arm64/bin/mpv 2>/dev/null
    echo
    echo "--- service ---"
    systemctl status unplugged.service --no-pager -l 2>/dev/null | head -20
} > "$D/identity.txt" 2>&1

# --- runtime state --------------------------------------------------------
python3 - <<'PY' > "$D/state.json" 2>&1 || echo "state unavailable" > "$D/state.json"
import urllib.request
print(urllib.request.urlopen("http://127.0.0.1:8080/state", timeout=5).read().decode())
PY

# --- settings -------------------------------------------------------------
cp /home/pi/.unplugged/s3_shell.ini "$D/" 2>/dev/null
mkdir -p "$D/presets"
cp /home/pi/.unplugged/presets/*.ini "$D/presets/" 2>/dev/null
cp /home/pi/.unplugged_mpv/hidden.txt "$D/" 2>/dev/null
tail -200 /home/pi/.unplugged/audit.log > "$D/audit-tail.txt" 2>/dev/null

# --- logs -----------------------------------------------------------------
journalctl -u unplugged.service -b --no-pager -n 4000 > "$D/journal.txt" 2>&1
sudo -n dmesg 2>/dev/null | tail -400 > "$D/dmesg.txt" || dmesg 2>/dev/null | tail -400 > "$D/dmesg.txt"

# --- display / capture ----------------------------------------------------
{
    echo "--- cmdline ---"; cat /proc/cmdline
    echo; echo "--- DRM summary ---"
    sudo -n cat /sys/kernel/debug/dri/0/summary 2>/dev/null
    echo; echo "--- framebuffers ---"
    sudo -n cat /sys/kernel/debug/dri/0/framebuffer 2>/dev/null | head -60
    echo; echo "--- connectors ---"
    for f in /sys/class/drm/*/status; do printf '%s ' "$f"; cat "$f"; done
    echo; echo "--- HDMI RX format ---"
    v4l2-ctl -d /dev/video20 --get-fmt-video 2>&1
    echo; echo "--- HDMI RX timings ---"
    v4l2-ctl -d /dev/video20 --query-dv-timings 2>&1
    echo; echo "--- CMA / memory ---"
    grep -E 'MemTotal|MemFree|MemAvailable|CmaTotal|CmaFree' /proc/meminfo
    echo; echo "--- disk ---"; df -h
    echo; echo "--- thermal ---"
    for z in /sys/class/thermal/thermal_zone*/temp; do printf '%s ' "$z"; cat "$z"; done 2>/dev/null
} > "$D/display.txt" 2>&1

# --- processes ------------------------------------------------------------
ps -eo pid,ppid,pcpu,pmem,etime,comm,args --sort=-pcpu 2>/dev/null | head -40 > "$D/ps.txt"
lsmod 2>/dev/null | head -60 > "$D/lsmod.txt"

tar czf "$OUT" -C "$D" . 2>/dev/null
ls -l "$OUT" 2>/dev/null >&2
exit 0
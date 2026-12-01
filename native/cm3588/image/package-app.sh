#!/bin/bash
#
# Package the application payload for the image build.
#
#   ./package-app.sh [version] [output-dir]
#
# Runs ON THE BOARD (native aarch64): the binaries in this payload are the ones
# that were executed and measured here, not a cross-build that might differ.
#
# Produces unplugged-app-arm64-<version>.tgz + .sha256, containing:
#
#   shell/    the runtime: unplugged_shell, www/, the helper scripts, and the
#             stdlib-only library indexer rescan_library.sh calls
#   models/   the ML grade models (auto_grade's default directory)
#   seed/     curated S3 shell settings + the factory presets
#   system/   systemd units and the USB hotplug udev rule
#   module/   the RTL8821CU Wi-Fi module + its modprobe.d options
#
# Deliberately absent: sources, objects, logs, test binaries, backups,
# HANDOFF notes, and the live library database (first boot scans).
#
set -euo pipefail

SHELL_SRC=${SHELL_SRC:-/home/pi/shell}
GUIDE_SRC=${GUIDE_SRC:-$SHELL_SRC/docs/WEBPAGE-SETUP-GUIDE.md}
IDX_SRC=${IDX_SRC:-/home/pi/unplugged-cm3588/src}
MODELS_SRC=${MODELS_SRC:-/home/pi/models}
STATE_SRC=${STATE_SRC:-/home/pi/.unplugged}
UNIT_SRC=${UNIT_SRC:-/etc/systemd/system}
KVER=${KVER:-$(uname -r)}

VER=${1:-$(cat "$SHELL_SRC/version.txt" 2>/dev/null || echo 0.0.0)}
VER=$(printf '%s' "$VER" | tr -d '[:space:]')
OUT=${2:-$HOME/dist}
mkdir -p "$OUT"

[ -x "$SHELL_SRC/unplugged_shell" ] || { echo "no unplugged_shell in $SHELL_SRC" >&2; exit 1; }
[ -f "$IDX_SRC/unplugged_mpv/media/library.py" ] || { echo "no library indexer in $IDX_SRC" >&2; exit 1; }
[ -f "$MODELS_SRC/xgb_gamma_model.plxgb" ] || { echo "no models in $MODELS_SRC" >&2; exit 1; }

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$STAGE"/{shell,models,seed/presets,system,module}

# --- runtime -------------------------------------------------------------
install -m 755 "$SHELL_SRC/unplugged_shell" "$STAGE/shell/"
install -d "$STAGE/shell/www"
for f in index.html remote.html source_types.json; do
    install -m 644 "$SHELL_SRC/www/$f" "$STAGE/shell/www/"
done
cp -a "$SHELL_SRC/www/assets" "$STAGE/shell/www/"
chmod -R u+rwX,go+rX "$STAGE/shell/www"
if [ -f "$GUIDE_SRC" ]; then
    install -d "$STAGE/shell/docs"
    install -m 644 "$GUIDE_SRC" "$STAGE/shell/docs/WEBPAGE-SETUP-GUIDE.md"
fi

# THE RELEASE PUBLIC KEY. Updates are verified against this key before they are
# even reported (update_check.sh) — an image shipped without it fails CLOSED:
# no key, no update. The private key is offline and never travels.
if [ -f "$SHELL_SRC/release_pub.pem" ]; then
    install -m 644 "$SHELL_SRC/release_pub.pem" "$STAGE/shell/release_pub.pem"
    echo "  release key: embedded"
else
    echo "  release key: NOT present — updates will refuse (fail closed)" >&2
fi

for f in diag_bundle.sh settings_backup.sh rescan_library.sh update_check.sh \
         unplugged-update.sh \
         art_backfill.py plex_sync.py plex_link.py library_wipe.sh \
         wifi_ctl.sh wifi_scan.py wifi_revert.sh \
         unplugged-usb-mount.sh unplugged-usb-umount.sh; do
    [ -f "$SHELL_SRC/$f" ] || { echo "missing helper: $f" >&2; exit 1; }
    install -m 755 "$SHELL_SRC/$f" "$STAGE/shell/$f"
done

# The library indexer: rescan_library.sh puts its parent on sys.path and
# imports unplugged_mpv.media.library. Only the stdlib half ships; the PyQt
# UI and engine are not part of the shell.
#
# The OMDb key is EMBEDDED MASKED, exactly like the Windows renderer
# (tools/native_ui/gen_omdb_key.ps1): no plaintext key FILE ships in the
# payload. Generate it from the untracked source when available; the module is
# gitignored and regenerated per build, so the mask differs each time.
GEN="$IDX_SRC/../tools/gen_omdb_key.py"
[ -f "$GEN" ] || GEN=/home/pi/unplugged-cm3588/tools/gen_omdb_key.py
if [ -f "$GEN" ]; then
    python3 "$GEN" --out "$IDX_SRC/unplugged_mpv/media/omdb_key_generated.py" || true
fi
mkdir -p "$STAGE/shell/unplugged_mpv/media"
install -m 644 "$IDX_SRC/unplugged_mpv/__init__.py" "$STAGE/shell/unplugged_mpv/"
for f in "$IDX_SRC"/unplugged_mpv/media/*.py; do
    install -m 644 "$f" "$STAGE/shell/unplugged_mpv/media/"
done

# --- models --------------------------------------------------------------
cp -a "$MODELS_SRC"/*.plxgb "$STAGE/models/"
chmod 644 "$STAGE/models"/*.plxgb

# --- curated state -------------------------------------------------------
# The live settings are the working appliance's; the one thing that must never
# ship enabled is the shader-copy debug path (it bypasses the grade).
install -m 644 "$STATE_SRC/s3_shell.ini" "$STAGE/seed/s3_shell.ini"
sed -i 's/^zion\.debugCopyShaders=.*/zion.debugCopyShaders=0/' "$STAGE/seed/s3_shell.ini"
sed -i 's/^zion\.debugFrameLog=.*/zion.debugFrameLog=0/' "$STAGE/seed/s3_shell.ini"
if grep -qE '^zion\.debugCopyShaders=1' "$STAGE/seed/s3_shell.ini"; then
    echo "debugCopyShaders still enabled after filtering" >&2
    exit 1
fi
for f in "$STATE_SRC"/presets/*.ini; do
    [ -f "$f" ] || continue
    install -m 644 "$f" "$STAGE/seed/presets/$(basename "$f")"
    sed -i -e 's/^zion\.debugCopyShaders=.*/zion.debugCopyShaders=0/' \
           -e 's/^zion\.debugFrameLog=.*/zion.debugFrameLog=0/' \
        "$STAGE/seed/presets/$(basename "$f")"
done
# The Home banner's brand mark. ui.cpp loads it from
# ~/.unplugged_mpv/assets/unplugged-mark-64.png; an image with no state dir
# therefore drew no logo.
mkdir -p "$STAGE/seed/assets"
MARK=$SHELL_SRC/assets/brand/unplugged-mark-64.png
# On a deployed image the brand mark lives in the state dir, not the shell tree.
[ -f "$MARK" ] || MARK=/home/pi/.unplugged_mpv/assets/unplugged-mark-64.png
install -m 644 "$MARK" "$STAGE/seed/assets/unplugged-mark-64.png"

# The key is compiled in masked (above); report whether it actually carried a
# key so a keyless build is visible instead of silently shipping placeholders.
if grep -qE '^OMDB_KEY_LEN = [1-9]' \
        "$STAGE/shell/unplugged_mpv/media/omdb_key_generated.py" 2>/dev/null; then
    echo "  omdb key: embedded (masked)"
else
    echo "  omdb key: NOT embedded — posters fall back to local art/frames" >&2
fi

# --- system files --------------------------------------------------------
# This script runs on a SOURCE board (files in the shell tree) or on a
# DEPLOYED image (units in /etc, helpers in /usr/local/sbin). Tree first,
# installed copy as fallback, so a payload can be built from either.
sys_unit() { n=$1; f=$SHELL_SRC/$n; [ -f "$f" ] || f=$UNIT_SRC/$n; install -m 644 "$f" "$STAGE/system/"; }
sys_rule() { n=$1; f=$SHELL_SRC/$n; [ -f "$f" ] || f=/etc/udev/rules.d/$n; install -m 644 "$f" "$STAGE/system/"; }
sys_bin()  { n=$1; d=$2; f=$SHELL_SRC/$n; [ -f "$f" ] || f=/usr/local/sbin/$d; install -m 755 "$f" "$STAGE/system/$d"; }

sys_unit unplugged.service
# On-demand only: never enabled at boot (see inject-app's enable loop).
sys_unit unplugged-update.service
sys_unit unplugged-usb-mount@.service
sys_unit unplugged-identity.service
sys_unit unplugged-performance.service
sys_unit unplugged-sources.service
sys_unit unplugged-wifi-watchdog.service
sys_rule 99-unplugged-usb.rules
sys_rule 41-unplugged-wifi.rules
sys_bin unplugged-identity.sh       unplugged-identity
sys_bin unplugged-performance.sh    unplugged-performance
sys_bin unplugged-usb-mount.sh      unplugged-usb-mount
sys_bin unplugged-usb-umount.sh     unplugged-usb-umount
sys_bin unplugged-set-timezone.sh   unplugged-set-timezone
sys_bin unplugged-power.sh          unplugged-power
sys_bin unplugged-sources-apply.sh  unplugged-sources-apply
sys_bin unplugged-wifi-watchdog.sh  unplugged-wifi-watchdog
# The signed-update helper runs as root (one sudoers rule names it).
sys_bin unplugged-update.sh         unplugged-update

# --- Wi-Fi module --------------------------------------------------------
# Built in WSL against the pinned kernel tree (aarch64, MODVERSIONS); this copy
# is the one loaded and exercised on this board.
[ -f "/lib/modules/$KVER/extra/8821cu.ko" ] || { echo "no 8821cu.ko for $KVER" >&2; exit 1; }
cp "/lib/modules/$KVER/extra/8821cu.ko" "$STAGE/module/"
# The module options are IMAGE CONTENT, not a copy of whatever this board
# happens to carry: the tree's canonical file disables the Wi-Fi power saving
# whose default wedged the stick on 2026-11-26 (see 8821cu.conf). Fall back to
# the installed file for a board with an older shell tree.
MODCONF=$SHELL_SRC/8821cu.conf
[ -f "$MODCONF" ] || MODCONF=/etc/modprobe.d/8821cu.conf
install -m 644 "$MODCONF" "$STAGE/module/8821cu.conf"

# --- nothing that is not paid for ---------------------------------------
find "$STAGE" -name '__pycache__' -prune -exec rm -rf {} + 2>/dev/null || true
find "$STAGE" -name '*.pyc' -delete
find "$STAGE" -name '*.bak*' -delete
find "$STAGE" -name '*.o' -delete

# --- manifest ------------------------------------------------------------
{
    echo "app:        $VER"
    echo "built:      $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "board:      $(uname -srm)"
    echo "kernel:     $KVER"
    echo
    echo "binary:     $(sha256sum "$STAGE/shell/unplugged_shell")"
    echo "wifi module:$(sha256sum "$STAGE/module/8821cu.ko" 2>/dev/null | sed 's/^[^ ]*  */ /')"
    echo
    echo "files:"
    # Preset names contain spaces ("Preset 1.ini"): NUL-delimited, both ends.
    ( cd "$STAGE" && find . -type f ! -name MANIFEST.txt -print0 |
          sort -z | xargs -0 sha256sum )
    echo
    echo "notes:"
    echo "  - the library database is NOT shipped; the first boot scan builds it"
    echo "  - debugCopyShaders / debugFrameLog are forced to 0 in the seed"
} > "$STAGE/MANIFEST.txt"

NAME="unplugged-app-arm64-$VER"
tar -C "$STAGE" -czf "$OUT/$NAME.tgz" \
    shell models seed system module MANIFEST.txt
( cd "$OUT" && sha256sum "$NAME.tgz" > "$NAME.tgz.sha256" )

echo
echo "artifact: $OUT/$NAME.tgz"
echo "size:     $(du -h "$OUT/$NAME.tgz" | cut -f1)"
cat "$OUT/$NAME.tgz.sha256"
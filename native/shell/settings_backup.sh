#!/bin/sh
# Settings backup / restore.
#
#   settings_backup.sh [out.tar.gz]      -> settings + presets + hidden list
#   settings_restore.sh  <in.tar.gz>     -> validated restore + service restart
#
# The library database is deliberately NOT included: it is media-derived and
# large, and a restore must never overwrite a bigger library with an older
# snapshot of it.
set -u
MODE=${1:-}
case "$MODE" in
backup)
    OUT=${2:-$HOME/.unplugged/run/settings.tar.gz}
    mkdir -p "$(dirname "$OUT")" 2>/dev/null
    D=$(mktemp -d) || exit 1      # /tmp: the service user cannot write to /run
    mkdir -p "$D/presets"
    cp /home/pi/.unplugged/s3_shell.ini "$D/" 2>/dev/null
    cp /home/pi/.unplugged/presets/*.ini "$D/presets/" 2>/dev/null
    cp /home/pi/.unplugged_mpv/hidden.txt "$D/" 2>/dev/null
    # A one-line manifest so a restore can refuse a foreign archive.
    printf 'unplugged-settings\nversion=1\ncollected=%s\n' "$(date -Is)" \
        > "$D/MANIFEST.txt"
    tar czf "$OUT" -C "$D" .
    rc=$?
    rm -rf "$D"
    ls -l "$OUT" >&2
    exit $rc
    ;;
restore)
    IN=${2:-}
    [ -f "$IN" ] || { echo '{"ok":false,"error":"no file"}'; exit 1; }
    D=$(mktemp -d) || exit 1      # /tmp: the service user cannot write to /run
    if ! tar xzf "$IN" -C "$D" 2>/dev/null; then
        rm -rf "$D"; echo '{"ok":false,"error":"not a valid archive"}'; exit 1
    fi
    # ONLY the files a backup can legitimately contain. Anything else — an
    # absolute path, a .., an unexpected name — refuses the whole archive
    # rather than writing somewhere it has no business.
    BAD=$(cd "$D" && find . -mindepth 1 ! -name '.' | while read -r p; do
        case "$p" in
            ./MANIFEST.txt|./s3_shell.ini|./hidden.txt|./presets|./presets/*.ini) ;;
            *) echo "$p" ;;
        esac
    done | head -5)
    if [ -n "$BAD" ]; then
        rm -rf "$D"
        echo "{\"ok\":false,\"error\":\"unexpected entries: $(echo $BAD | tr '\n' ' ')\"}"
        exit 1
    fi
    [ -f "$D/s3_shell.ini" ] || { rm -rf "$D"; echo '{"ok":false,"error":"no s3_shell.ini in archive"}'; exit 1; }
    # Snapshot what is being replaced, so a bad restore is undoable by hand.
    SNAP=/home/pi/.unplugged/backup-before-restore-$(date +%Y%m%d-%H%M)
    mkdir -p "$SNAP"
    cp -a /home/pi/.unplugged/s3_shell.ini "$SNAP/" 2>/dev/null
    cp -a /home/pi/.unplugged/presets "$SNAP/" 2>/dev/null
    cp /home/pi/.unplugged_mpv/hidden.txt "$SNAP/" 2>/dev/null

    cp "$D/s3_shell.ini" /home/pi/.unplugged/s3_shell.ini
    rm -f /home/pi/.unplugged/presets/*.ini
    cp "$D"/presets/*.ini /home/pi/.unplugged/presets/ 2>/dev/null
    if [ -f "$D/hidden.txt" ]; then
        cp "$D/hidden.txt" /home/pi/.unplugged_mpv/hidden.txt
    fi
    rm -rf "$D"
    echo "{\"ok\":true,\"snapshot\":\"$SNAP\"}"
    # The shell reads its settings at startup; restart it so the restored file
    # is what is actually running.
    sudo -n systemctl restart unplugged.service >/dev/null 2>&1 &
    exit 0
    ;;
*)
    echo "usage: $0 backup [out] | restore <file>" >&2
    exit 2
    ;;
esac
#!/bin/bash
# A/B between the installed libzion_render and the saved previous build.
#
#   renderer-switch.sh which     say which one is installed
#   renderer-switch.sh prev      install the saved previous build
#   renderer-switch.sh new       restore the current build
#
# Both copies in the SDK prefix are replaced (the linker searches the
# multiarch directory first, and leaving one behind is how a stale renderer
# survived a rebuild once). The service is restarted because the player child
# loads the library at start; a running film would keep the old mapping.
set -u
NEW=/opt/unplugged-sdk/arm64/lib/libzion_render.so
NEW2=/opt/unplugged-sdk/arm64/lib/aarch64-linux-gnu/libzion_render.so
BAK=/home/pi/libzion_render.so.bak-2026-11-21
CUR=/home/pi/libzion_render.so.current

install_pair() {
    # $1 = source
    if [ ! -w "$(dirname "$NEW")" ]; then
        echo "need write access to $(dirname "$NEW")" >&2
        exit 1
    fi
    cp "$1" "$NEW" && cp "$1" "$NEW2" || exit 1
}

case "${1:-which}" in
which)
    md5sum "$NEW" "$BAK" | sed 's#/opt/unplugged-sdk/arm64/lib/#SDK: #;s#/home/pi/#home: #'
    if [ -f "$CUR" ] && cmp -s "$CUR" "$NEW"; then
        echo "installed: current build"
    elif cmp -s "$BAK" "$NEW"; then
        echo "installed: previous build (2026-11-21)"
    else
        echo "installed: unknown"
    fi
    ;;
prev)
    [ -f "$BAK" ] || { echo "no saved previous build at $BAK" >&2; exit 1; }
    [ -f "$CUR" ] || cp "$NEW" "$CUR"     # keep the current one before losing it
    install_pair "$BAK"
    echo "renderer: previous build (2026-11-21) installed"
    sudo -n systemctl restart unplugged
    ;;
new)
    [ -f "$CUR" ] || { echo "no saved current build at $CUR" >&2; exit 1; }
    install_pair "$CUR"
    echo "renderer: current build installed"
    sudo -n systemctl restart unplugged
    ;;
*)
    echo "usage: $0 [which|prev|new]" >&2
    exit 2
    ;;
esac
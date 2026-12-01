#!/bin/bash
# Package the application payload (shell, www, helpers, models, seed, units,
# release public key) with native/cm3588/image/package-app.sh.
#
# package-app.sh must run ON THE BOARD so the binaries are the ones that were
# executed there. Two modes:
#
#   scripts/build-app.sh                     # run locally (you are on the board)
#   scripts/build-app.sh remote [host]       # ssh to the board, build there,
#                                            # copy the tarball back to ./dist
#
#   VERSION     release version (default: board's version.txt)
#   OUT         local output dir (default ./dist)
#   BOARD_HOST  ssh target for remote mode
#
set -eu
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
MODE=${1:-local}
VERSION=${VERSION:-}
OUT=${OUT:-$REPO/dist}
PKG="$REPO/native/cm3588/image/package-app.sh"

[ -f "$PKG" ] || { echo "missing $PKG" >&2; exit 1; }
mkdir -p "$OUT"

case "$MODE" in
local)
  SHELL_SRC=${SHELL_SRC:-/home/pi/shell}
  IDX_SRC=${IDX_SRC:-/home/pi/shell}
  MODELS_SRC=${MODELS_SRC:-/home/pi/models}
  [ "$(uname -m)" = "aarch64" ] || echo "warning: not on aarch64 — the payload binaries will not be native" >&2
  exec env SHELL_SRC="$SHELL_SRC" IDX_SRC="$IDX_SRC" MODELS_SRC="$MODELS_SRC" \
       bash "$PKG" ${VERSION:+"$VERSION"} "$OUT"
  ;;
remote)
  HOST=${2:-${BOARD_HOST:-}}
  [ -n "$HOST" ] || { echo "remote mode needs a host: scripts/build-app.sh remote pi@board" >&2; exit 1; }
  scp "$PKG" "$HOST:/tmp/package-app.sh"
  ssh "$HOST" "
    set -eu
    chmod 755 /tmp/package-app.sh
    mkdir -p /home/pi/dist
    SHELL_SRC=/home/pi/shell IDX_SRC=/home/pi/shell MODELS_SRC=/home/pi/models \
      /tmp/package-app.sh ${VERSION:+\"$VERSION\"} /home/pi/dist
    ls -l /home/pi/dist/
    sha256sum /home/pi/dist/unplugged-app-arm64-*.tgz
  "
  scp "$HOST:/home/pi/dist/unplugged-app-arm64-"*.tgz "$OUT/"
  echo "packaged into $OUT"
  ;;
*)
  echo "usage: $0 [local|remote [host]]" >&2
  exit 2
  ;;
esac
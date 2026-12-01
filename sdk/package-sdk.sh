#!/bin/bash
#
# Package the installed SDK into a versioned artifact for the image build.
#
#   ./package-sdk.sh [output-dir]      (default: ./dist)
#
# Produces:
#   unplugged-sdk-arm64-<ffmpeg>-<libplacebo>-<mpv>.tgz
#   ...same....tgz.sha256
#
# The tarball unpacks to ./arm64/, i.e. the image injects it with
#   tar -xzf <tgz> -C /opt/unplugged-sdk
# and gets exactly the tree that was verified on the board.
#
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=versions.env
source "$HERE/versions.env"

OUT=${1:-$HERE/dist}
MANIFEST="$PREFIX/unplugged-sdk-manifest.txt"

[ -f "$MANIFEST" ] || { echo "no manifest at $MANIFEST -- run build-sdk.sh first" >&2; exit 1; }
[ -x "$PREFIX/bin/mpv" ] || { echo "no mpv in $PREFIX" >&2; exit 1; }

# Short, human-readable versions straight from the manifest.
ff=$(awk '/^ffmpeg-rockchip /{print substr($2,1,12)}' "$MANIFEST")
lp=$(awk '/^libplacebo /{print substr($2,1,12)}'     "$MANIFEST")
mp=$(awk '/^mpv /{print substr($2,1,12)}'             "$MANIFEST")
NAME="unplugged-sdk-arm64-ff${ff}-lp${lp}-mpv${mp}"

mkdir -p "$OUT"
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT

echo "staging $NAME"
cp -a "$PREFIX" "$STAGE/arm64"

# Record what is inside, in a place a flashed card can be asked about.
cp "$MANIFEST" "$STAGE/arm64/BUILD-MANIFEST.txt"
{
    echo "packaged:  $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "from host: $(uname -srm)"
    echo "package:   $NAME.tgz"
} >> "$STAGE/arm64/BUILD-MANIFEST.txt"

# Strip the caches pkg-config built; they embed absolute paths and just add noise.
rm -rf "$STAGE/arm64/lib/pkgconfig"/*.cache "$STAGE/arm64/lib/aarch64-linux-gnu/pkgconfig"/*.cache 2>/dev/null || true

tar -C "$STAGE" -czf "$OUT/$NAME.tgz" arm64
( cd "$OUT" && sha256sum "$NAME.tgz" > "$NAME.tgz.sha256" )

echo
echo "artifact: $OUT/$NAME.tgz"
echo "size:     $(du -h "$OUT/$NAME.tgz" | cut -f1)"
cat "$OUT/$NAME.tgz.sha256"
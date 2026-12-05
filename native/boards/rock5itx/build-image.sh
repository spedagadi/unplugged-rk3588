#!/usr/bin/env bash
# Build a complete, flashable ROCK 5 ITX image from the pinned sources.
#
#   VENDOR=/path/to/ubuntu-noble-minimal-arm64-images-20280806.tgz \
#   BOOT_IMAGE=/path/to/rock-5-itx_bookworm_kde_b3.output.img.xz \
#   JOBS=4 bash build-image.sh <new-work-directory>
#
# Optional:
#   SSH_AUTHORIZED_KEY=/path/to/key.pub   debug image with key-only root SSH
#
# The work directory must not exist. Every stage creates its own subdirectory;
# re-running means starting from a new work directory.
set -euo pipefail

if [ "$#" -ne 1 ]; then
    echo "Usage: $0 <new-work-directory>" >&2
    exit 2
fi

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
repo=$(cd "$here/../../.." && pwd)
source "$here/board.conf"

work=$1
vendor=${VENDOR:-$HOME/downloads/$VENDOR_NAME}
boot_image=${BOOT_IMAGE:-$HOME/downloads/$BOOT_IMAGE_NAME}
jobs=${JOBS:-4}
export VENDOR_SHA
export JOBS=$jobs

test -f "$vendor" || { echo "Vendor OS archive not found: $vendor (set VENDOR=)" >&2; exit 1; }
test -f "$boot_image" || { echo "Boot image not found: $boot_image (set BOOT_IMAGE=)" >&2; exit 1; }
test ! -e "$work" || { echo "Work directory must not already exist: $work" >&2; exit 1; }
if [ -n "${SSH_AUTHORIZED_KEY:-}" ]; then
    test -s "$SSH_AUTHORIZED_KEY" || { echo "SSH_AUTHORIZED_KEY is empty: $SSH_AUTHORIZED_KEY" >&2; exit 1; }
    SSH_AUTHORIZED_KEY=$(realpath "$SSH_AUTHORIZED_KEY")
    export SSH_AUTHORIZED_KEY
fi
mkdir -p "$work"
work=$(cd "$work" && pwd)

echo "board:   $BOARD_TITLE ($BOARD_ID)"
echo "kernel:  $KERNEL_REPO @ $KERNEL_COMMIT"
echo "vendor:  $vendor"
echo "boot:    $boot_image"
echo "work:    $work"
[ -n "${SSH_AUTHORIZED_KEY:-}" ] && echo "ssh:     key-only root (debug image)"

bash "$here/build-kernel.sh" "$work/kernel"
bash "$repo/native/rk3588/prepare-sysroot.sh" "$vendor" "$work/sysroot-build"
bash "$repo/native/rk3588/build-sdk.sh" "$work/sysroot-build/sysroot" "$work/sdk"
bash "$here/assemble-image.sh" "$vendor" "$boot_image" \
    "$work/kernel" "$work/sdk" "$work/image"

image="$work/image/$IMAGE_NAME"
echo
echo "IMAGE_READY=$image"
echo "SHA256: $(cd "$work/image" && sha256sum "$IMAGE_NAME" | cut -d' ' -f1)"
echo "Checksums: $work/image/SHA256SUMS"
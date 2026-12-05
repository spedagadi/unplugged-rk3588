#!/usr/bin/env bash
# Build a complete, flashable Orange Pi 5 Plus validation image.
#
#   VENDOR=/path/to/ubuntu-noble-minimal-arm64-images-20280806.tgz \
#   BOOT_HEAD=/path/to/opi-sd-head.img \
#   BOOT_STAGE=/path/to/opi5plus-lab/bootstage \
#   FIRMWARE=/path/to/opi5plus-lab/firmware \
#   SDK=/path/to/rock5itx-1.0.1-build/sdk \
#   JOBS=8 bash build-image.sh <new-work-directory>
#
# SDK is optional. When omitted, the shared RK3588 sysroot and SDK stages are
# built. For the 1.0.1 validation image the existing board-independent SDK is
# reused; the only new compile is the OPi kernel.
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
boot_head=${BOOT_HEAD:-}
boot_stage=${BOOT_STAGE:-}
firmware=${FIRMWARE:-}
sdk=${SDK:-}
jobs=${JOBS:-4}
export VENDOR_SHA
export JOBS=$jobs

test -f "$vendor" || { echo "Vendor OS archive not found: $vendor (set VENDOR=)" >&2; exit 1; }
test -f "$boot_head" || { echo "Boot head not found: $boot_head (set BOOT_HEAD=)" >&2; exit 1; }
test -d "$boot_stage" || { echo "Boot stage directory not found: $boot_stage (set BOOT_STAGE=)" >&2; exit 1; }
test -d "$firmware" || { echo "Firmware directory not found: $firmware (set FIRMWARE=)" >&2; exit 1; }
test ! -e "$work" || { echo "Work directory must not already exist: $work" >&2; exit 1; }
mkdir -p "$work"
work=$(cd "$work" && pwd)

echo "board:   $BOARD_TITLE ($BOARD_ID)"
echo "kernel:  $KERNEL_REPO @ $KERNEL_COMMIT"
echo "vendor:  $vendor"
echo "boot:    $boot_head"
echo "firmware:$firmware"
echo "work:    $work"
if [ -n "$sdk" ]; then
    sdk=$(realpath "$sdk")
    test -f "$sdk/SHA256SUMS" || { echo "Invalid SDK (no SHA256SUMS): $sdk" >&2; exit 1; }
    echo "sdk:     $sdk (reused)"
else
    sdk="$work/sdk"
    echo "sdk:     $sdk (built from the shared stages)"
fi

bash "$here/build-kernel.sh" "$work/kernel"
if [ ! -f "$sdk/SHA256SUMS" ]; then
    bash "$repo/native/rk3588/prepare-sysroot.sh" "$vendor" "$work/sysroot-build"
    bash "$repo/native/rk3588/build-sdk.sh" "$work/sysroot-build/sysroot" "$sdk"
fi
bash "$here/assemble-image.sh" "$vendor" "$boot_head" "$boot_stage" "$firmware" \
    "$work/kernel" "$sdk" "$work/image"

image="$work/image/$IMAGE_NAME"
echo
echo "IMAGE_READY=$image"
echo "SHA256: $(cd "$work/image" && sha256sum "$IMAGE_NAME" | cut -d' ' -f1)"
echo "Checksums: $work/image/SHA256SUMS"
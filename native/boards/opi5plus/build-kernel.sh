#!/usr/bin/env bash
# Build the Orange Pi 5 Plus kernel, device tree and modules from the pinned
# vendor source. Applies this board's patches (the Radxa common receiver patch
# does not apply to this base; the OPi patches carry the equivalent changes).
#
#   JOBS=4 bash build-kernel.sh <new-build-directory>
set -euo pipefail

if [ "$#" -ne 1 ]; then
    echo "Usage: $0 <new-build-directory>" >&2
    exit 2
fi

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
repo=$(cd "$here/../../.." && pwd)
source "$here/board.conf"
common_patches="$repo/native/rk3588/patches/common"
cross=${CROSS_COMPILE:-aarch64-linux-gnu-}
jobs=${JOBS:-4}
work=$1

for cmd in git make "${cross}gcc" depmod modinfo; do
    command -v "$cmd" >/dev/null || { echo "Missing required command: $cmd" >&2; exit 1; }
done
[[ $jobs =~ ^[1-9][0-9]*$ ]] || { echo "JOBS must be a positive integer" >&2; exit 1; }
mkdir "$work" || { echo "Build directory must not already exist: $work" >&2; exit 1; }
work=$(cd "$work" && pwd)

git init -q "$work/kernel"
git -C "$work/kernel" remote add origin "$KERNEL_REPO"
git -C "$work/kernel" fetch --depth 1 origin "$KERNEL_COMMIT"
git -C "$work/kernel" checkout --detach FETCH_HEAD
test "$(git -C "$work/kernel" rev-parse HEAD)" = "$KERNEL_COMMIT"

if [ "${APPLY_COMMON_PATCHES}" = yes ]; then
    for patch in "$common_patches"/*.patch; do
        test -f "$patch" || { echo "No common kernel patches found" >&2; exit 1; }
        git -C "$work/kernel" apply --check "$patch"
        git -C "$work/kernel" apply "$patch"
    done
fi
for patch in "$here"/patches/*.patch; do
    test -f "$patch" || { echo "No board kernel patches found" >&2; exit 1; }
    git -C "$work/kernel" apply --check "$patch"
    git -C "$work/kernel" apply "$patch"
done

# Keep the vendor release string without embedding a host build path.
printf '%s\n' "$KERNEL_SCMVERSION" > "$work/kernel/.scmversion"

# The Orange Pi vendor tree is not O= clean: the bundled rtl8189es and
# Bifrost drivers use source-relative include/incbin paths. Build in-tree,
# as the vendor and the lab do, into the disposable work directory.
cp "$here/$KERNEL_CONFIG" "$work/kernel/.config"
kernel_make=(make -C "$work/kernel" ARCH=arm64
    CROSS_COMPILE="$cross" KCFLAGS=-Wno-error=enum-int-mismatch)
"${kernel_make[@]}" olddefconfig
kver=$("${kernel_make[@]}" -s kernelrelease)
test "$kver" = "$KERNEL_RELEASE" ||
    { echo "Unexpected kernel release: $kver (expected $KERNEL_RELEASE)" >&2; exit 1; }
grep -qx 'CONFIG_MODULE_COMPRESS_NONE=y' "$work/kernel/.config" ||
    { echo "Expected uncompressed modules (CONFIG_MODULE_COMPRESS_NONE)" >&2; exit 1; }

"${kernel_make[@]}" -j"$jobs" Image "rockchip/$DTB" modules

mkdir "$work/rootfs"
"${kernel_make[@]}" INSTALL_MOD_PATH="$work/rootfs" modules_install
module_dir="$work/rootfs/lib/modules/$kver"
rm -f "$module_dir/build" "$module_dir/source"
depmod -b "$work/rootfs" -ae -E "$work/kernel/Module.symvers" "$kver" 2>"$work/depmod.log"
if [ -s "$work/depmod.log" ]; then
    cat "$work/depmod.log" >&2
    echo "Kernel module dependency or symbol-version validation failed" >&2
    exit 1
fi

test -f "$work/rootfs/lib/modules/$kver/kernel/drivers/net/wireless/realtek/rtw89/rtw89_8852be.ko" ||
    { echo "RTL8852BE module missing" >&2; exit 1; }
test -z "$(find "$module_dir" -type f -name '*.ko.xz' -print -quit)" ||
    { echo "Unexpected compressed modules" >&2; exit 1; }

install -m 644 "$work/kernel/arch/arm64/boot/Image" "$work/Image"
install -m 644 "$work/kernel/arch/arm64/boot/dts/rockchip/$DTB" "$work/$DTB"
(cd "$work" && sha256sum Image "$DTB" > SHA256SUMS)
echo "Kernel and modules built in $work"
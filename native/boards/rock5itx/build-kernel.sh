#!/usr/bin/env bash
# Build the ROCK 5 ITX kernel, device tree and modules from the pinned Radxa
# source. Applies the shared RK3588 patches first, then this board's patches.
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
rtl_patch="$repo/native/rk3588/8821cu-linux-6.1.patch"
mt7612u_config="$repo/native/rk3588/mt7612u.config"
cross=${CROSS_COMPILE:-aarch64-linux-gnu-}
jobs=${JOBS:-4}
work=$1

for cmd in git make "${cross}gcc" depmod modinfo xz; do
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

# Shared RK3588 receiver/capture patches, then board-specific device tree.
for patch in "$common_patches"/*.patch "$here"/patches/*.patch; do
    test -f "$patch" || { echo "No kernel patches found" >&2; exit 1; }
    git -C "$work/kernel" apply --check "$patch"
    git -C "$work/kernel" apply "$patch"
done

git init -q "$work/8821cu"
git -C "$work/8821cu" remote add origin "$RTL_REPO"
git -C "$work/8821cu" fetch --depth 1 origin "$RTL_COMMIT"
git -C "$work/8821cu" checkout --detach FETCH_HEAD
test "$(git -C "$work/8821cu" rev-parse HEAD)" = "$RTL_COMMIT"
git -C "$work/8821cu" apply --check "$rtl_patch"
git -C "$work/8821cu" apply "$rtl_patch"

mkdir "$work/build"
cp "$here/$KERNEL_CONFIG" "$work/build/.config"
grep -qx 'CONFIG_MT76x2U=m' "$mt7612u_config" ||
    { echo "Unexpected MT7612U configuration fragment" >&2; exit 1; }
"$work/kernel/scripts/config" --file "$work/build/.config" --keep-case --module MT76x2U
kernel_make=(make -C "$work/kernel" O="$work/build" ARCH=arm64
    CROSS_COMPILE="$cross" LOCALVERSION=+ KCFLAGS=-Wno-error=enum-int-mismatch)
"${kernel_make[@]}" olddefconfig
grep -qx 'CONFIG_MT76x2U=m' "$work/build/.config"
kver=$("${kernel_make[@]}" -s kernelrelease)
test "$kver" = "$KERNEL_RELEASE" || { echo "Unexpected kernel release: $kver" >&2; exit 1; }
"${kernel_make[@]}" -j"$jobs" Image "rockchip/$DTB" modules
"${kernel_make[@]}" -j"$jobs" M="$work/8821cu" modules

mkdir "$work/rootfs"
XZ_OPT=--check=crc32 "${kernel_make[@]}" INSTALL_MOD_PATH="$work/rootfs" modules_install
module_dir="$work/rootfs/lib/modules/$kver"
install -d "$module_dir/extra"
install -m 644 "$work/8821cu/8821cu.ko" "$module_dir/extra/8821cu.ko"
rm -f "$module_dir/build" "$module_dir/source"
depmod -b "$work/rootfs" -ae -E "$work/build/Module.symvers" "$kver" 2>"$work/depmod.log"
if [ -s "$work/depmod.log" ]; then
    cat "$work/depmod.log" >&2
    echo "Kernel module dependency or symbol-version validation failed" >&2
    exit 1
fi
modinfo -b "$work/rootfs" -k "$kver" -F alias mt76x2u | grep -qi 'v0E8Dp7612'
modinfo -b "$work/rootfs" -k "$kver" -F alias 8821cu | grep -qi 'v0BDApC820'
checks=$(find "$module_dir" -type f -name '*.ko.xz' -print0 |
    xargs -0 xz --robot --list | awk '$1 == "file" {print $7}' | sort -u)
test "$checks" = CRC32 || { echo "Unexpected module compression checks: $checks" >&2; exit 1; }

(cd "$work" && sha256sum build/arch/arm64/boot/Image \
    "build/arch/arm64/boot/dts/rockchip/$DTB" \
    "rootfs/lib/modules/$kver/extra/8821cu.ko" > SHA256SUMS)
echo "Kernel and modules built in $work"
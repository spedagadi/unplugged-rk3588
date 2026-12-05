#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 2 ]; then
    echo "Usage: $0 <vendor-os-archive> <new-work-directory>" >&2
    exit 2
fi

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
archive=$(realpath "$1")
work=$2
# The board profile supplies this when the vendor rootfs differs from the
# FriendlyElec Noble archive this repository was qualified against.
expected=${VENDOR_SHA:-ebed81a933400550ea6aa17ceb18e640a373fc737a9b314923e6c401001627f9}
snapshot=https://snapshot.ubuntu.com/ubuntu/20261201T000000Z
cache=${PACKAGE_CACHE:-}

for cmd in curl dpkg-deb losetup mount mountpoint realpath rsync sha256sum simg2img sudo tar; do
    command -v "$cmd" >/dev/null || { echo "Missing required command: $cmd" >&2; exit 1; }
done
test -f "$archive" || { echo "Vendor OS archive not found: $archive" >&2; exit 1; }
printf '%s  %s\n' "$expected" "$archive" | sha256sum -c -
if [ -n "$cache" ]; then
    cache=$(realpath "$cache")
    test -d "$cache" || { echo "Package cache not found: $cache" >&2; exit 1; }
fi
mkdir "$work" || { echo "Work directory must not already exist: $work" >&2; exit 1; }
work=$(cd "$work" && pwd)
mkdir "$work/root" "$work/sysroot" "$work/packages" "$work/package-files"
loop=
cleanup() {
    if mountpoint -q "$work/root"; then sudo umount "$work/root"; fi
    if [ -n "$loop" ]; then sudo losetup -d "$loop"; fi
}
trap cleanup EXIT

tar -xOzf "$archive" ubuntu-noble-minimal-arm64/rootfs.img > "$work/rootfs.img"
simg2img "$work/rootfs.img" "$work/rootfs.raw"
loop=$(sudo losetup --read-only --find --show "$work/rootfs.raw")
sudo mount -t ext4 -o ro,noload,nodev,nosuid "$loop" "$work/root"
rsync -a --no-owner --no-group "$work/root/usr/" "$work/sysroot/usr/"
for dir in lib lib64; do
    if [ -e "$work/root/$dir" ] || [ -L "$work/root/$dir" ]; then
        cp -a --no-preserve=ownership "$work/root/$dir" "$work/sysroot/$dir"
    fi
done
sudo umount "$work/root"
sudo losetup -d "$loop"
loop=

count=0
while read -r hash path extra; do
    case "$hash" in ''|\#*) continue ;; esac
    [[ $hash =~ ^[0-9a-f]{64}$ ]] && [[ $path == pool/* ]] && [ -z "${extra:-}" ] ||
        { echo "Invalid package lock entry" >&2; exit 1; }
    name=${path##*/}
    case "$name" in ''|.|..) echo "Invalid package filename" >&2; exit 1 ;; esac
    target="$work/packages/$name"
    test ! -e "$target" || { echo "Duplicate package filename: $name" >&2; exit 1; }
    if [ -n "$cache" ]; then
        test -f "$cache/$name" || { echo "Missing cached package: $name" >&2; exit 1; }
        cp "$cache/$name" "$target"
    else
        if ! curl --fail --location --retry 3 --output "$target" "$snapshot/$path"; then
            echo "Snapshot download failed for $name; trying Ubuntu ports" >&2
            curl --fail --location --retry 3 --output "$target" \
                "https://ports.ubuntu.com/ubuntu-ports/$path"
        fi
    fi
    printf '%s  %s\n' "$hash" "$target" | sha256sum -c -
    dpkg-deb -x "$target" "$work/package-files"
    count=$((count + 1))
done < "$here/ubuntu-build-packages.lock"
test "$count" -gt 0 || { echo "Package lock is empty" >&2; exit 1; }
rsync -a --no-owner --no-group "$work/package-files/" "$work/sysroot/"
echo "Sysroot prepared at $work/sysroot"

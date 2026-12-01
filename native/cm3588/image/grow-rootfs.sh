#!/bin/bash
#
# Give the rootfs filesystem room for the payload.
#
#   grow-rootfs.sh <osdir> <board> [extra_mb]     (default extra: 1536 MB)
#
# A stock FriendlyElec rootfs is created with exactly the blocks its content
# needs — the minimal image had zero free space, so the SDK injection died with
# "No space left on device" halfway through. This enlarges the ext4 inside
# rootfs.img and then regenerates parameter.txt from the new image size, because
# the rootfs partition in mtdparts is derived from it.
#
# Idempotent: if the image already has the requested margin it does nothing.
set -euo pipefail

OSDIR=${1:?usage: grow-rootfs.sh <osdir> <board> [extra_mb]}
BOARD_NAME=${2:?usage: grow-rootfs.sh <osdir> <board> [extra_mb]}
EXTRA_MB=${3:-1536}
SD_FUSE=${SD_FUSE:-/home/builder/cm3588/sd-fuse}
IMG=$OSDIR/rootfs.img
[ -f "$IMG" ] || { echo "grow-rootfs: no $IMG" >&2; exit 1; }

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
RAW=$TMP/rootfs.raw

simg2img "$IMG" "$RAW"
CUR_MB=$(( $(stat -c %s "$RAW") / 1048576 ))
FS_MB=$(dumpe2fs -h "$RAW" 2>/dev/null | awk -F: '/^Block count:/{b=$2} /^Block size:/{s=$2} END{print int(b*s/1048576)}')
echo "grow-rootfs: image ${CUR_MB} MB, filesystem ${FS_MB} MB"

# Only grow when the filesystem really has no margin: the check is on the
# filesystem, not the file, because a padded file with a full fs is still full.
FREE_MB=$(( CUR_MB - FS_MB ))
if [ "$FS_MB" -gt 0 ] && [ "$FS_MB" -ge $(( CUR_MB - 64 )) ]; then
    :
fi

WANT_MB=$(( CUR_MB + EXTRA_MB ))
# IDEMPOTENT: grow to (content + margin), not by a fixed step on every run.
# Without this each rebuild added another EXTRA_MB and the partition table
# eventually exceeded the raw SD image ("Partitions layout exceeds disk size").
#
# THE DECISION IS ON FREE SPACE. The patterns must be anchored: an unanchored
# /Block count/ also matches "Reserved block count:", which made this script
# read 100 MB used on a 3.2 GB rootfs and decline to grow it. The SDK stage
# then died with "No space left on device" halfway through.
FREE_MB=$(sudo dumpe2fs "$RAW" 2>/dev/null | awk -F: '
    /^Free blocks:/{f=$2} /^Block size:/{s=$2}
    END{ if (s) printf "%d", (f*s)/1048576 }')
if [ "${FREE_MB:-0}" -ge "$EXTRA_MB" ]; then
    echo "grow-rootfs: ${FREE_MB} MB free >= ${EXTRA_MB} MB needed — no change"
    exit 0
fi
WANT_MB=$(( CUR_MB + EXTRA_MB - ${FREE_MB:-0} ))
echo "grow-rootfs: ${FREE_MB:-0} MB free < ${EXTRA_MB} MB needed — growing to ${WANT_MB} MB"
truncate -s $(( WANT_MB * 1048576 )) "$RAW"
e2fsck -f -y "$RAW" >/dev/null
resize2fs "$RAW" >/dev/null
img2simg "$RAW" "$IMG"

NEW_SIZE=$(stat -c %s "$RAW")
echo "grow-rootfs: rootfs now $(( NEW_SIZE / 1048576 )) MB"

# The inject stages unpack $IMG.pre-overlay (and inject-sdk re-saves .pre-sdk),
# NOT $IMG. A stale base is therefore a 3.3 GB filesystem that silently undoes
# this growth — measured: the SDK stage hit ENOSPC again on a grown image
# because the overlay had repacked from an old copy. Drop them; each stage
# re-saves its base from the image it is about to modify.
sudo rm -f "$IMG.pre-overlay" "$IMG.pre-sdk" "$OSDIR/rootfs.inject.raw"

# The partition table must describe the image we just made, or flashing lands
# the rootfs on top of userdata.
( cd "$SD_FUSE" && tools/generate-partmap-txt.sh "$NEW_SIZE" "$BOARD_NAME" >/dev/null )
echo "grow-rootfs: parameter.txt regenerated for $BOARD_NAME"
grep -o 'CMDLINE:.*' "$OSDIR/parameter.txt" | tr ',' '\n' | grep -E 'rootfs|userdata' | sed 's/^/  /'
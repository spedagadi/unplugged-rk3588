#!/bin/sh
# Mount a removable volume the moment it appears, and say where it went.
#
#   unplugged-usb-mount /dev/sda1     (called by unplugged-usb-mount@.service)
#
# Policy, and why:
#   * NTFS is mounted READ-ONLY. These are the owner's film drives, written by
#     another machine; a player must never repair, replay journals or renumber
#     anything on them. `ro` also lets a dirty volume mount at all.
#   * Path is /media/pi/<LABEL> — the same place the library's stored paths
#     already point (…/media/pi/New Volume/…), so a re-plugged drive is the SAME
#     library, not a second one with a different path.
#   * The label is sanitised into a directory name; collisions fall back to the
#     UUID so two drives can never mount over each other.
#   * An existing mount is left alone: the boot-time fstab entry and this rule
#     must not fight.
set -u
DEV=${1:-}
[ -n "$DEV" ] && [ -b "$DEV" ] || exit 0

# One volume per device: ignore the whole-disk node, act on partitions only.
case "$DEV" in
    *[0-9]) ;;
    *) exit 0 ;;
esac

# Already mounted? Nothing to do (fstab won at boot, or we ran twice).
# findmnt, not /proc/mounts: a label with a space appears there as "\040", so a
# literal match silently fails while the volume IS mounted (measured: "New
# Volume" mounted by ntfs3, reported as a failure).
# Tell the library a volume is here: marker for a live reload, and the scan
# itself so it runs whatever screen the shell is on. The shell only watches the
# marker on the Home screen, and HDMI input is not Home — a drive plugged there
# used to stay unindexed until someone visited the library. The lock in
# rescan_library.sh makes these two triggers safe.
notify_library() {
    mkdir -p /home/pi/.unplugged/run 2>/dev/null
    : > /home/pi/.unplugged/run/rescan.request
    chown -R pi:pi /home/pi/.unplugged/run 2>/dev/null
    if [ -x /home/pi/shell/rescan_library.sh ] &&
       command -v runuser >/dev/null 2>&1; then
        setsid runuser -u pi -- /home/pi/shell/rescan_library.sh \
            >>/home/pi/.unplugged/run/scan.log 2>&1 &
    fi
}

if findmnt -rn -S "$DEV" >/dev/null 2>&1; then
    # Something else won the mount race — udisks2 automounts removable media on
    # this image, and this unit is only WANTED, not ordered against it. The
    # mount is fine; the library still needs to know.
    ACTUAL=$(findmnt -rn -S "$DEV" -o TARGET | head -1)
    logger -t unplugged-usb "$DEV already mounted at $ACTUAL"
    notify_library
    exit 0
fi

TYPE=$(blkid -o value -s TYPE "$DEV" 2>/dev/null)
case "$TYPE" in
    ntfs|ntfs3|vfat|exfat|ext4|ext3|ext2) ;;
    "") exit 0 ;;          # no filesystem yet (being formatted, or a raw disk)
    *) exit 0 ;;           # swap, LVM, LUKS: not a media volume
esac

LABEL=$(blkid -o value -s LABEL "$DEV" 2>/dev/null)
UUID=$(blkid -o value -s UUID "$DEV" 2>/dev/null)
NAME=$(printf '%s' "${LABEL:-$UUID}" | tr '/' '_' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
[ -n "$NAME" ] || NAME=$(basename "$DEV")
MP="/media/pi/$NAME"
# A second drive with the same label must not mount over the first one.
if findmnt -n -o TARGET --target "$MP" 2>/dev/null | grep -qx "$MP"; then
    MP="/media/pi/$NAME-$UUID"
fi

mkdir -p "$MP" || exit 1
chown pi:pi "$MP" 2>/dev/null

case "$TYPE" in
    ntfs|ntfs3)
        # ro: never touch the owner's film drives. uid/gid so the shell can read.
        mount -t ntfs3 -o ro,uid=1000,gid=1000,noatime,big_writes "$DEV" "$MP" 2>/dev/null ||
        mount -t ntfs-3g -o ro,uid=1000,gid=1000,noatime "$DEV" "$MP" 2>/dev/null ||
        mount -t ntfs -o ro,uid=1000,gid=1000,noatime "$DEV" "$MP" 2>/dev/null
        ;;
    vfat)
        mount -t vfat -o ro,uid=1000,gid=1000,iocharset=utf8,noatime "$DEV" "$MP" 2>/dev/null ||
        mount -t vfat -o rw,uid=1000,gid=1000,iocharset=utf8,noatime "$DEV" "$MP" 2>/dev/null
        ;;
    exfat)
        mount -t exfat -o ro,uid=1000,gid=1000,noatime "$DEV" "$MP" 2>/dev/null ||
        mount -t exfat -o rw,uid=1000,gid=1000,noatime "$DEV" "$MP" 2>/dev/null
        ;;
    ext4|ext3|ext2)
        # noload: do not replay a journal on someone else's disk.
        mount -t "$TYPE" -o ro,noload,noatime "$DEV" "$MP" 2>/dev/null ||
        mount -t "$TYPE" -o ro,noatime "$DEV" "$MP" 2>/dev/null
        ;;
esac

if findmnt -rn -S "$DEV" >/dev/null 2>&1; then
    ACTUAL=$(findmnt -rn -S "$DEV" -o TARGET | head -1)
    logger -t unplugged-usb "mounted $DEV ($TYPE) at $ACTUAL"
    # Marker for the shell's live reload + the scan itself, in the background.
    notify_library
    exit 0
fi

logger -t unplugged-usb "FAILED to mount $DEV ($TYPE)"
exit 1
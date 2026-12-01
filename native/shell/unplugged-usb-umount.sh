#!/bin/sh
# Unmount a removable volume when its device goes away, and clean up the
# directory only if it is empty (a half-copied poster may be in there).
#   unplugged-usb-umount /dev/sda1
set -u
DEV=${1:-}
[ -n "$DEV" ] || exit 0
# findmnt: handles the "\040" escaping /proc/mounts uses for a label's space.
MP=$(findmnt -rn -S "$DEV" -o TARGET 2>/dev/null | head -1)
[ -n "$MP" ] || exit 0
umount -l "$MP" 2>/dev/null || umount "$MP" 2>/dev/null
if ! findmnt -rn -S "$DEV" >/dev/null 2>&1; then
    rmdir "$MP" 2>/dev/null
    logger -t unplugged-usb "unmounted $DEV from $MP"
fi
exit 0
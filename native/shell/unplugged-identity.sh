#!/bin/sh
# Give this board its own name on the network, once, at first boot.
#
#   unplugged-cm3588-<first 4 hex of the SoC serial>
#
# The serial is the only identifier that survives a reflash: the eth0 MAC is
# locally administered (it changes when the image is rebuilt), and
# /etc/machine-id is identical on every card flashed from the same image. Two
# boards must never answer to the same name, which is exactly what a baked
# hostname would do.
set -u

prefix=${UNPLUGGED_IDENTITY_PREFIX:-unplugged-cm3588}
case "$prefix" in
    *[!a-z0-9-]*|'') echo "invalid identity prefix" >&2; exit 1 ;;
esac
current=$(hostname 2>/dev/null || echo "")
case "$current" in
    "$prefix"-*) exit 0 ;;
esac

serial=$(tr -d '\0\r\n ' < /proc/device-tree/serial-number 2>/dev/null || true)
[ -n "$serial" ] || { echo "no SoC serial; keeping '$current'" >&2; exit 0; }
short=$(printf '%s' "$serial" | cut -c1-4 | tr 'A-Z' 'a-z')
[ -n "$short" ] || exit 0
new="$prefix-$short"

# NOT hostnamectl: this runs before D-Bus (DefaultDependencies=no), and
# hostnamectl needs the bus. Writing the file and the kernel name directly is
# what hostnamectl would do, without the dependency.
write_name() {
    printf '%s\n' "$new" > /etc/hostname 2>/dev/null
}
if ! write_name; then
    # A read-only root here means the remount has not happened yet. The unit
    # orders against systemd-remount-fs now, but a manual run (or an older unit
    # left on an upgraded card) can still arrive first — remount and retry once
    # rather than dying silently and leaving the vendor name in place.
    echo "identity: /etc/hostname not writable; remounting / read-write" >&2
    mount -o remount,rw / 2>/dev/null || true
    write_name || {
        echo "identity: cannot write /etc/hostname — keeping '$current'" >&2
        exit 0
    }
fi
hostname "$new" 2>/dev/null || true
if grep -q '^127\.0\.1\.1' /etc/hosts; then
    sed -i "s/^127\.0\.1\.1.*/127.0.1.1 $new/" /etc/hosts 2>/dev/null || true
else
    printf '127.0.1.1 %s\n' "$new" >> /etc/hosts 2>/dev/null || true
fi
echo "hostname: $new"
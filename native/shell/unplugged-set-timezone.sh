#!/bin/sh
# Set the board's time zone, with the validation in one auditable place.
#
#   unplugged-set-timezone <Area/City>
#
# Installed root-owned at /usr/local/sbin/unplugged-set-timezone and granted to
# the service user by /etc/sudoers.d/020-unplugged. The shell only ever asks
# for a zone name it got from `timedatectl list-timezones`; this script proves
# that the name is a real zone before systemd sees it.
set -eu
zone=${1:-}
case "$zone" in
    ""|*..*|/*|*' '*) echo "invalid zone" >&2; exit 2 ;;
esac
case "$zone" in
    *[!A-Za-z0-9_+/-]*) echo "invalid zone" >&2; exit 2 ;;
esac
if [ ! -f "/usr/share/zoneinfo/$zone" ]; then
    echo "unknown zone: $zone" >&2
    exit 2
fi
timedatectl set-timezone "$zone"
echo "time zone: $zone"
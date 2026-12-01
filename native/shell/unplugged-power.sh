#!/bin/sh
# Shut down or reboot the board — and nothing else.
#
#   unplugged-power poweroff | reboot
#
# Installed root-owned at /usr/local/sbin/unplugged-power and granted by name
# in /etc/sudoers.d/020-unplugged. The page can reach exactly these two verbs;
# it cannot reach systemctl in general.
set -eu
case "${1:-}" in
    poweroff|shutdown) systemctl poweroff ;;
    reboot)            systemctl reboot ;;
    *)
        echo "usage: unplugged-power poweroff|reboot" >&2
        exit 2
        ;;
esac
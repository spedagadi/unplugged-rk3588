#!/bin/sh
# The board-side Wi-Fi safety net.
#
#   wifi_revert.sh <device> <previous profile>
#
# Started (in its own session) by wifi_ctl.sh connect. If the join has not
# written $RUN/wifi.ok within 60 s, put the previous network back. This is the
# only thing that can rescue a user who changed Wi-Fi from a page served over
# Wi-Fi: the browser dies with the link, but the board still has to come back.
set -u
RUN=${HOME:-/home/pi}/.unplugged/run
mkdir -p "$RUN" 2>/dev/null
dev=${1:-wlan0}
prev=${2:-}
sleep 60
[ -f "$RUN/wifi.ok" ] && exit 0
# Only rescue a join that is still in flight. A join that already answered
# "connected" or "failed:…" has settled: there is nothing to revert, and
# undoing a successful one here would be worse than doing nothing.
pending=$(head -1 "$RUN/wifi.pending" 2>/dev/null)
[ "$pending" = "connecting" ] || exit 0
sudo -n nmcli device disconnect "$dev" >/dev/null 2>&1
if [ -n "$prev" ]; then
    sudo -n nmcli connection up id "$prev" >/dev/null 2>&1
fi
echo "reverted" > "$RUN/wifi.pending"
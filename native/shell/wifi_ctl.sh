#!/bin/sh
# Wi-Fi control for the shell's web page.
#
# NetworkManager owns the device, the profiles and the password; this script is
# the only place that talks to nmcli, so the C++ side never parses a
# human-readable table.
#
#   wifi_ctl.sh status          key=value lines, one per line
#   wifi_ctl.sh scan            {"networks":[…]} JSON
#   wifi_ctl.sh connect         SSID and PSK on stdin; joins, arms the watchdog
#   wifi_ctl.sh forget <ssid>   delete the saved profile
#
set -u
RUN=${HOME:-/home/pi}/.unplugged/run
mkdir -p "$RUN" 2>/dev/null
# THE RUN DIRECTORY MAY NOT BE OURS. On an image where a root service created
# it first, this script (running as pi) can neither write the join state nor be
# read back by the page: the user presses Connect and nothing at all happens.
# A join must still work and still REPORT, so fall back to a directory we can
# write. `status` resolves it the same way, so the page and the helper agree.
if [ ! -w "$RUN" ]; then
    RUN=${TMPDIR:-/tmp}/unplugged-run
    mkdir -p "$RUN" 2>/dev/null
fi

wifi_dev() {
    nmcli -t -f DEVICE,TYPE device status 2>/dev/null |
        awk -F: '$2=="wifi" { print $1; exit }'
}

# The active Wi-Fi profile's name, so the watchdog can put it back.
active_wifi_profile() {
    nmcli -t -f NAME,TYPE connection show --active 2>/dev/null |
        awk -F: '$2=="802-11-wireless" { print $1; exit }'
}

case "${1:-}" in
status)
    dev=$(wifi_dev)
    if [ -z "$dev" ]; then
        echo "present=0"
        exit 0
    fi
    state=$(nmcli -t -f DEVICE,STATE device status 2>/dev/null |
        awk -F: -v d="$dev" '$1==d { print $2; exit }')
    echo "present=1"
    echo "if=$dev"
    echo "state=$state"
    ssid=""
    sig=0
    sec=""
    ip=""
    if [ "$state" = "connected" ]; then
        # Fields from the right: …:SIGNAL:SECURITY. The SSID may itself contain
        # a colon, which nmcli escapes, so it is everything before those two.
        row=$(nmcli -t -f ACTIVE,SSID,SIGNAL,SECURITY device wifi list ifname "$dev" 2>/dev/null |
            awk -F: '$1=="yes" { print; exit }')
        if [ -n "$row" ]; then
            sig=$(echo "$row" | awk -F: '{ print $(NF-1) }')
            sec=$(echo "$row" | awk -F: '{ print $NF }')
            ssid=$(echo "$row" | awk -F: '{ s=""; for (i=2; i<=NF-2; i++) s=s (i>2?":":"") $i; print s }')
        fi
        [ "$sec" = "--" ] && sec=""
        ip=$(nmcli -t -f IP4.ADDRESS device show "$dev" 2>/dev/null |
            awk -F: 'NR==1 { sub(/\/.*/, "", $2); print $2; exit }')
    fi
    echo "ssid=$ssid"
    echo "signal=$sig"
    echo "sec=$sec"
    echo "ip=$ip"
    if [ -f "$RUN/wifi.pending" ]; then
        echo "pending=$(head -1 "$RUN/wifi.pending" 2>/dev/null)"
    else
        echo "pending="
    fi
    ;;
scan)
    dev=$(wifi_dev)
    if [ -z "$dev" ]; then
        echo '{"error":"no wifi device"}'
        exit 1
    fi
    nmcli device wifi rescan ifname "$dev" >/dev/null 2>&1
    # The scan lands a couple of seconds after the request; listing immediately
    # returns the previous scan, which is how a UI ends up missing a network.
    sleep 3
    out=$(nmcli -t -f ACTIVE,SSID,SIGNAL,SECURITY,CHAN device wifi list ifname "$dev" 2>/dev/null |
        python3 "$(dirname "$0")/wifi_scan.py")
    if [ -n "$out" ]; then
        echo "$out"
    else
        echo '{"error":"scan failed"}'
    fi
    ;;
connect)
    # SSID and PSK arrive on stdin: the shell does not put the password in this
    # script's argv. (nmcli itself still receives it on its own argv.)
    IFS= read -r ssid || exit 1
    IFS= read -r psk || psk=""
    dev=$(wifi_dev)
    if [ -z "$dev" ]; then
        echo "error:no wifi device"
        exit 1
    fi
    prev=$(active_wifi_profile)
    rm -f "$RUN/wifi.ok"
    echo "connecting" > "$RUN/wifi.pending"
    # The watchdog runs in its own session: this script exits as soon as nmcli
    # answers, but the safety net has to outlive the request — and the app.
    # Without it, a wrong password on a cable-less unit locks the user out.
    setsid "$(dirname "$0")/wifi_revert.sh" "$dev" "$prev" >/dev/null 2>&1 &
    # MODIFYING nmcli calls run through sudo -n: NetworkManager's polkit policy
    # grants only settings.modify.system to a local session, and there is no
    # agent on this box to answer the network-control prompt. The service user
    # already holds passwordless sudo for the system commands the shell runs.
    if sudo -n nmcli --wait 45 device wifi connect "$ssid" password "$psk" ifname "$dev" \
        >"$RUN/wifi.log" 2>&1; then
        touch "$RUN/wifi.ok"
        echo "connected" > "$RUN/wifi.pending"
        exit 0
    fi
    reason=$(tail -1 "$RUN/wifi.log" 2>/dev/null | tr -d '\r' | cut -c1-120)
    echo "failed:${reason:-join failed}" > "$RUN/wifi.pending"
    [ -n "$prev" ] && sudo -n nmcli connection up id "$prev" >/dev/null 2>&1
    echo "error:${reason:-join failed}"
    exit 1
    ;;
forget)
    ssid=${2:-}
    if [ -z "$ssid" ]; then
        echo "error:missing ssid"
        exit 1
    fi
    if sudo -n nmcli connection delete id "$ssid" >/dev/null 2>&1; then
        echo "ok"
    else
        echo "error:no saved profile for $ssid"
        exit 1
    fi
    ;;
*)
    echo "usage: wifi_ctl.sh status|scan|connect|forget" >&2
    exit 2
    ;;
esac
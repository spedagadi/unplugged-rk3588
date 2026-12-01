#!/bin/bash
# Recover a wedged RTL8821CU USB Wi-Fi adapter.
#
# THE FAILURE THIS EXISTS FOR (2026-11-26). The stick stayed enumerated and
# associated (link quality 99/100, 5 GHz), ping from outside still answered,
# but TCP data stopped dead: SSH never sent its banner, the web page served no
# byte, and 13% of segments were retransmitted. dmesg showed nothing until the
# device was re-enumerated; unplugging and replugging the stick fixed it. The
# board itself was healthy the whole time.
#
# WHAT IT DOES. Every INTERVAL seconds it opens a TCP connection to the default
# gateway. That is the path that failed (SYN out, SYN-ACK back) and it stays
# meaningful while ICMP still answers — which is exactly what made the wedge
# look like a live link. After FAILS consecutive failures it performs locally
# what the replug did: toggling the USB device's `authorized` flag forces a
# re-enumeration, and udev then re-runs the zero-CD switch if the stick comes
# back in disk mode. Recoveries are throttled so a genuinely dead network or
# powered-off router cannot turn this into a loop.
#
# Not `ping`: the image's `pi` has no CAP_NET_RAW and ping fails outright.
set -u

IFACE=${IFACE:-wlan0}
INTERVAL=${INTERVAL:-60}
FAILS=${FAILS:-3}
PORTS=${PORTS:-"80 53"}
MAX_PER_HOUR=${MAX_PER_HOUR:-5}

log() { echo "wifi-watchdog: $*" >&2; }

tcp_ok() {
    # /dev/tcp is a bash feature; the 3 s bound keeps a black-holed SYN cheap.
    timeout 3 bash -c "exec 3<>/dev/tcp/$1/$2" 2>/dev/null
}

fails=0
attempts=0
window_start=$(date +%s)
log "started (iface=$IFACE every ${INTERVAL}s, ${FAILS} failures, ports:$PORTS)"

while :; do
    sleep "$INTERVAL"

    # No interface means the device is already gone (or another adapter is in
    # use); re-enumerating would be the wrong move.
    [ -e "/sys/class/net/$IFACE" ] || { fails=0; continue; }

    gw=$(ip route show default 2>/dev/null | awk '{print $3; exit}')
    [ -n "${gw:-}" ] || { fails=0; continue; }

    ok=0
    for p in $PORTS; do
        if tcp_ok "$gw" "$p"; then ok=1; break; fi
    done
    if [ "$ok" -eq 1 ]; then
        [ "$fails" -gt 0 ] && log "gateway $gw answers again"
        fails=0
        continue
    fi

    fails=$((fails + 1))
    log "gateway $gw unreachable over TCP ($fails/$FAILS)"
    [ "$fails" -ge "$FAILS" ] || continue

    now=$(date +%s)
    if [ $((now - window_start)) -ge 3600 ]; then
        window_start=$now
        attempts=0
    fi
    if [ "$attempts" -ge "$MAX_PER_HOUR" ]; then
        log "already re-enumerated $attempts times this hour; backing off 30 min"
        sleep 1800
        fails=0
        continue
    fi

    # /sys/class/net/wlan0/device -> .../usb5/5-1/5-1:1.2 ; the DEVICE is 5-1.
    dev=$(basename "$(readlink -f "/sys/class/net/$IFACE/device" 2>/dev/null)")
    usb=${dev%%:*}
    path="/sys/bus/usb/devices/$usb"
    case "$(readlink -f "/sys/class/net/$IFACE/device" 2>/dev/null)" in
        */usb*) ;;
        *) log "$IFACE is not on USB (dev=$dev); not re-enumerating"; fails=0; continue ;;
    esac
    if [ -z "$usb" ] || [ ! -e "$path" ]; then
        log "cannot resolve the USB device for $IFACE (dev=$dev)"
        fails=0
        continue
    fi

    attempts=$((attempts + 1))
    log "re-enumerating USB device $usb (attempt $attempts this hour)"
    echo 0 > "$path/authorized" 2>/dev/null
    sleep 3
    echo 1 > "$path/authorized" 2>/dev/null
    fails=0
done
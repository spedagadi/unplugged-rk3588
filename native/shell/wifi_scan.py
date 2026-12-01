#!/usr/bin/env python3
"""Turn nmcli's wifi list into the JSON the page reads.

stdin is `nmcli -t -f ACTIVE,SSID,SIGNAL,SECURITY,CHAN device wifi list`, one
network per line. nmcli escapes a colon inside an SSID, so the SSID is
everything between the ACTIVE flag and the last three fields.

This is a separate file rather than a heredoc: `python3 - <<EOF` in a pipeline
replaces stdin with the script, and the piped nmcli output is silently lost
(which reads as "0 networks").
"""
import json
import sys

nets = {}
for line in sys.stdin:
    line = line.rstrip("\n")
    if not line:
        continue
    f = line.split(":")
    if len(f) < 5:
        continue
    active = f[0]
    ssid = ":".join(f[1:-3])
    sig, sec, chan = f[-3], f[-2], f[-1]
    if ssid in ("", "--"):
        continue
    if sec == "--":
        sec = ""
    try:
        sig = int(sig)
    except ValueError:
        sig = 0
    try:
        chan = int(chan)
    except ValueError:
        chan = 0
    # One entry per SSID (mesh/repeater shows several): keep the strongest,
    # and remember whether one of them is the network we are on.
    cur = nets.get(ssid)
    if cur is None:
        nets[ssid] = {"ssid": ssid, "signal": sig, "sec": sec,
                      "chan": chan, "active": 1 if active == "yes" else 0}
    else:
        if sig > cur["signal"]:
            cur["signal"] = sig
            cur["chan"] = chan
            cur["sec"] = sec
        if active == "yes":
            cur["active"] = 1

print(json.dumps({"networks": sorted(nets.values(), key=lambda n: -n["signal"])}))
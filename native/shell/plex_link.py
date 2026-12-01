#!/usr/bin/env python3
"""Link this board to a Plex account with the PIN flow, then add a source.

Plex's own "link a device" flow, with the token staying on the board:

    begin <wait seconds>   ask plex.tv for a PIN, then watch it until the user
                           approves it at plex.tv/link (or scans the QR the
                           page shows). On approval the servers the account can
                           reach are listed. State lives in
                           ~/.unplugged/run/plex_link.json (0600): the page
                           polls it and NEVER sees the token.
    claim <index> <name>   take server <index> from the last link, append
                           "plex|<name>|server=...&token=..." to
                           ~/.unplugged/sources.conf, run the sync, and remove
                           the link state (the token now lives only in
                           sources.conf, mode 0600).
    cancel                 forget the pending link.

The client identifier is stable per board: Plex ties the approval to it, and a
new identifier on every attempt would make an approved PIN unusable.
"""

import json
import os
import re
import sys
import time
import urllib.parse
import urllib.request

HOME = os.path.expanduser("~")
RUN = os.path.join(HOME, ".unplugged", "run")
STATE = os.path.join(RUN, "plex_link.json")
CONF = os.path.join(HOME, ".unplugged", "sources.conf")
IDFILE = os.path.join(HOME, ".unplugged", "plex_client_id")

PLEX_TV = "https://plex.tv/api/v2"
TIMEOUT = 12

# Plex advertises a LAN connection as https://<ip-with-dashes>.<hash>.plex.direct:<port>
# — a NAME, which needs DNS. This board's resolver answers plex.tv but returns
# nothing for *.plex.direct (measured), so the address the name already carries
# is what we use: the same server, no lookup, and no TLS to validate because
# direct play is plain HTTP on the LAN.
_IP_NAME = re.compile(
    r"^https?://([0-9]{1,3}(?:-[0-9]{1,3}){3})\.[0-9a-f]+\.plex\.direct"
    r"(?::([0-9]+))?$")


def plain_uri(uri):
    """Any advertised connection -> "host:port", the form sources.conf stores.

    Plex advertises <ip-with-dashes>.<hash>.plex.direct, a NAME this board
    cannot resolve (plex.tv resolves; *.plex.direct does not). The address is
    already in the name, and direct play is plain HTTP, so the stored form is
    the address Plex itself put there.
    """
    m = _IP_NAME.match(uri or "")
    if m:
        return "%s:%s" % (m.group(1).replace("-", "."),
                          m.group(2) or "32400")
    parts = urllib.parse.urlsplit(uri or "")
    if parts.hostname:
        return "%s:%s" % (parts.hostname, parts.port or 32400)
    return uri or ""


def client_id():
    """A stable 32-hex identifier for this board."""
    try:
        with open(IDFILE, encoding="utf-8") as fh:
            v = fh.read().strip()
        if len(v) >= 16:
            return v
    except OSError:
        pass
    v = os.urandom(16).hex()
    os.makedirs(os.path.dirname(IDFILE), exist_ok=True)
    with open(IDFILE, "w", encoding="utf-8") as fh:
        fh.write(v)
    os.chmod(IDFILE, 0o600)
    return v


def headers():
    return {
        "X-Plex-Product": "Unplugged",
        "X-Plex-Version": "0.1.0",
        "X-Plex-Client-Identifier": client_id(),
        "X-Plex-Device-Name": "Unplugged",
        "Accept": "application/json",
    }


def write_state(doc):
    os.makedirs(RUN, exist_ok=True)
    tmp = STATE + ".tmp"
    with open(tmp, "w", encoding="utf-8") as fh:
        json.dump(doc, fh)
    os.chmod(tmp, 0o600)
    os.replace(tmp, STATE)


def read_state():
    try:
        with open(STATE, encoding="utf-8") as fh:
            return json.load(fh)
    except (OSError, ValueError):
        return {}


def plex_json(url, token=None, method="GET", data=b""):
    hdrs = headers()
    if token:
        hdrs["X-Plex-Token"] = token
    req = urllib.request.Request(url, data=data if method == "POST" else None,
                                 headers=hdrs, method=method)
    with urllib.request.urlopen(req, timeout=TIMEOUT) as r:
        return json.loads(r.read().decode("utf-8", "replace"))


def server_list(token):
    """Servers this account can reach, best connection first."""
    doc = plex_json(PLEX_TV + "/resources?includeHttps=1&includeRelay=1", token)
    out = []
    for res in doc if isinstance(doc, list) else []:
        if "server" not in (res.get("provides") or ""):
            continue
        conns = res.get("connections") or []
        # A local, direct connection is what this box wants; relay is allowed
        # as a last resort because it is the only one that may work off-LAN.
        local = [c for c in conns if c.get("local")] or \
                [c for c in conns if not c.get("relay")] or conns
        if not local:
            continue
        uri = plain_uri(local[0].get("uri") or "")
        if not uri:
            continue
        out.append({"name": res.get("name") or res.get("product") or "Plex",
                    "uri": uri, "owned": bool(res.get("owned"))})
    return out


def begin(wait_seconds):
    write_state({"state": "starting"})
    doc = plex_json(PLEX_TV + "/pins?strong=false", method="POST", data=b"")
    pin_id, code = doc.get("id"), doc.get("code") or ""
    if not pin_id or not code:
        write_state({"state": "error", "error": "plex.tv did not return a PIN"})
        return 1
    write_state({"state": "waiting", "id": pin_id, "code": code[:4].upper(),
                 "link": "https://plex.tv/link",
                 "started": int(time.time())})
    deadline = time.time() + max(60, wait_seconds)
    while time.time() < deadline:
        time.sleep(2)
        try:
            poll = plex_json("%s/pins/%s?code=%s" % (PLEX_TV, pin_id,
                                                     urllib.parse.quote(code)))
        except Exception as e:                       # noqa: BLE001
            write_state({"state": "waiting", "id": pin_id, "code": code[:4].upper(),
                         "link": "https://plex.tv/link", "note": str(e)[:120],
                         "started": int(time.time())})
            continue
        token = poll.get("authToken")
        if not token:
            continue
        try:
            servers = server_list(token)
        except Exception as e:                       # noqa: BLE001
            write_state({"state": "error",
                         "error": "linked, but the server list failed: %s"
                                  % str(e)[:120]})
            return 2
        if not servers:
            write_state({"state": "error",
                         "error": "linked, but this account can see no Plex "
                                  "server"})
            return 2
        # The token is written HERE and only here; the page polls this file
        # through a route that strips it.
        write_state({"state": "linked", "servers": servers, "token": token})
        return 0
    write_state({"state": "expired",
                 "error": "the code was not approved in time"})
    return 3


def claim(index, name):
    st = read_state()
    if st.get("state") != "linked" or not st.get("token"):
        print("plex_link: nothing to claim")
        return 2
    servers = st.get("servers") or []
    if index < 0 or index >= len(servers):
        print("plex_link: no such server")
        return 2
    # THE SERVER NAMES ITSELF. A Plex source is "the HTPC server", not a label
    # the user has to invent: the name comes from Plex, sanitised to the one
    # form the box can use as a folder name.
    if not name:
        base = servers[index].get("name") or "plex"
        name = re.sub(r"[^A-Za-z0-9_-]+", "-", base).strip("-")[:24] or "plex"
    # The route needs the name it did not supply, to run the sync after this.
    os.makedirs(RUN, exist_ok=True)
    with open(os.path.join(RUN, "plex_claim_name"), "w", encoding="utf-8") as fh:
        fh.write(name)
    server, token = servers[index]["uri"], st["token"]
    # sources.conf is one line per source, fields percent-encoded: the helper
    # and the shell both parse it that way.
    q = urllib.parse.urlencode({"type": "plex", "name": name,
                                "server": server, "token": token})
    lines = []
    try:
        with open(CONF, encoding="utf-8", errors="replace") as fh:
            lines = [l for l in fh.read().splitlines()
                     if not l.startswith("plex|%s|" % name)]
    except OSError:
        pass
    os.makedirs(os.path.dirname(CONF), exist_ok=True)
    lines.append("plex|%s|%s" % (name, q))
    tmp = CONF + ".tmp"
    with open(tmp, "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")
    os.chmod(tmp, 0o600)
    os.replace(tmp, CONF)
    try:
        os.unlink(STATE)
    except OSError:
        pass
    print("plex_link: claimed %s at %s" % (name, server))
    return 0


def cancel():
    try:
        os.unlink(STATE)
    except OSError:
        pass
    print("plex_link: cancelled")
    return 0


def main():
    if len(sys.argv) < 2:
        print("usage: plex_link.py begin|claim|cancel")
        return 2
    cmd = sys.argv[1]
    if cmd == "begin":
        wait = int(sys.argv[2]) if len(sys.argv) > 2 else 300
        return begin(wait)
    if cmd == "claim":
        if len(sys.argv) < 4:
            print("usage: plex_link.py claim <index> <name>")
            return 2
        return claim(int(sys.argv[2]), sys.argv[3])
    if cmd == "cancel":
        return cancel()
    print("plex_link: unknown command %s" % cmd)
    return 2


if __name__ == "__main__":
    sys.exit(main())
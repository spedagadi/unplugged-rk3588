#!/bin/sh
# Ask the release channel whether a newer, SIGNED build exists.
#
# The channel is two static files served side by side:
#   release.json      {"version":…,"tarball":…,"sha256":…,"notes":…}
#   release.json.sig  detached Ed25519 signature (base64) over release.json
#
# Nothing here trusts the transport: the signature is checked against the
# public key shipped inside the image (/home/pi/shell/release_pub.pem) BEFORE an
# update is reported at all. An unsigned, tampered or keyless channel is an
# error, never "up to date".
#
# THE MANIFEST IS VERIFIED AS A FILE, NOT AS A STRING. Command substitution
# strips trailing newlines, so a signature over the served bytes never matched
# when the body was captured into a variable (measured: a valid channel was
# rejected). Both files are downloaded and verified in place.
#
# Prints the manifest shape plus "state" ("uptodate" | "available" | "error" |
# "unset") and "verified", so the shell and the page never have to guess.
# Network only, no writes to the card.
set -u
URL=${UNPLUGGED_UPDATE_URL:-}
if [ -z "$URL" ] && [ -f /etc/unplugged/update_url ]; then
    URL=$(tr -d '\n' < /etc/unplugged/update_url)
fi
# The trust anchor lives in the IMAGE, outside the app tree: an app update must
# never be able to replace the key that judges it.
PUB=${UNPLUGGED_RELEASE_PUB:-}
if [ -z "$PUB" ]; then
    if [ -f /etc/unplugged/release_pub.pem ]; then
        PUB=/etc/unplugged/release_pub.pem
    else
        PUB=/home/pi/shell/release_pub.pem
    fi
fi
VERFILE=${UNPLUGGED_VERSION_FILE:-/home/pi/shell/version.txt}
CUR=$(cat "$VERFILE" 2>/dev/null | tr -d '\n')
[ -n "$CUR" ] || CUR="0.0.0"

emit_unset() {
    echo '{"state":"unset","current":"'"$CUR"'"}'
}
emit_error() {
    echo '{"state":"error","current":"'"$CUR"'","error":"'"$1"'"}'
}

[ -n "$URL" ] || { emit_unset; exit 0; }
command -v openssl >/dev/null 2>&1 || { emit_error "openssl missing"; exit 0; }
[ -f "$PUB" ] || { emit_error "release signing key missing"; exit 0; }

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
wget -q -T 10 -O "$TMP/release.json" "$URL" 2>/dev/null
[ -s "$TMP/release.json" ] || { emit_error "channel unreachable"; exit 0; }
wget -q -T 10 -O "$TMP/release.json.sig" "$URL.sig" 2>/dev/null
[ -s "$TMP/release.json.sig" ] || { emit_error "unsigned channel"; exit 0; }

base64 -d "$TMP/release.json.sig" > "$TMP/release.sig" 2>/dev/null || {
    emit_error "bad signature encoding"; exit 0; }
if ! openssl pkeyutl -verify -pubin -inkey "$PUB" -rawin \
        -in "$TMP/release.json" -sigfile "$TMP/release.sig" >/dev/null 2>&1; then
    emit_error "release signature invalid"
    exit 0
fi

python3 - "$TMP/release.json" "$CUR" <<'PY'
import json, sys
path, cur = sys.argv[1], sys.argv[2]
try:
    m = json.load(open(path, encoding="utf-8"))
except Exception:
    print(json.dumps({"state": "error", "current": cur,
                      "error": "bad manifest"}))
    raise SystemExit(0)

def parts(v):
    out = []
    for p in str(v).replace("-", ".").split(".")[:4]:
        n = "".join(ch for ch in p if ch.isdigit())
        out.append(int(n) if n else 0)
    return out + [0] * (4 - len(out))

new = m.get("version", "")
sha = str(m.get("sha256", "")).lower()
# A signed manifest still has to describe a complete artifact: a valid
# signature over a manifest with no hash would wave through any download.
if not new or len(sha) != 64 or m.get("tarball", "") == "":
    print(json.dumps({"state": "error", "current": cur,
                      "error": "manifest incomplete"}))
    raise SystemExit(0)
state = "available" if parts(new) > parts(cur) else "uptodate"
print(json.dumps({
    "state": state,
    "current": cur,
    "verified": True,
    "version": new,
    "tarball": m.get("tarball", ""),
    "sha256": sha,
    "size": m.get("size", 0),
    "notes": m.get("notes", ""),
}))
PY
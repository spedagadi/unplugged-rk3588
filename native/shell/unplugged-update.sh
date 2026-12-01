#!/bin/sh
# unplugged-update — SIGNED application update, revert, and local bundle.
#
# Invoked as its own systemd unit (never a child of the shell it restarts).
# Modes come from /home/pi/.unplugged/run/update_request, one verb:
#
#   (none)                fetch the signed channel, install the newest version
#   revert                switch back to /opt/unplugged/app/previous
#   bundle <path.tgz>     install a signed bundle uploaded from the page
#
# The trust anchor is an Ed25519 public key shipped in the IMAGE at
# /etc/unplugged/release_pub.pem — outside the app tree, so no update can
# replace the key that judges it. The private key never exists on a board.
# BUNDLES ARE VERIFIED EXACTLY LIKE THE CHANNEL: an unsigned upload dies at the
# signature step, before anything touches /opt.
set -u

PUB=${UNPLUGGED_RELEASE_PUB:-/etc/unplugged/release_pub.pem}
APPROOT=/opt/unplugged/app
LINK_SHELL=/home/pi/shell
LINK_MODELS=/home/pi/models
REQ=/home/pi/.unplugged/run/update_request
PREVF=$APPROOT/previous
STAGE=/run/unplugged-update
STATUS=$STAGE/status

MODE=channel
BUNDLE=
if [ -f "$REQ" ]; then
    VERB=$(sed -n 1p "$REQ" 2>/dev/null | tr -d '\r')
    case "$VERB" in
        revert) MODE=revert ;;
        bundle)
            BUNDLE=$(sed -n 2p "$REQ" 2>/dev/null | tr -d '\r')
            MODE=bundle ;;
    esac
fi
rm -f "$REQ" 2>/dev/null || true

mkdir -p "$STAGE" || exit 1
chmod 755 "$STAGE"

status() {
    printf '%s\n' "$*" > "$STATUS"
    chmod 644 "$STATUS"
    logger -t unplugged-update "$*" 2>/dev/null || true
    echo "$*" >&2
}
fail() { status "failed: $*"; exit 1; }

# The board's answer must carry the version we just installed; anything else
# (no answer, wrong version, crash loop) is a failed update.
health() {
    want=$1
    i=0
    while [ $i -lt 40 ]; do
        sleep 1
        i=$((i + 1))
        APP=$(python3 - <<'PY' 2>/dev/null
import urllib.request, json
try:
    d = json.loads(urllib.request.urlopen("http://127.0.0.1:8080/state",
                                          timeout=2).read().decode())
    print((d.get("facts") or {}).get("app", ""))
except Exception:
    pass
PY
)
        [ "$APP" = "$want" ] && return 0
    done
    return 1
}

# Shared by install and revert: point the live names at a version directory.
switch_to() {
    dir=$1
    [ -x "$dir/shell/unplugged_shell" ] || return 1
    ln -s "$dir/shell" "$STAGE/shell.link" || return 1
    mv -Tf "$STAGE/shell.link" "$LINK_SHELL" || return 1
    if [ -d "$dir/models" ]; then
        ln -s "$dir/models" "$STAGE/models.link" || return 1
        mv -Tf "$STAGE/models.link" "$LINK_MODELS" || return 1
    fi
    return 0
}

version_of() { cat "$1/shell/version.txt" 2>/dev/null | tr -d '\n'; }

# --- REVERT: no signature needed. These bytes were already installed by a
# signed update; this selects between two local trees. -----------------------
if [ "$MODE" = revert ]; then
    status "reverting"
    [ -f "$PREVF" ] || fail "no previous version to revert to"
    PREVVER=$(tr -d '\n' < "$PREVF")
    PREVDIR="$APPROOT/$PREVVER"
    CURDIR=$(readlink -f "$LINK_SHELL")
    CURVER=$(version_of "$(dirname "$CURDIR")")
    [ -n "$CURVER" ] || CURVER=$(cat "$LINK_SHELL/version.txt" 2>/dev/null | tr -d '\n')
    [ -x "$PREVDIR/shell/unplugged_shell" ] || \
        fail "previous version $PREVVER is no longer on the card"
    switch_to "$PREVDIR" || fail "could not switch to $PREVVER"
    # The version we left becomes the new "previous", so the user can go back.
    printf '%s\n' "$CURVER" > "$PREVF"
    chmod 644 "$PREVF"
    status "reverted to $PREVVER, restarting"
    systemctl restart unplugged.service
    if health "$PREVVER"; then
        status "ok: reverted to $PREVVER"
        exit 0
    fi
    status "revert failed — restoring $CURVER"
    switch_to "$CURDIR" || true
    printf '%s\n' "$PREVVER" > "$PREVF"
    systemctl restart unplugged.service
    fail "revert failed — still on $CURVER"
fi

# --- CHANNEL / BUNDLE: obtain manifest + artifact into $STAGE --------------
URL=${1:-${UNPLUGGED_UPDATE_URL:-}}
if [ -z "$URL" ] && [ -f /etc/unplugged/update_url ]; then
    URL=$(tr -d '\n' < /etc/unplugged/update_url)
fi
[ -f "$PUB" ] || fail "release key missing at $PUB"
for t in wget openssl base64 tar sha256sum python3 systemctl readlink; do
    command -v "$t" >/dev/null 2>&1 || fail "missing tool: $t"
done

# release.sig is the DECODED signature: it must go too, or a bundle would be
# judged by the previous run's signature (measured: a valid bundle was refused
# as "release signature invalid").
rm -f "$STAGE"/release.json "$STAGE"/release.json.sig "$STAGE"/release.sig \
      "$STAGE"/app.tgz
if [ "$MODE" = bundle ]; then
    # The upload path is untrusted input: only a plain .tgz under the shell's
    # run directory is accepted, and only its SIGNED contents are used.
    case "$BUNDLE" in
        /home/pi/.unplugged/run/*.tgz) ;;
        *) fail "bundle path refused" ;;
    esac
    [ -f "$BUNDLE" ] || fail "bundle not found"
    status "unpacking bundle"
    rm -rf "$STAGE/bundle"
    mkdir -p "$STAGE/bundle"
    tar -xzf "$BUNDLE" -C "$STAGE/bundle" || fail "bundle is not an archive"
    [ -f "$STAGE/bundle/release.json" ] || fail "bundle has no manifest"
    [ -f "$STAGE/bundle/release.json.sig" ] || fail "bundle has no signature"
    cp -f "$STAGE/bundle/release.json" "$STAGE/release.json"
    cp -f "$STAGE/bundle/release.json.sig" "$STAGE/release.json.sig"
    ART=$(ls "$STAGE/bundle"/app-*.tgz 2>/dev/null | head -1)
    [ -n "$ART" ] || fail "bundle has no app-*.tgz"
    cp -f "$ART" "$STAGE/app.tgz"
else
    [ -n "$URL" ] || fail "no update channel configured"
    status "checking channel"
    wget -q -T 15 -O "$STAGE/release.json" "$URL" || fail "channel unreachable"
    wget -q -T 15 -O "$STAGE/release.json.sig" "$URL.sig" || fail "unsigned channel"
    base64 -d "$STAGE/release.json.sig" > "$STAGE/release.sig" 2>/dev/null \
        || fail "bad signature encoding"
fi

# Signature over the manifest bytes, with the IMAGE-side key. Decode the
# signature of THIS manifest, always.
base64 -d "$STAGE/release.json.sig" > "$STAGE/release.sig" 2>/dev/null \
    || fail "bad signature encoding"
openssl pkeyutl -verify -pubin -inkey "$PUB" -rawin \
    -in "$STAGE/release.json" -sigfile "$STAGE/release.sig" >/dev/null 2>&1 \
    || fail "release signature invalid"
status "signature ok"

python3 - "$STAGE/release.json" > "$STAGE/manifest.txt" <<'PY' || fail "bad manifest"
import json, sys
m = json.load(open(sys.argv[1], encoding="utf-8"))
v = str(m.get("version", ""))
t = str(m.get("tarball", ""))
s = str(m.get("sha256", "")).lower()
d = 1 if m.get("allow_downgrade") else 0
if not v or len(s) != 64:
    raise SystemExit(1)
for line in (v, t, s):
    if "\n" in line:
        raise SystemExit(1)
print(v); print(t); print(s); print(d)
PY
VERSION=$(sed -n 1p "$STAGE/manifest.txt")
SHA=$(sed -n 3p "$STAGE/manifest.txt")
ALLOWDOWN=$(sed -n 4p "$STAGE/manifest.txt")
CURVER=$(cat "$LINK_SHELL/version.txt" 2>/dev/null | tr -d '\n')
[ -n "$CURVER" ] || CURVER=0.0.0
python3 - "$CURVER" "$VERSION" "$ALLOWDOWN" <<'PY' || fail "no newer version"
import sys
def parts(v):
    out = []
    for p in str(v).replace("-", ".").split(".")[:4]:
        n = "".join(ch for ch in p if ch.isdigit())
        out.append(int(n) if n else 0)
    return out + [0] * (4 - len(out))
newer = parts(sys.argv[2]) > parts(sys.argv[1])
same = parts(sys.argv[2]) == parts(sys.argv[1])
ok = newer or (sys.argv[3] == "1" and not same)
raise SystemExit(0 if ok else 1)
PY

if [ "$MODE" = channel ]; then
    TARBALL=$(sed -n 2p "$STAGE/manifest.txt")
    status "downloading $VERSION"
    wget -q -T 60 -O "$STAGE/app.tgz" "$TARBALL" || fail "download failed"
fi
GOT=$(sha256sum "$STAGE/app.tgz" | cut -d' ' -f1)
[ "$GOT" = "$SHA" ] || fail "artifact hash mismatch"

rm -rf "$STAGE/root"
mkdir -p "$STAGE/root"
tar -xzf "$STAGE/app.tgz" -C "$STAGE/root" || fail "bad archive"
NEWBIN="$STAGE/root/shell/unplugged_shell"
[ -f "$NEWBIN" ] || fail "artifact has no shell/unplugged_shell"
[ "$(head -c 4 "$NEWBIN" | od -An -tx1 | tr -d ' \n')" = "7f454c46" ] \
    || fail "binary is not an ELF"
[ -d "$STAGE/root/shell/www" ] || fail "artifact has no shell/www"

DEST="$APPROOT/$VERSION"
CURDIR=$(readlink -f "$LINK_SHELL")
PREVOLD=$(cat "$PREVF" 2>/dev/null | tr -d '\n')
rm -rf "$DEST"
mkdir -p "$DEST"
cp -a "$STAGE/root/shell" "$DEST/shell" || fail "install failed"
[ -d "$STAGE/root/models" ] && cp -a "$STAGE/root/models" "$DEST/models"
printf '%s\n' "$VERSION" > "$DEST/shell/version.txt"
chown -R root:root "$DEST"
chmod -R a+rX "$DEST"
# The version being replaced, for the Revert action.
printf '%s\n' "$CURVER" > "$PREVF"
chmod 644 "$PREVF"

switch_to "$DEST" || fail "switch failed"
status "installed $VERSION, restarting"
systemctl restart unplugged.service
if health "$VERSION"; then
    status "ok: $VERSION"
    # Keep exactly the running version and THE VERSION IT REPLACED — that is
    # what the previous marker now points at. Keeping PREVOLD (the marker's
    # value before this install) deleted the tree Revert was about to need
    # (measured: "previous version 1.0.1 is no longer on the card").
    for d in "$APPROOT"/*/; do
        [ -d "$d" ] || continue
        name=$(basename "$d")
        [ "$name" = "$VERSION" ] && continue
        [ "$name" = "$CURVER" ] && continue
        rm -rf "$d"
    done
    exit 0
fi

status "health gate failed — rolling back"
switch_to "$CURDIR" || true
printf '%s\n' "$PREVOLD" > "$PREVF" 2>/dev/null || rm -f "$PREVF"
systemctl restart unplugged.service
fail "rolled back to $CURVER"
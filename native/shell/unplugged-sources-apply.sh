#!/bin/sh
# Apply the page's network sources: mount the shares that are listed, unmount
# the ones that are not, and tell the library.
#
#   unplugged-sources-apply        (run by unplugged-sources.service, as root)
#
# The list is ~/.unplugged/sources.conf, one share per line, written by the
# shell (owned by pi, 0600):
#
#   name|server|share|user|password|domain|ro
#
# Fields may not contain '|' or newlines (the shell refuses those when it
# writes the line). Mounts land at /mnt/<name>, read-only by default, with the
# credentials file in /run and never on the SD card.
set -u
CONF=/home/pi/.unplugged/sources.conf
LOG=/var/log/unplugged-sources.log
RUN=/home/pi/.unplugged/run
CRED=/run/unplugged-smb
mkdir -p "$CRED"
# THE RUN DIRECTORY BELONGS TO pi, AND THIS SERVICE RUNS AS ROOT — BEFORE the
# shell starts. Creating it here left it root-owned on a fresh image, and then
# nothing the shell or the Wi-Fi helper writes could be created: no join
# feedback, no live library reload, no scan marker. Create it if it is missing,
# and hand it to the user that owns everything else in ~/.unplugged.
mkdir -p "$RUN"
chown 1000:1000 "$RUN" 2>/dev/null || true
chmod 755 "$RUN" 2>/dev/null || true
LOG_MAX=262144
if [ -f "$LOG" ] && [ "$(wc -c <"$LOG" 2>/dev/null || echo 0)" -gt "$LOG_MAX" ]; then
    tail -c 65536 "$LOG" > "$LOG.tmp" 2>/dev/null && mv "$LOG.tmp" "$LOG"
fi
: >>"$LOG" 2>/dev/null || true
say() { echo "$(date -u +%FT%TZ) $*" >>"$LOG" 2>/dev/null; }

say "apply: reading $CONF"
WANT=$(mktemp)
# WHAT HAPPENED TO EACH SOURCE, for the page: name<TAB>ok|fail<TAB>reason.
# The mount helper used to report only to this root-owned log, so the Device
# page could say "not mounted" and nothing else — a wrong password and a dead
# server looked identical. Written atomically at the end.
STATUS=$(mktemp)
trap 'rm -f "$WANT" "$STATUS"' EXIT
note() { printf '%s\t%s\t%s\n' "$1" "$2" "$3" >>"$STATUS"; }
# Decode the typed lines into a tab-separated table:
#   type  name  server  share  user  pass  domain  ro  export  token
# The manifest the page uses to draw the form (www/source_types.json) names the
# fields; adding an integration means a branch below plus a manifest entry.
python3 - "$CONF" > "$WANT" <<'PY'
import sys, urllib.parse
try:
    lines = open(sys.argv[1], encoding="utf-8", errors="replace")
except OSError:
    lines = []
for line in lines:
    parts = line.rstrip("\n").split("|", 2)
    if len(parts) < 3:
        continue
    t, name, q = parts
    d = {k: v[0] for k, v in urllib.parse.parse_qs(q, keep_blank_values=True).items()}
    print("\t".join([t, name, d.get("server", ""), d.get("share", ""),
                     d.get("user", ""), d.get("pass", ""), d.get("domain", ""),
                     d.get("ro", "1"), d.get("export", ""), d.get("token", "")]))
PY

# --- unmount anything under /mnt that is no longer wanted -----------------
for mp in /mnt/*; do
    [ -d "$mp" ] || continue
    findmnt -rn -T "$mp" -o TARGET >/dev/null 2>&1 || continue
    [ "$(findmnt -rn -T "$mp" -o TARGET 2>/dev/null)" = "$mp" ] || continue
    case "$(findmnt -rn -T "$mp" -o FSTYPE 2>/dev/null)" in
        cifs|smb3|nfs|nfs4) ;;
        *) continue ;;
    esac
    name=${mp#/mnt/}
    if ! cut -f2 "$WANT" | grep -qx "$name"; then
        umount "$mp" 2>/dev/null && say "unmounted $mp"
        rmdir "$mp" 2>/dev/null || true
    fi
done

# --- mount what is wanted -------------------------------------------------
while IFS="$(printf '\t')" read -r type name server share user pass domain \
                                          ro export token; do
    [ -n "${type:-}" ] && [ -n "${name:-}" ] || continue
    mp="/mnt/$name"
    mkdir -p "$mp" || { say "cannot create $mp"; note "$name" fail "cannot create $mp"; continue; }
    if [ "$(findmnt -rn -T "$mp" -o TARGET 2>/dev/null)" = "$mp" ]; then
        say "$mp already mounted"
        note "$name" ok "mounted at $mp"
        continue
    fi
    case "$type" in
        smb)
            if [ -z "${server:-}" ] || [ -z "${share:-}" ]; then
                say "smb: $name has no server/share"
                note "$name" fail "server and share are required"
                rmdir "$mp" 2>/dev/null || true
                continue
            fi
            # No user means "guest". An empty credentials file is not the same
            # thing: mount.cifs rejects it with EINVAL (error 22), which reads
            # as a broken share rather than a missing login.
            # NO timeo=: this kernel's cifs rejects it with EINVAL (error 22),
            # which reads as a broken server rather than a bad option. `soft`
            # is what keeps a dead share from hanging the scanner.
            if [ -z "${user:-}" ]; then
                base_opts="guest,iocharset=utf8,uid=1000,gid=1000,soft"
            else
                cred="$CRED/$name.cred"
                {
                    echo "username=$user"
                    echo "password=$pass"
                    [ -n "${domain:-}" ] && echo "domain=$domain"
                } > "$cred"
                chmod 600 "$cred"
                base_opts="credentials=$cred,iocharset=utf8,uid=1000,gid=1000,soft"
            fi
            [ "${ro:-1}" = "1" ] && base_opts="ro,$base_opts"
            smb_err=""
            smb_ok=0
            for vers in "" "vers=3.0" "vers=2.1"; do
                opts="$base_opts"
                [ -n "$vers" ] && opts="$vers,$opts"
                if smb_err=$(mount -t cifs "//$server/$share" "$mp" \
                                 -o "$opts" 2>&1); then
                    smb_ok=1
                    break
                fi
            done
            if [ "$smb_ok" = "1" ]; then
                say "mounted //$server/$share at $mp"
                note "$name" ok "mounted //$server/$share"
            else
                say "FAILED //$server/$share -> $mp: $smb_err"
                # mount.cifs says exactly what is wrong (permission denied,
                # host unreachable, bad option). The page shows this line.
                note "$name" fail "$(echo "$smb_err" | tr '\n' ' ' | cut -c1-180)"
                rmdir "$mp" 2>/dev/null || true
            fi
            ;;
        nfs)
            if [ -z "${server:-}" ] || [ -z "${export:-}" ]; then
                say "nfs: $name has no server/export"
                note "$name" fail "server and export are required"
                rmdir "$mp" 2>/dev/null || true
                continue
            fi
            if ! command -v mount.nfs >/dev/null 2>&1; then
                say "nfs: client tools not installed (nfs-common)"
                note "$name" fail "the NFS client is not installed on this board"
                rmdir "$mp" 2>/dev/null || true
                continue
            fi
            # soft + a short timeout: a vanished NAS must fail, not hang the
            # scanner in D state. v3 wants nolock (no rpc.statd on this box).
            nfs_err=""
            nfs_ok=0
            for opts in "ro,soft,timeo=100,retrans=2,vers=4.1" \
                        "ro,soft,timeo=100,retrans=2,vers=4.0" \
                        "ro,soft,timeo=100,retrans=2,nolock,vers=3"; do
                if nfs_err=$(mount -t nfs "$server:$export" "$mp" -o "$opts" 2>&1); then
                    nfs_ok=1
                    say "mounted $server:$export at $mp ($opts)"
                    break
                fi
            done
            if [ "$nfs_ok" = "1" ]; then
                note "$name" ok "mounted $server:$export"
            else
                say "FAILED $server:$export -> $mp: $nfs_err"
                note "$name" fail "$(echo "$nfs_err" | tr '\n' ' ' | cut -c1-180)"
                rmdir "$mp" 2>/dev/null || true
            fi
            ;;
        plex)
            # DIRECT PLAY: no mount, no transcode. plex_sync.py writes one row
            # per movie (path "plex:<name>:<part key>") and the shell turns that
            # row into an HTTP URL at play time. Run as pi: it owns the
            # database and the library rows.
            if [ -z "${server:-}" ] || [ -z "${token:-}" ]; then
                say "plex: $name has no server/token"
                note "$name" fail "server and token are required"
                rmdir "$mp" 2>/dev/null || true
                continue
            fi
            rmdir "$mp" 2>/dev/null || true
            sync_out=$(runuser -u pi -- python3 /home/pi/shell/plex_sync.py \
                           "$name" 2>&1)
            sync_rc=$?
            say "plex sync $name rc=$sync_rc: $(echo "$sync_out" | tr '\n' ' ')"
            if [ "$sync_rc" -eq 0 ]; then
                note "$name" ok "$(echo "$sync_out" | tail -1)"
            else
                note "$name" fail "$(echo "$sync_out" | tail -1 | cut -c1-180)"
            fi
            ;;
        *)
            say "type '$type' is not implemented by this helper yet"
            note "$name" fail "source type '$type' is not implemented"
            rmdir "$mp" 2>/dev/null || true
            ;;
    esac
done < "$WANT"

# Publish the per-source result for the page (read by /sources). 0644 because
# this runs as root and the shell reads it as pi; the file holds no secrets.
install -m 644 "$STATUS" "$RUN/sources.status" 2>/dev/null ||
    cp "$STATUS" "$RUN/sources.status" 2>/dev/null || true

# --- make the mounted shares library roots, and scan ----------------------
# As pi: the database and the scan belong to that user.
runuser -u pi -- python3 - "$CONF" <<'PY' >>"$LOG" 2>&1
import os, sqlite3, sys, time
conf = sys.argv[1]
db_path = "/home/pi/.unplugged_mpv/library.db"
os.makedirs(os.path.dirname(db_path), exist_ok=True)
db = sqlite3.connect(db_path)
db.execute("CREATE TABLE IF NOT EXISTS roots (path TEXT PRIMARY KEY, added REAL NOT NULL)")
added = 0
plex_names = set()
if os.path.exists(conf):
    for line in open(conf, encoding="utf-8", errors="replace"):
        parts = line.rstrip("\n").split("|", 2)
        if len(parts) < 2 or not parts[1]:
            continue
        if parts[0] == "plex":
            plex_names.add(parts[1])       # not a mountpoint: no root row
            continue
        root = "/mnt/" + parts[1]
        if os.path.ismount(root):
            db.execute("INSERT OR IGNORE INTO roots(path, added) VALUES(?,?)",
                       (root, time.time()))
            added += 1
# A REMOVED PLEX SOURCE TAKES ITS ROWS WITH IT. There is no mount to notice:
# without this the grid keeps 25 cards that can never play.
if db.execute("SELECT 1 FROM sqlite_master WHERE type='table' AND name='items'").fetchone():
    for (p,) in db.execute("SELECT path FROM items WHERE path LIKE 'plex:%'").fetchall():
        bits = p.split(":", 2)
        if len(bits) < 3 or bits[1] not in plex_names:
            db.execute("DELETE FROM items WHERE path=?", (p,))
db.commit()
print("roots: %d mounted shares registered, %d plex source(s) kept"
      % (added, len(plex_names)))
PY

if [ -x /home/pi/shell/rescan_library.sh ]; then
    setsid runuser -u pi -- /home/pi/shell/rescan_library.sh >>"$LOG" 2>&1 &
fi

# TELL A RUNNING LIBRARY SCREEN. The shell reloads when it sees this marker.
# The scan writes it too, but a skipped scan (one root unmounted) or a
# Plex-only change would otherwise never tell the screen that the database
# moved. Harmless when nothing changed: the reload is a re-open, not a scan.
: > "$RUN/rescan.done" 2>/dev/null || true
say "apply: done"
exit 0
#!/bin/sh
# Refresh the media index, then hand the new rows their artwork.
#
# The indexer is the 2.1.0 Library.scan(): it walks every root stored in the
# database, collapses a disc folder into ONE title (the largest stream inside
# BDMV/STREAM is the feature) and upserts the rows. Anything already watched
# keeps its position: scan() only touches path/title/size/mtime.
DB=${LIBRARY_DB:-$HOME/.unplugged_mpv/library.db}
SRC=${LIBRARY_SRC:-}
if [ -z "$SRC" ]; then
    for d in /home/pi/shell /home/pi/unplugged-cm3588/src /opt/unplugged/src; do
        if [ -f "$d/unplugged_mpv/media/library.py" ]; then SRC="$d"; break; fi
    done
fi
if [ -z "$SRC" ]; then
    echo "rescan: indexer not found (set LIBRARY_SRC)"
    exit 1
fi

# ONE SCAN AT A TIME. Two triggers ask for an index — the mount unit (so a drive
# plugged while HDMI input is on still gets indexed) and the shell's marker
# watcher (so a visible library reloads live). The loser exits quietly; the
# winner writes rescan.done and the screen reloads from that.
if command -v flock >/dev/null 2>&1; then
    exec 9>/tmp/unplugged-rescan.lock 2>/dev/null || true
    flock -n 9 || { echo "rescan: another scan is already running"; exit 0; }
fi

# PLAYBACK OWNS THE CARD. The scan writes the library DB (and the backfill it
# starts writes artwork), so it must not run while the player or the VP is up:
# the SD is the one device the playback path cannot wait on. Ask the control
# surface for the mode; if it does not answer the shell is down and there is
# nothing to protect (the boot scan runs before it, which is the normal case).
#
# THE BOOT SCAN IS NEVER GATED (SH_BOOTSCAN=1): the shell runs it synchronously
# before it takes the display, and at that moment /state still carries the
# persisted mode — gating it deadlocks the shell against its own scan and leaves
# the console cursor on screen instead of the dashboard. Boot has no playback.
busy_playing() {
    python3 - <<'PY' 2>/dev/null
import json, urllib.request
try:
    with urllib.request.urlopen("http://127.0.0.1:8080/state", timeout=2) as r:
        facts = json.loads(r.read()).get("facts") or {}
    print(1 if str(facts.get("mode", "")).lower() in ("player", "vp") else 0)
except Exception:
    print(0)
PY
}
if [ "${SH_BOOTSCAN:-0}" != "1" ]; then
    while [ "$(busy_playing)" = "1" ]; do sleep 30; done
fi

mkdir -p "$(dirname "$DB")" 2>/dev/null

# A MISSING DATABASE IS THE FIRST-RUN CASE, NOT AN ERROR. The image ships no
# library on purpose (first boot scans the drive); the indexer creates the
# schema and discovers the removable roots itself. Refusing here — "no database
# at …" — meant the first scan could never run, so no drive was ever indexed:
# three flash cycles, an empty grid, and nothing to persist across a reboot.
if [ -f "$DB" ]; then
    DB_FRESH=0
else
    DB_FRESH=1
fi

# NEVER SCAN WITH A MEDIA ROOT MISSING. The indexer prunes rows whose files are
# not visible, so scanning after an unplugged drive deletes the whole library —
# and its playback positions with it (measured: 285 titles became 5). A root
# under /media must actually be a mountpoint before a scan is allowed. On a
# fresh database there are no roots yet, so there is nothing to protect.
if [ "$DB_FRESH" = "0" ]; then
    python3 - "$DB" <<'PY' || { echo "rescan: a media root is not mounted — scan skipped"; exit 0; }
import os, sqlite3, sys
db = sqlite3.connect(sys.argv[1])
for (root,) in db.execute("SELECT path FROM roots").fetchall():
    # Network roots (/mnt/...) behave like removable ones: the directory
    # exists while the share is down, so only a real mount may be scanned.
    if root.startswith(("/media/", "/mnt/")) and not os.path.ismount(root):
        # ...BUT A ROOT WITH NO TITLES IS VESTIGIAL, not a missing drive: it is
        # left behind by a wipe or by a scan that saw a volume briefly. It must
        # not block every future scan, and it must not make the shell warn
        # about a source that holds nothing.
        n = db.execute("SELECT COUNT(1) FROM items WHERE path LIKE ?",
                       (root + "/%",)).fetchone()[0]
        if n == 0:
            db.execute("DELETE FROM roots WHERE path=?", (root,))
            print("rescan: dropping empty root %s" % root)
            continue
        print("rescan: %s is not mounted" % root)
        db.commit()
        sys.exit(1)
db.commit()
PY
fi

# A copy of the database before every scan: pruning is the one destructive thing
# an index can do, and one file is cheap insurance.
cp "$DB" "$DB.prev" 2>/dev/null || true

RUN=$HOME/.unplugged/run
mkdir -p "$RUN" 2>/dev/null
rm -f "$RUN/rescan.done" 2>/dev/null

LIBRARY_SRC="$SRC" LIBRARY_DB="$DB" python3 - <<'PY'
import os, sys
sys.path.insert(0, os.environ["LIBRARY_SRC"])
try:
    from unplugged_mpv.media.library import Library
except Exception as e:
    print("rescan: cannot import indexer: %s" % e)
    raise SystemExit(1)
try:
    print("rescan: %d titles" % Library(os.environ["LIBRARY_DB"]).scan())
except Exception as e:
    print("rescan failed: %s" % e)
    raise SystemExit(1)
PY
rc=$?
# The completion is signalled by a FILE, not by the database's mtime: the scan
# writes through sqlite's WAL, so library.db itself often does not change.
[ $rc -eq 0 ] && : > "$RUN/rescan.done" 2>/dev/null

# Posters for whatever the scan added. Detached on purpose: a frame grab
# decodes a 4K stream, and that must not delay the library coming up. The
# cache is the queue, so an interrupted backfill simply continues next boot.
# NICE: without an OMDb key the fallback is a batch of 4K frame grabs; running
# at the lowest priority keeps the live UI and playback responsive.
ART="$(dirname "$0")/art_backfill.py"
if [ -f "$ART" ]; then
    # A scan is an explicit "try again": drop the negative cache so titles
    # OMDb had not added yet (or a transient failure) are retried now, not
    # after the 24 h TTL. Costs one lookup per missing title per scan.
    find "$HOME/.unplugged_mpv/art" -maxdepth 1 -name '*.miss' \
        -delete 2>/dev/null || true
    LIBRARY_SRC="$SRC" LIBRARY_DB="$DB" \
        setsid nice -n 19 python3 "$ART" > /tmp/art_backfill.log 2>&1 < /dev/null &
fi
exit $rc
#!/bin/sh
# WIPE THE LIBRARY. Everything the database knows about titles, their progress
# and their roots goes; every network source is removed and unmounted.
#
#   library_wipe.sh        (run by the shell as pi, after the page has made the
#                           user type the confirmation phrase)
#
# Deliberately NOT touched: the artwork cache (~/.unplugged_mpv/art) and the
# OMDb metadata sidecars. They are caches, not the library: re-adding the same
# share reuses the posters and ratings instead of paying for them again.
#
# The library is left EMPTY. No scan runs here, so a drive that is plugged in
# does not reappear: the next boot (or "Index now") is what indexes it again.
set -u
HOME=${HOME:-/home/pi}
DB="$HOME/.unplugged_mpv/library.db"
CONF="$HOME/.unplugged/sources.conf"
RUN="$HOME/.unplugged/run"
mkdir -p "$RUN"

echo "$(date -u +%FT%TZ) wipe: requested" >> "$RUN/wipe.log" 2>/dev/null || true

# 1. No sources at all. Written atomically: the shell and the mount helper both
#    read this file, and neither may see it half-written.
: > "$CONF.tmp"
chmod 600 "$CONF.tmp"
mv "$CONF.tmp" "$CONF"

# 2. The rows, through sqlite while the shell holds the database open: deleting
#    the FILE under a live connection is how you get a corrupt library, not an
#    empty one.
python3 - "$DB" <<'PY' >> "$RUN/wipe.log" 2>&1
import os, sqlite3, sys
db_path = sys.argv[1]
if not os.path.exists(db_path):
    print("wipe: no database at %s" % db_path)
    raise SystemExit(0)
db = sqlite3.connect(db_path)
for table in ("items", "roots"):
    try:
        db.execute("DELETE FROM %s" % table)
        print("wipe: %s emptied" % table)
    except sqlite3.Error as e:
        print("wipe: %s: %s" % (table, e))
# The next scan re-reads every title with the current parser.
try:
    db.execute("DELETE FROM meta WHERE key='title_algo'")
except sqlite3.Error:
    pass
db.commit()
db.close()
PY

# 3. State that names titles.
rm -f "$HOME/.unplugged_mpv/hidden.txt" "$HOME/.unplugged_mpv/library.db.prev"

# 4. NO SCAN, NO REMOUNT. The wipe is meant to leave the library EMPTY, even
#    with a drive plugged in: a rescan here would rediscover every removable
#    root and repopulate the grid within seconds, which is exactly what a
#    plain wipe must not do. Network shares are unmounted by the mount unit the
#    next time it runs (boot, or a source change) - they cannot come back into
#    the grid by themselves because the roots table is empty and only
#    sources.conf can register a /mnt root.
#
# 5. Tell a running library screen to reload from the emptied database, so the
#    panel goes blank now rather than at the next interaction. The shell
#    watches this marker and re-opens the database.
: > "$RUN/rescan.done" 2>/dev/null || true

echo "$(date -u +%FT%TZ) wipe: done — library left empty" >> "$RUN/wipe.log" 2>/dev/null || true
exit 0
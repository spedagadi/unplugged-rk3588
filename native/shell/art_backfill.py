#!/usr/bin/env python3
"""Give newly indexed titles their artwork.

The index (Library.scan) only writes rows. Posters come from artwork.fetch:
cache -> art beside the media -> OMDb -> a frame grab. A title added since the
last run has none of those, so it showed the generated gradient while every
older title had a poster.

Runs DETACHED after the boot scan, because a frame grab decodes a 4K stream and
a batch of those must never hold up the library. Bounded per run by a TIME
budget (not a title count): with an OMDb key most titles are a quick network
round trip, so one boot can fill the grid; without one the frame grabs are
slow, and the budget keeps the box responsive. Whatever is left is picked up
next boot (the cache is the queue).
"""
import fcntl
import hashlib
import os
import re
import sys
import time

# ONE BACKFILL AT A TIME, LIKE THE SCAN. Two triggers start this worker — the
# scan script (boot and hotplug) and the shell itself after the boot scan — and
# the two can interleave. Without the lock the same title was fetched twice and
# two ffmpeg frame grabs competed for the drive. ART_WAIT lets a second caller
# WAIT for the first to finish instead of giving up: if the first was killed
# with its caller's unit (the mount helper path), the waiter takes over instead
# of leaving the grid posterless until the next boot.
_lock_fd = os.open("/tmp/unplugged-art.lock", os.O_RDWR | os.O_CREAT, 0o666)
_deadline = time.monotonic() + float(os.environ.get("ART_WAIT", "0"))
while True:
    try:
        fcntl.flock(_lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        break
    except OSError:
        if time.monotonic() >= _deadline:
            print("art: another backfill is running; leaving it to finish")
            raise SystemExit(0)
        time.sleep(2)

# PLAYBACK OWNS THE CARD. While the player or the VP is up, the backfill must
# not write the library DB or the artwork cache: the SD is the one device the
# playback path cannot afford to wait on (the status files were moved to tmpfs
# for the same reason). The shell publishes its mode at /state; if the request
# fails the shell is down and there is nothing to protect.
def _busy_playing():
    try:
        import json
        import urllib.request
        with urllib.request.urlopen("http://127.0.0.1:8080/state",
                                    timeout=2) as r:
            facts = json.loads(r.read()).get("facts") or {}
        return str(facts.get("mode", "")).lower() in ("player", "vp")
    except Exception:
        return False


def wait_idle():
    # Returns the seconds spent waiting, so the callers can keep their WORK
    # budget honest instead of burning it while a film is on.
    waited = 0.0
    while _busy_playing():
        time.sleep(30.0)
        waited += 30.0
    return waited

SRC = os.environ.get("LIBRARY_SRC", "/home/pi/unplugged-cm3588/src")
DB = os.environ.get("LIBRARY_DB",
                    os.path.expanduser("~/.unplugged_mpv/library.db"))
LIMIT = int(os.environ.get("ART_BACKFILL_LIMIT", "500"))
# Wall-clock budget for one detached run. Frame grabs serialise, so without a
# key this is what stops a 300-title library from decoding 4K for an hour.
SECONDS = int(os.environ.get("ART_BACKFILL_SECONDS", "420"))
# The library title carries the year ("Con Air (1997)"). OMDb is searched BY
# TITLE, so the year has to come out of the string first — otherwise the
# lookup misses and the .miss marker then blocks every later attempt.
YEAR_TAIL = re.compile(r"\s*\((\d{4})\)\s*$")
# "Show Name S01E02 …" -> "Show Name". Matches Catalog::parse_episode's SxxExx
# detection in the shell; the two must stay in step.
EPISODE = re.compile(r"^(.*?)\s*[.\-_ ]*[Ss]\d{1,2}[Ee]\d{1,3}\b")

sys.path.insert(0, SRC)
try:
    from unplugged_mpv.media import artwork
except Exception as e:                      # the indexer is not installed
    print("art: cannot import artwork: %s" % e)
    raise SystemExit(1)

import sqlite3

CACHE = artwork.CACHE
print("art: cache %s" % CACHE)

db = sqlite3.connect(DB)
rows = db.execute("SELECT path, title, year FROM items").fetchall()

# WAIT FOR THE CLOCK. This job is launched at boot, and on a freshly flashed
# card it ran before systemd-timesyncd had stepped the clock: every HTTPS
# request failed with "certificate is not yet valid" and the whole run was
# recorded as no-art, which is why a new card came up with an empty grid. The
# check is a real TLS handshake, because that is the thing that has to work.
def clock_ready(timeout=180):
    import socket, ssl, datetime
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        try:
            ctx = ssl.create_default_context()
            with socket.create_connection(("www.omdbapi.com", 443), 10) as s:
                with ctx.wrap_socket(s, server_hostname="www.omdbapi.com"):
                    pass
            return True
        except Exception as e:
            print("art: waiting for a valid clock/TLS (%s)" % e)
            time.sleep(15)
    print("art: no TLS after %ds — leaving the grid as it is" % timeout)
    return False

if not clock_ready(int(os.environ.get("ART_CLOCK_WAIT", "180"))):
    raise SystemExit(0)

done = skipped = failed = 0
started = time.monotonic()

# SERIES POSTERS FIRST. Every show, season and episode card asks for the
# "series:<name>" key (Catalog::show_art_key). The per-episode pass below never
# creates it — it only has real media paths — so a fresh card showed a gradient
# (or, once a frame grab existed, the episode's own screen grab) where the
# series poster belongs. One OMDb lookup per show fixes every episode row.
shows = {}
for path, title, year in rows:
    m = EPISODE.match(title or "")
    if not m:
        continue
    name = m.group(1).strip(" .-_")
    if name and name not in shows:
        shows[name] = year

for show, year in shows.items():
    if done >= LIMIT:
        break
    if time.monotonic() - started >= SECONDS:
        print("art: time budget reached (%ds)" % SECONDS)
        break
    skey = "series:" + show.lower()
    h = hashlib.sha1(skey.encode("utf-8")).hexdigest()
    jpg = CACHE / (h + ".jpg")
    png = CACHE / (h + ".png")
    placeholder = (CACHE / (h + ".frame")).is_file()
    if (jpg.is_file() or png.is_file()) and not placeholder:
        skipped += 1
        continue
    try:
        started += wait_idle()
        got, _ = artwork.fetch(skey, show, 0, None)
    except Exception as e:
        if "CERTIFICATE" in str(e).upper() or "SSL" in str(e).upper():
            print("art: TLS/clock failure, stopping so it is retried later: %s" % e)
            break
        failed += 1
        print("art: series %s -> error %s" % (show, e))
        continue
    if got:
        done += 1
        print("art: series %s -> %s" % (show, os.path.basename(str(got))))
    else:
        failed += 1
        print("art: series %s -> nothing (placeholder kept)" % show)

for path, title, year in rows:
    if done >= LIMIT:
        break
    if time.monotonic() - started >= SECONDS:
        print("art: time budget reached (%ds)" % SECONDS)
        break
    key = hashlib.sha1(path.encode("utf-8")).hexdigest()
    # A cached FRAME GRAB is not artwork: it is the no-key fallback and must be
    # retried now that a key may exist. Skipping every existing .jpg meant a
    # title fetched while offline stayed a landscape frame FOREVER.
    jpg = CACHE / (key + ".jpg")
    png = CACHE / (key + ".png")
    placeholder = (CACHE / (key + ".frame")).is_file()
    if (jpg.is_file() or png.is_file()) and not placeholder:
        skipped += 1
        continue
    m = YEAR_TAIL.search(title or "")
    clean = YEAR_TAIL.sub("", title or "").strip() or title
    yr = year or (int(m.group(1)) if m else 0)
    # The .miss retry policy lives in artwork.fetch (MISS_TTL, and a frame grab
    # is always retried). Skipping every miss here made a single bad lookup —
    # or a title OMDb had not added yet — permanent.
    try:
        started += wait_idle()
        got, _ = artwork.fetch(path, clean, yr, None)
    except Exception as e:
        # A CLOCK/TLS failure is not "this title has no poster": counting it as
        # one is what made the empty grid permanent. Stop the run instead and
        # let the next boot try with a working clock.
        if "CERTIFICATE" in str(e).upper() or "SSL" in str(e).upper():
            print("art: TLS/clock failure, stopping so it is retried later: %s" % e)
            break
        failed += 1
        print("art: %s -> error %s" % (title, e))
        continue
    if got:
        done += 1
        print("art: %s -> %s" % (title, os.path.basename(str(got))))
    else:
        failed += 1
        print("art: %s -> nothing (placeholder kept)" % title)

# --- METADATA: rating / genre / plot --------------------------------------
# THE OMDb KEY IS PAID. One request per MOVIE and per SHOW — never per
# episode — and only while a field is actually missing: a row that already
# has a value is never fetched again, and a value that arrived by any other
# route is never overwritten (the UPDATE is per-field COALESCE). The response
# is cached by artwork.meta(), so a title picked up on one boot costs nothing
# on the next; the poster pass writes the same cache, so a title needing both
# artwork and metadata is still one request.
META_LIMIT = int(os.environ.get("META_BACKFILL_LIMIT", "150"))
META_SECONDS = int(os.environ.get("META_BACKFILL_SECONDS", "300"))

for ddl in ("ALTER TABLE items ADD COLUMN genre TEXT",
            "ALTER TABLE items ADD COLUMN plot TEXT"):
    try:
        db.execute(ddl)
    except sqlite3.OperationalError:
        pass                                   # already there
db.commit()


def _missing(*vals):
    return any(not v for v in vals)


meta_rows = db.execute(
    "SELECT path, title, year, COALESCE(imdb,''), COALESCE(genre,''), "
    "COALESCE(plot,'') FROM items").fetchall()
meta_movies = []          # (path, title, year)
meta_shows = {}           # name -> {"paths": [...], "year": y, "needs": bool}
for path, title, year, imdb, genre, plot in meta_rows:
    m = EPISODE.match(title or "")
    if m:
        name = m.group(1).strip(" .-_")
        if not name:
            continue
        g = meta_shows.setdefault(name, {"paths": [], "year": year,
                                         "needs": False})
        g["paths"].append(path)
        if _missing(imdb, genre, plot):
            g["needs"] = True
    elif _missing(imdb, genre, plot):
        meta_movies.append((path, title, year))


def _apply_meta(paths, info):
    clean = {}
    for k in ("rating", "genre", "plot"):
        v = (info.get(k) or "").strip()
        clean[k] = "" if v == "N/A" else v
    if not any(clean.values()):
        return 0
    changed = 0
    for p in paths:
        row = db.execute(
            "SELECT COALESCE(imdb,''), COALESCE(genre,''), COALESCE(plot,'') "
            "FROM items WHERE path=?", (p,)).fetchone()
        if not row:
            continue
        db.execute("UPDATE items SET imdb=?, genre=?, plot=? WHERE path=?",
                   (row[0] or clean["rating"], row[1] or clean["genre"],
                    row[2] or clean["plot"], p))
        changed += 1
    db.commit()
    return changed


meta_updates = meta_calls = 0
meta_started = time.monotonic()


def meta_budget_done():
    return (meta_updates >= META_LIMIT or
            time.monotonic() - meta_started >= META_SECONDS)


def _meta_lookup(label, title, year):
    global meta_calls, meta_started
    meta_started += wait_idle()      # a film pauses the WORK budget, not the run
    try:
        paid = not artwork.has_meta(title, year)     # a cache hit costs nothing
        info = artwork.meta(title, year)
    except Exception as e:
        if "CERTIFICATE" in str(e).upper() or "SSL" in str(e).upper():
            print("meta: TLS/clock failure, stopping so it retries later: %s" % e)
            return None
        print("meta: %s -> error %s" % (label, e))
        return {}
    if paid:
        meta_calls += 1
    return info


for path, title, year in meta_movies:
    if meta_budget_done():
        print("meta: budget reached (%ds / %d titles)" % (META_SECONDS, META_LIMIT))
        break
    clean = YEAR_TAIL.sub("", title or "").strip() or title
    info = _meta_lookup(title, clean, year)
    if info is None:
        break
    if _apply_meta([path], info):
        meta_updates += 1
        print("meta: %s -> %s | %s" % (title, (info.get("genre") or "—")[:48],
                                       info.get("rating") or "—"))

for show, g in meta_shows.items():
    if not g["needs"]:
        continue
    if meta_budget_done():
        print("meta: budget reached (%ds / %d titles)" % (META_SECONDS, META_LIMIT))
        break
    info = _meta_lookup("series " + show, show, g["year"])
    if info is None:
        break
    if _apply_meta(g["paths"], info):
        meta_updates += 1
        print("meta: series %s -> %s | %s" % (show,
                                              (info.get("genre") or "—")[:48],
                                              info.get("rating") or "—"))

print("meta: %d titles updated, %d OMDb requests spent"
      % (meta_updates, meta_calls))

print("art: fetched %d, skipped %d, no-art %d" % (done, skipped, failed))
#!/usr/bin/env python3
"""Sync a Plex server's movie libraries into the Unplugged library database.

DIRECT PLAY ONLY. Nothing is transcoded and nothing is mounted: each Plex item
becomes one row whose path is

    plex:<source name>:<Plex part key, without its leading slash>

which is the database key (progress, resume, watched state) and never contains
the token. The shell resolves that row to

    http://<server>/<part key>?download=1   +   X-Plex-Token: <token>

at play time (plex_resolve in unplugged_shell.cpp). Verified on the reference
NAS: the part URL answers 206 with Content-Range, so seeking is a normal range
request.

Movies only for now. Plex episodes need a season/episode model the library
schema does not have yet; they are counted and reported, not imported.

Run as pi (the database owner). One source name on the command line, or no
argument to sync every plex source in ~/.unplugged/sources.conf.

Exit codes: 0 = every source synced, 2 = a source failed (the helper reports
its message on the page), 3 = nothing to do.
"""

import json
import os
import sqlite3
import sys
import time
import urllib.parse
import urllib.request

CONF = os.path.expanduser("~/.unplugged/sources.conf")
DB = os.environ.get("LIBRARY_DB") or os.path.expanduser(
    "~/.unplugged_mpv/library.db")
TIMEOUT = 15


def read_sources():
    """[(name, server, token)] from the sources.conf lines, in file order."""
    out = []
    try:
        fh = open(CONF, encoding="utf-8", errors="replace")
    except OSError:
        return out
    with fh:
        for line in fh:
            parts = line.rstrip("\n").split("|", 2)
            if len(parts) < 3 or parts[0] != "plex":
                continue
            d = {k: v[0] for k, v in urllib.parse.parse_qs(
                parts[2], keep_blank_values=True).items()}
            server, token = d.get("server", ""), d.get("token", "")
            if parts[1] and server and token:
                out.append((parts[1], server, token))
    return out


def section_json(server, token, path):
    url = "http://%s%s" % (server, path)
    sep = "&" if "?" in url else "?"
    url += sep + "X-Plex-Token=" + urllib.parse.quote(token)
    req = urllib.request.Request(url, headers={"Accept": "application/json"})
    with urllib.request.urlopen(req, timeout=TIMEOUT) as r:
        return json.loads(r.read().decode("utf-8", "replace"))


def container(doc):
    return (doc or {}).get("MediaContainer") or {}


def sync_source(db, name, server, token):
    """-> (movies, skipped_sections). Raises on a network/API failure."""
    sections = container(section_json(server, token, "/library/sections"))
    dirs = sections.get("Directory") or []
    if not dirs:
        raise RuntimeError("the server listed no libraries")
    seen = set()
    movies = skipped = 0
    for sec in dirs:
        if sec.get("type") != "movie":
            skipped += 1          # shows need a season/episode model
            continue
        items = container(section_json(
            server, token, "/library/sections/%s/all" % sec.get("key")))
        for v in (items.get("Metadata") or []):
            media = (v.get("Media") or [{}])[0] or {}
            part = (media.get("Part") or [{}])[0] or {}
            key = (part.get("key") or "").lstrip("/")
            title = (v.get("title") or "").strip()
            if not key or not title:
                continue
            year = int(v.get("year") or 0)
            shown = "%s (%d)" % (title, year) if year else title
            path = "plex:%s:%s" % (name, key)
            db.execute(
                "INSERT INTO items(path,title,year,size,mtime,added) "
                "VALUES(?,?,?,?,?,?) ON CONFLICT(path) DO UPDATE SET "
                "title=excluded.title, year=excluded.year, "
                "size=excluded.size, mtime=excluded.mtime",
                (path, shown, year, int(part.get("size") or 0),
                 float(v.get("updatedAt") or 0), time.time()))
            seen.add(path)
            movies += 1
    # Prune only AFTER a complete listing: a server that went away mid-sync
    # must not look like "every title was deleted".
    for (p,) in db.execute(
            "SELECT path FROM items WHERE path LIKE ?", ("plex:%s:%%" % name,)):
        if p not in seen:
            db.execute("DELETE FROM items WHERE path=?", (p,))
    db.commit()
    return movies, skipped


def prune_orphans(db, names):
    """Rows whose Plex source no longer exists in sources.conf.

    A source can be removed, or re-claimed under the name Plex itself supplies:
    either way its rows point at a source that is not configured, so they can
    never play and must not sit in the grid. Cheap, and it runs on every sync.
    """
    gone = 0
    for (p,) in db.execute("SELECT path FROM items WHERE path LIKE 'plex:%'").fetchall():
        bits = p.split(":", 2)
        if len(bits) < 3 or bits[1] not in names:
            db.execute("DELETE FROM items WHERE path=?", (p,))
            gone += 1
    if gone:
        db.commit()
        print("plex: dropped %d rows of a source that is no longer configured"
              % gone)
    return gone


def main():
    want = sys.argv[1] if len(sys.argv) > 1 else ""
    sources = [s for s in read_sources() if not want or s[0] == want]
    if not sources:
        print("plex: no plex source configured" + (
            " for '%s'" % want if want else ""))
        return 3
    try:
        db = sqlite3.connect(DB)
    except sqlite3.Error as e:
        print("plex: cannot open %s: %s" % (DB, e))
        return 2
    rc = 0
    for name, server, token in sources:
        try:
            movies, skipped = sync_source(db, name, server, token)
            extra = " (%d non-movie sections skipped)" % skipped if skipped else ""
            print("plex %s: %d movies%s" % (name, movies, extra))
        except Exception as e:                      # noqa: BLE001 - reported
            print("plex %s: FAILED %s" % (name, e))
            rc = 2
    prune_orphans(db, {s[0] for s in read_sources()})
    db.close()
    return rc


if __name__ == "__main__":
    sys.exit(main())
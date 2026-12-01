"""Media library store and indexer (SQLite), modelled on the 2.1.0 library.

Schema kept deliberately close to native_ui.cpp:4158-4430 so the Windows library
database can be understood side by side:

    roots(path)                     folders the user added
    items(path, title, size, mtime, duration, pos, watched, added, last_played)
    meta(key, value)                schema version and small counters

"watched" is derived exactly as the Windows app does (PosIsWatched): the
position is within the last 30 s of the file, or past 90 % with at least 5 min
watched.
"""

from __future__ import annotations

import os
import re
import sqlite3
import time
from pathlib import Path

VIDEO_EXTENSIONS = {
    ".mkv", ".mp4", ".m4v", ".mov", ".avi", ".wmv", ".flv", ".webm",
    ".ts", ".m2ts", ".mts", ".mpg", ".mpeg", ".m2v", ".vob", ".iso",
    ".bdmv", ".ogm", ".ogv", ".3gp", ".rm", ".rmvb", ".divx", ".xvid",
    ".hevc", ".h264", ".h265",
}

SCHEMA = """
CREATE TABLE IF NOT EXISTS meta  (key TEXT PRIMARY KEY, value TEXT);
CREATE TABLE IF NOT EXISTS roots (path TEXT PRIMARY KEY, added REAL NOT NULL);
CREATE TABLE IF NOT EXISTS items (
    path        TEXT PRIMARY KEY,
    title       TEXT NOT NULL,
    size        INTEGER NOT NULL DEFAULT 0,
    mtime       REAL NOT NULL DEFAULT 0,
    duration    REAL NOT NULL DEFAULT 0,
    pos         REAL NOT NULL DEFAULT 0,
    watched     INTEGER NOT NULL DEFAULT 0,
    added       REAL NOT NULL DEFAULT 0,
    last_played REAL NOT NULL DEFAULT 0,
    imdb        TEXT,
    year        INTEGER
);
CREATE INDEX IF NOT EXISTS items_played ON items(last_played DESC);
"""

TITLE_ALGO = "5"

WATCHED_TAIL_SECONDS = 30.0
WATCHED_FRACTION = 0.90
WATCHED_MIN_SECONDS = 300.0


def pos_is_watched(pos: float, duration: float) -> bool:
    if duration <= 0:
        return False
    if duration - pos <= WATCHED_TAIL_SECONDS:
        return True
    return pos >= duration * WATCHED_FRACTION and pos >= WATCHED_MIN_SECONDS


_RELEASE_TAGS = {
    "2160p", "1080p", "720p", "480p", "uhd", "bluray", "blu-ray", "bdrip", "brrip",
    "webrip", "web-dl", "webdl", "remux", "complete", "proper", "repack", "hevc",
    "x265", "x264", "h264", "avc", "hdr", "hdr10", "dv", "dovi", "atmos", "truehd",
    "dts", "dts-hd", "ma", "ac3", "aac", "multi", "mult", "jpn", "usa", "fra", "ger",
}
_YEAR = re.compile(r"^(19|20)\d{2}$")
_YEAR_MAX = 2030        # "Blade Runner 2049": 2049 is a title word, not a year
_YEAR_MIN = 1900
_EPISODE_TOKEN = re.compile(r"^S\d{1,2}E\d{1,3}$", re.IGNORECASE)


def clean_title(stem: str) -> str:
    title = stem.replace(".", " ").replace("_", " ")
    while "  " in title:
        title = title.replace("  ", " ")
    return title.strip()


def release_parts(name: str) -> tuple[str, int | None]:
    """("Title", 2024) from a release or folder name.

    Episode releases put the year BEFORE the episode marker
    (Show.2022.S03E01.Title.2160p), so stopping at the year dropped "S03E01"
    and the show looked like a movie. The marker is preserved when present.
    """
    normalised = re.sub(r"[()\[\]{}]", ".", name.strip())
    tokens = [t for t in re.split(r"[. _]+", normalised) if t]

    words: list[str] = []
    year = None
    index = 0
    while index < len(tokens):
        token = tokens[index]
        if _YEAR.match(token) and _YEAR_MIN <= int(token) <= _YEAR_MAX:
            year = int(token)
            index += 1
            break
        if _YEAR.match(token):
            # A year-shaped word that cannot be a release year (2049) is part
            # of the title.
            words.append(token)
            index += 1
            continue
        if token.lower() in _RELEASE_TAGS:
            break
        words.append(token)
        index += 1

    # Look for an episode marker after the year and keep its episode title.
    episode_at = next((i for i in range(index, len(tokens))
                       if _EPISODE_TOKEN.match(tokens[i])), None)
    if episode_at is not None:
        words.append(tokens[episode_at])
        for token in tokens[episode_at + 1:]:
            if token.lower() in _RELEASE_TAGS:
                break
            words.append(token)

    title = " ".join(words).strip(" -[]()") or clean_title(name)
    return title, year


def release_title(name: str) -> str:
    """Turn a release folder name into "Title (Year)".

    2.1.0 does this with name_parse.py; this covers the shapes on a real drive
    (Title.2024.2160p.UHD.BLU-RAY-GROUP) without pretending to be exhaustive.
    """
    normalised = re.sub(r"[()\[\]{}]", ".", name.strip())
    title, year = release_parts(name)
    return "%s (%s)" % (title, year) if year else title


def group_key(path: Path) -> str:
    """Collapse a disc structure to the folder that represents the movie."""
    parts = path.parts
    for marker in ("BDMV", "VIDEO_TS", "CERTIFICATE"):
        if marker in parts:
            index = parts.index(marker)
            return str(Path(*parts[:index]))
    return str(path)


def ts_sync_ok(path: Path, sample: int = 1 << 20) -> bool:
    """Does this stream still carry MPEG-TS sync bytes?

    A decrypted UHD backup keeps its AACS/ directory but the .m2ts files are
    plain TS (0x47 at offset 4 of every 192-byte packet, or offset 0 of 188).
    A genuinely encrypted stream does not. Indexing an encrypted disc produced
    a title that bounced straight back to Home because libbluray refused the
    AACS metadata; those titles are no longer indexed at all.
    """
    try:
        with open(path, "rb") as fh:
            buf = fh.read(sample)
    except OSError:
        return False
    if len(buf) < 4096:
        return False
    for stride, off in ((192, 4), (188, 0)):
        hits = sum(1 for i in range(off, len(buf) - 1, stride)
                   if buf[i] == 0x47)
        if hits > 10:
            return True
    return False


def display_title(key: str, path: Path) -> str:
    # Same parsing for a disc folder and a plain file: stop at the year, or at
    # the first release tag ("Andor S02E01 One Year Later REPACK 2160p ..."
    # becomes "Andor S02E01 One Year Later").
    name = Path(key).name if key != str(path) else path.stem
    return release_title(name)


class Library:
    def __init__(self, path: Path):
        path = Path(path)
        path.parent.mkdir(parents=True, exist_ok=True)
        self.path = path
        self.conn = sqlite3.connect(str(path))
        self.conn.row_factory = sqlite3.Row
        self.conn.execute("PRAGMA journal_mode=WAL")
        self.conn.executescript(SCHEMA)
        # Migration for databases created before these columns existed.
        # genre/plot: OMDb metadata, filled ONLY where empty (the key is paid);
        # nullable on purpose — "no data" must stay distinguishable from "".
        columns = {row["name"] for row in self.conn.execute("PRAGMA table_info(items)")}
        for name, decl in (("imdb", "TEXT"), ("year", "INTEGER"),
                           ("genre", "TEXT"), ("plot", "TEXT")):
            if name not in columns:
                self.conn.execute("ALTER TABLE items ADD COLUMN %s %s" % (name, decl))
        self.conn.commit()

    # ------------------------------------------------------------------ roots
    def roots(self):
        return [row["path"] for row in self.conn.execute("SELECT path FROM roots ORDER BY added")]

    def add_root(self, path: str) -> bool:
        path = str(Path(path).resolve())
        exists = self.conn.execute("SELECT 1 FROM roots WHERE path=?", (path,)).fetchone()
        if exists:
            return False
        self.conn.execute("INSERT INTO roots(path, added) VALUES(?,?)", (path, time.time()))
        self.conn.commit()
        return True

    def remove_root(self, path: str) -> None:
        self.conn.execute("DELETE FROM roots WHERE path=?", (str(Path(path).resolve()),))
        self.conn.commit()

    # ------------------------------------------------------------------ scan
    def add_removable_roots(self) -> list[str]:
        """Adopt drives mounted under /media/$USER or /run/media/$USER.

        A plugged-in drive is then indexed by pressing Rescan, without making
        the user pick the mount point in a dialog.
        """
        added = []
        user = Path.home().name
        for base in (Path("/media") / user, Path("/run/media") / user):
            if not base.is_dir():
                continue
            for entry in sorted(base.iterdir()):
                if entry.is_dir() and self.add_root(str(entry)):
                    added.append(str(entry))
        return added

    def scan(self) -> int:
        """Walk every root and upsert one row per TITLE (disc folders collapse).

        A UHD rip is a folder with BDMV/STREAM/00000.m2ts, 00001.m2ts, ... —
        indexing those as separate titles produced 1838 rows called "00000" on
        a real drive. Files inside one disc folder are grouped and the largest
        stream (the main feature) is what plays.
        """
        self.add_removable_roots()
        # Re-title everything when the parser changes. The check lives in
        # scan(), not __init__: whichever connection loaded first used to bump
        # the version, so the actual scan saw "already current" and skipped
        # every unchanged file.
        row = self.conn.execute("SELECT value FROM meta WHERE key='title_algo'").fetchone()
        retitle = row is None or row["value"] != TITLE_ALGO
        best = {}  # group key -> (path, size, mtime)
        members = {}  # group key -> [paths]
        for root in self.roots():
            base = Path(root)
            if not base.is_dir():
                continue
            for path in base.rglob("*"):
                if not path.is_file() or path.suffix.lower() not in VIDEO_EXTENSIONS:
                    continue
                try:
                    stat = path.stat()
                except OSError:
                    continue
                key = group_key(path)
                members.setdefault(key, []).append(str(path))
                current = best.get(key)
                if current is None or stat.st_size > current[1]:
                    best[key] = (str(path), stat.st_size, stat.st_mtime)

        added = 0
        for key, (path, size, mtime) in best.items():
            # HIDE ENCRYPTED DISCS. A disc folder that still carries AACS/ is
            # only playable when its streams were decrypted (the usual
            # "COMPLETE" backup keeps the metadata). If the TS sync is gone the
            # disc is encrypted: libbluray cannot open it, and offering the
            # title only throws the user back to Home. Delete any row so the
            # grid never shows it.
            if (key != str(path) and (Path(key) / "AACS").is_dir()
                    and not ts_sync_ok(Path(path))):
                print("library: skipping encrypted disc %s" % key)
                self.conn.execute("DELETE FROM items WHERE path=?", (path,))
                continue
            row = self.conn.execute(
                "SELECT mtime, year, title FROM items WHERE path=?", (path,)).fetchone()
            # Also re-index when the year is still missing (databases created
            # before the column existed would otherwise never fill it).
            if (not retitle and row and abs(row["mtime"] - mtime) < 1
                    and row["year"] is not None):
                continue
            name = Path(key).name if key != str(path) else Path(path).stem
            plain, year = release_parts(name)
            shown = "%s (%s)" % (plain, year) if year else plain
            if row and row["title"] != shown:
                # The title changed (parser fix): cached art was fetched for
                # the old title and may be the wrong film — drop it.
                try:
                    from .artwork import forget
                    forget(path)
                except Exception:
                    pass
            self.conn.execute(
                "INSERT INTO items(path,title,year,size,mtime,added) VALUES(?,?,?,?,?,?) "
                "ON CONFLICT(path) DO UPDATE SET title=excluded.title,"
                "year=excluded.year, size=excluded.size, mtime=excluded.mtime",
                (path, shown, year, size, mtime, time.time()))
            added += 1

        # Drop rows for streams that are now covered by a group, and rows whose
        # file has disappeared. Progress rows for a detached drive are kept: the
        # path is still under a root that may simply be unmounted.
        keep = {value[0] for value in best.values()}
        # Only prune under roots that are actually present. A removable drive
        # or a network share that is merely unmounted must not look like "every
        # file was deleted": that wiped the whole library (and its progress) on
        # reboot. For /media and /mnt, "present" means MOUNTED — the empty
        # mountpoint directory is not evidence that the content still exists.
        def _root_live(root: str) -> bool:
            if root.startswith(("/media/", "/mnt/")):
                return os.path.ismount(root)
            return Path(root).is_dir()

        live_roots = [root for root in self.roots() if _root_live(root)]
        # A ROOT WITH NO TITLES AND NO MOUNT IS VESTIGIAL. It is left behind by
        # a scan that ran while a removable volume was briefly visible, or by a
        # wipe that emptied the rows: keeping it makes the shell warn about a
        # source that has nothing in the library.
        for root in self.roots():
            if _root_live(root):
                continue
            n = self.conn.execute(
                "SELECT COUNT(1) FROM items WHERE path LIKE ?",
                (root + "/%",)).fetchone()[0]
            if n == 0:
                self.conn.execute("DELETE FROM roots WHERE path=?", (root,))
                print("library: dropping empty root %s" % root)
        for row in self.conn.execute("SELECT path FROM items").fetchall():
            existing = row["path"]
            if existing in keep:
                continue
            under_live_root = any(existing.startswith(root) for root in live_roots)
            if under_live_root and not Path(existing).exists():
                self.conn.execute("DELETE FROM items WHERE path=?", (existing,))
        self.conn.commit()
        if retitle:
            self.conn.execute(
                "INSERT INTO meta(key,value) VALUES('title_algo',?) "
                "ON CONFLICT(key) DO UPDATE SET value=excluded.value", (TITLE_ALGO,))
            self.conn.commit()
        return added

    def set_rating(self, path: str, rating) -> None:
        if rating:
            self.conn.execute("UPDATE items SET imdb=? WHERE path=?", (str(rating), path))
            self.conn.commit()

    def items_for_artwork(self):
        """Everything, in the order the library shows it.

        NEW (never played, newest first) is the first thing on screen, so it
        must be fetched first; ordering by last_played put it last and left the
        visible cards as coloured boxes while the queue drained.
        """
        # Movies first: OMDb can answer for them, while episodes need a
        # series/season/episode lookup (TV grouping, not built yet) and would
        # otherwise spend the whole sweep failing. GLOB detects "S01E02".
        return self.conn.execute(
            "SELECT * FROM items "
            "ORDER BY (title GLOB '*S[0-9]E[0-9]*') ASC, "
            "(last_played > 0) ASC, added DESC").fetchall()

    def ensure(self, path: str) -> None:
        """Make sure a file opened outside the roots still has a row."""
        key = str(Path(path))
        if self.conn.execute("SELECT 1 FROM items WHERE path=?", (key,)).fetchone():
            return
        try:
            stat = Path(path).stat()
            size, mtime = stat.st_size, stat.st_mtime
        except OSError:
            size, mtime = 0, 0
        self.conn.execute(
            "INSERT INTO items(path,title,size,mtime,added) VALUES(?,?,?,?,?)",
            (key, clean_title(Path(path).stem), size, mtime, time.time()))
        self.conn.commit()

    # ----------------------------------------------------------------- state
    def record_progress(self, path: str, pos: float, duration: float) -> None:
        watched = 1 if pos_is_watched(pos, duration) else 0
        self.conn.execute(
            "UPDATE items SET pos=?, duration=?, watched=?, last_played=? WHERE path=?",
            (max(0.0, pos), max(0.0, duration), watched, time.time(), str(path)))
        self.conn.commit()

    def mark_watched(self, path: str) -> None:
        row = self.conn.execute("SELECT duration FROM items WHERE path=?", (str(path),)).fetchone()
        duration = row["duration"] if row else 0.0
        self.conn.execute(
            "UPDATE items SET pos=?, watched=1, last_played=? WHERE path=?",
            (duration, time.time(), str(path)))
        self.conn.commit()

    def resume_position(self, path: str) -> float:
        row = self.conn.execute("SELECT pos, watched FROM items WHERE path=?", (str(path),)).fetchone()
        if not row or row["watched"]:
            return 0.0
        return float(row["pos"] or 0.0)

    # -------------------------------------------------------------- sections
    def _limited(self, sql: str, params=(), limit=None):
        # A LIMIT here is applied BEFORE the UI filters Movies vs TV Shows, so
        # a 60-row window of mostly episodes left 12 movies on screen. The
        # caller now gets every row and slices after filtering.
        if limit:
            return self.conn.execute(sql + " LIMIT ?", (*params, limit)).fetchall()
        return self.conn.execute(sql, params).fetchall()

    def continue_items(self, limit=None):
        return self._limited(
            "SELECT * FROM items WHERE watched=0 AND pos>5 AND duration>0 "
            "ORDER BY last_played DESC", (), limit)

    def new_items(self, limit=None):
        # Alphabetical, as the 2.1.0 library does
        # ("ORDER BY title COLLATE NOCASE, year", native_ui.cpp:5871).
        # Ordering by "added" here was scan order and looked random.
        return self._limited(
            "SELECT * FROM items WHERE watched=0 AND last_played=0 "
            "ORDER BY title COLLATE NOCASE, year, mtime DESC", (), limit)

    def watched_items(self, limit=None):
        return self._limited(
            "SELECT * FROM items WHERE watched=1 ORDER BY last_played DESC", (), limit)

    def all_items(self):
        return self.conn.execute("SELECT * FROM items ORDER BY title COLLATE NOCASE").fetchall()

    def close(self):
        self.conn.close()
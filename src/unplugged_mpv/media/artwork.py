"""Poster artwork for the media library.

Resolution order for each title:
  1. an image already in the cache
  2. artwork shipped beside the media (poster.jpg, folder.jpg, cover.jpg, ...)
  3. OMDb poster (needs a key; also supplies the IMDb rating)
  4. a frame grabbed with the SDK ffmpeg, as a last resort

Everything is cached under ~/.unplugged_mpv/art/<sha1>.jpg, so the network is
touched once per title. The OMDb key is read from ~/.unplugged_mpv/omdb.key or
$OMDB_API_KEY and is never compiled into the source.
"""

from __future__ import annotations

import hashlib
import json
import logging
import os
import re
import subprocess
import threading
import time
import urllib.parse
import urllib.request
from pathlib import Path

log = logging.getLogger(__name__)

CACHE = Path.home() / ".unplugged_mpv" / "art"
FFMPEG = os.environ.get("UNPLUGGED_FFMPEG", "/opt/unplugged-sdk/arm64/bin/ffmpeg")
FFPROBE = os.environ.get("UNPLUGGED_FFPROBE", "/opt/unplugged-sdk/arm64/bin/ffprobe")

LOCAL_NAMES = (
    "poster.jpg", "poster.png", "folder.jpg", "folder.png", "cover.jpg",
    "cover.png", "fanart.jpg", "movie.jpg", "thumb.jpg",
)
TIMEOUT = 12
# A failed lookup is a DELAY, not a verdict. OMDb adds titles over time (Bad
# Apples 2025 went from a miss to a poster); retry a recorded miss after a day.
MISS_TTL = 24 * 3600
WIKI_UA = {"User-Agent": "unplugged/0.1 (media library)"}
_EPISODE = re.compile(r"\bS\d{1,2}E\d{1,3}\b", re.IGNORECASE)
# Scene releases tag the country because two shows share a name ("Euphoria
# US", "The Office US", "Shameless UK"). OMDb and Wikipedia know the show by
# its plain title, so the tag comes off the LOOKUP only — never off the cache
# key, which the shell derives from the folder name and must keep matching.
_REGION_TAIL = re.compile(r"\s+(?:US|UK|AU|CA)$")


def lookup_title(title: str) -> str:
    return _REGION_TAIL.sub("", title or "").strip() or title
# Frame grabs decode a 4K stream: serialise them so the library stays usable.
_GRAB_LOCK = threading.Lock()


def forget(media_path: str) -> None:
    """Drop cached art for a title whose metadata changed."""
    key = key_for(str(media_path))
    for suffix in (".jpg", ".frame", ".miss"):
        try:
            (CACHE / (key + suffix)).unlink(missing_ok=True)
        except OSError:
            pass


def key_for(path: str) -> str:
    return hashlib.sha1(path.encode("utf-8")).hexdigest()


def cached(path: str) -> Path | None:
    target = CACHE / (key_for(path) + ".jpg")
    return target if target.is_file() and target.stat().st_size > 0 else None


def is_placeholder(path: Path) -> bool:
    """True when this cached image is a frame grab, not real artwork."""
    return marker(path).is_file()


def needs_upgrade(media_path: str) -> bool:
    hit = cached(media_path)
    return hit is not None and is_placeholder(hit)


def omdb_key() -> str:
    key = os.environ.get("OMDB_API_KEY", "")
    if key:
        return key
    file = Path.home() / ".unplugged_mpv" / "omdb.key"
    if file.is_file():
        k = file.read_text(encoding="utf-8").strip()
        if k:
            return k
    # Compiled-in masked key (tools/gen_omdb_key.py), the Windows renderer's
    # rule: the product ships no plaintext key FILE. A user-supplied file
    # above still wins, so the key can be replaced without a rebuild.
    try:
        from . import omdb_key_generated as generated
        return generated.key()
    except Exception:
        return ""


def _local_poster(media: Path) -> Path | None:
    """Look beside the file, then in the disc/title folder and one level up."""
    directories = [media.parent]
    if media.parent.name in ("STREAM", "BDMV", "VIDEO_TS"):
        directories += [media.parent.parent, media.parent.parent.parent]
    else:
        directories += [media.parent.parent]
    for folder in directories:
        for name in LOCAL_NAMES:
            candidate = folder / name
            if candidate.is_file():
                return candidate
        stem_poster = folder / (media.stem + "-poster.jpg")
        if stem_poster.is_file():
            return stem_poster
    return None


def _probe_duration(media: Path) -> float:
    try:
        out = subprocess.run(
            [FFPROBE, "-v", "error", "-show_entries", "format=duration",
             "-of", "default=nw=1:nk=1", str(media)],
            capture_output=True, text=True, timeout=25)
        return float(out.stdout.strip() or 0)
    except Exception:
        return 0.0


def _frame_grab(media: Path, target: Path) -> bool:
    duration = _probe_duration(media)
    points = [duration * 0.15] if duration > 30 else []
    points += [5.0, 0.0]
    for point in points:
        try:
            result = subprocess.run(
                [FFMPEG, "-v", "error", "-ss", "%.2f" % point, "-i", str(media),
                 "-frames:v", "1", "-vf", "scale=400:-2", "-q:v", "3", "-y", str(target)],
                capture_output=True, timeout=60)
            if result.returncode == 0 and target.is_file() and target.stat().st_size > 0:
                return True
        except Exception:
            continue
    return False


def _copy_local(source: Path, target: Path) -> bool:
    try:
        target.write_bytes(source.read_bytes())
        return target.stat().st_size > 0
    except OSError:
        return False


def _omdb(title: str, year, key: str):
    params = {"apikey": key, "t": title}
    if year:
        params["y"] = str(year)
    url = "https://www.omdbapi.com/?" + urllib.parse.urlencode(params)
    with urllib.request.urlopen(url, timeout=TIMEOUT) as response:
        data = json.loads(response.read().decode("utf-8", "replace"))
    if data.get("Response") != "True":
        return None
    return data


# --- metadata: rating / genre / plot --------------------------------------
# THE KEY IS PAID: one OMDb request per title, EVER. The response is cached
# beside the posters, and fetch() writes the same sidecar when it performs the
# lookup — so a title that needs both artwork and metadata costs ONE request.
# meta() never calls the network when the sidecar exists, and callers must not
# ask for a field they already have.
def _meta_path(title: str, year) -> Path:
    raw = "%s|%s" % (lookup_title(title or "").lower(), year or "")
    return CACHE / (hashlib.sha1(raw.encode("utf-8")).hexdigest() + ".meta.json")


def _write_meta(data, path: Path) -> None:
    try:
        path.write_text(json.dumps({
            "rating": data.get("imdbRating") or "",
            "genre": data.get("Genre") or "",
            "plot": data.get("Plot") or "",
            "year": data.get("Year") or "",
        }), encoding="utf-8")
    except OSError:
        pass


def has_meta(title: str, year) -> bool:
    return _meta_path(title, year).is_file()


def meta(title: str, year) -> dict:
    """Rating / genre / plot for one title, cache-first.

    Returns {} when OMDb does not know the title. Call from a worker: it does
    network IO on a miss and nothing at all on a hit.
    """
    CACHE.mkdir(parents=True, exist_ok=True)
    path = _meta_path(title, year)
    if path.is_file():
        try:
            return json.loads(path.read_text(encoding="utf-8"))
        except Exception:
            pass
    key = omdb_key()
    if not key:
        return {}
    for attempt_title, attempt_year in (
            (lookup_title(title), year), (title, year),
            (lookup_title(title), None)):
        data = _omdb(attempt_title, attempt_year, key)
        if data:
            _write_meta(data, path)
            return {"rating": data.get("imdbRating") or "",
                    "genre": data.get("Genre") or "",
                    "plot": data.get("Plot") or ""}
    return {}


def _download(url: str, target: Path) -> bool:
    try:
        request = urllib.request.Request(url, headers={"User-Agent": "unplugged/2.1"})
        with urllib.request.urlopen(request, timeout=TIMEOUT) as response:
            payload = response.read()
        if len(payload) < 1024:
            return False
        target.write_bytes(payload)
        return True
    except Exception:
        return False


def _image_size(path: Path):
    """Width/height from a JPEG or PNG header (the poster check)."""
    try:
        d = path.read_bytes()[:65536]
    except OSError:
        return 0, 0
    if d[:8] == b"\x89PNG\r\n\x1a\n":
        return int.from_bytes(d[16:20], "big"), int.from_bytes(d[20:24], "big")
    i = 2
    while i < len(d) - 9:
        if d[i] != 0xFF:
            i += 1
            continue
        marker = d[i + 1]
        length = (d[i + 2] << 8) | d[i + 3]
        if marker in (0xC0, 0xC1, 0xC2):
            return ((d[i + 7] << 8) | d[i + 8], (d[i + 5] << 8) | d[i + 6])
        i += 2 + length
    return 0, 0


def _wiki_poster(title: str, year, target: Path) -> bool:
    """Wikipedia's page image, for titles OMDb does not carry.

    The Windows renderer has always had this fallback (its wiki_<title> art);
    the CM3588 pipeline only had OMDb, so a 2025 streaming title that OMDb
    missed fell through to a landscape frame grab. Accept the image only when
    it is portrait: the poster cell cover-crops, and a landscape still reads as
    a mistake.
    """
    names = []
    if year:
        names += ["%s (%s film)" % (title, year), "%s (%s)" % (title, year)]
    names += ["%s (film)" % title, title]
    for name in names:
        url = ("https://en.wikipedia.org/api/rest_v1/page/summary/" +
               urllib.parse.quote(name.replace(" ", "_")))
        try:
            req = urllib.request.Request(url, headers=WIKI_UA)
            with urllib.request.urlopen(req, timeout=TIMEOUT) as response:
                data = json.loads(response.read().decode("utf-8", "replace"))
        except Exception:
            continue
        if data.get("type") != "standard":
            continue
        img = ((data.get("originalimage") or {}).get("source") or
               (data.get("thumbnail") or {}).get("source"))
        if not img:
            continue
        if not _download(img, target):
            continue
        w, h = _image_size(target)
        if w >= 200 and h >= w * 1.15:
            return True
        try:
            target.unlink()
        except OSError:
            pass
    return False


def fetch(media_path: str, title: str, year, rating: str | None):
    """Resolve artwork for one title.

    Returns (cache_path, imdb_rating) or (None, rating) if nothing was found.
    Call from a worker thread: it does file IO and network.
    """
    CACHE.mkdir(parents=True, exist_ok=True)
    existing = cached(media_path)
    if existing and not is_placeholder(existing):
        return existing, rating
    # A failed lookup is a DELAY, not a verdict: retry after MISS_TTL. A frame
    # grab always retries — it is the no-key fallback, not artwork.
    miss = CACHE / (key_for(media_path) + ".miss")
    if (miss.is_file() and not (existing and is_placeholder(existing))
            and time.time() - miss.stat().st_mtime < MISS_TTL):
        return existing, rating

    media = Path(media_path)
    target = CACHE / (key_for(media_path) + ".jpg")

    local = _local_poster(media)
    if local and _copy_local(local, target):
        return target, rating

    # Episodes: no OMDb lookup (needs series+season+episode) and NO frame grab —
# decoding 4K streams for 208 episodes in parallel drove the load average to
# 18 on an 8-core board and starved the UI. They keep the generated
# placeholder until the TV grouping work supplies series artwork.
    if _EPISODE.search(title or ""):
        return cached(media_path), rating

    key = omdb_key()
    query = lookup_title(title)
    if key:
        # OMDb's year is frequently off by one (American Sniper is 2015 there,
        # not 2014), so a year-qualified miss must retry WITHOUT the year
        # before giving up. The year-in-title case ("Wonder Woman 1984") is
        # tried last.
        attempts = [(query, year)]
        if query != title:
            attempts += [(title, year)]
        if year:
            attempts += [(query, None), ("%s %s" % (query, year), None)]
        data = None
        for attempt_title, attempt_year in attempts:
            data = _omdb(attempt_title, attempt_year, key)
            if data:
                break
        if data:
            # THE SAME REQUEST ALSO FILLS THE METADATA SIDECAR. Without this a
            # title needing poster AND rating would be paid for twice.
            _write_meta(data, _meta_path(title, year))
            poster = data.get("Poster", "")
            if poster and poster != "N/A" and _download(poster, target):
                marker(target).unlink(missing_ok=True)
                miss.unlink(missing_ok=True)
                return target, data.get("imdbRating")
            # No poster, but the rating is still worth keeping. Do NOT return:
            # Wikipedia may still have the artwork.
            rating = data.get("imdbRating") or rating
            miss.write_text("1", encoding="utf-8")

    # WIKIPEDIA FALLBACK — the Windows renderer's wiki art, absent here until
    # now. OMDb simply has no record of some 2025 streaming titles (Beware
    # Boiuna), and a landscape frame grab is not a poster.
    if _wiki_poster(query, year, target) or (query != title and
                                             _wiki_poster(title, year, target)):
        marker(target).unlink(missing_ok=True)
        miss.unlink(missing_ok=True)
        return target, rating

    if cached(media_path):
        return cached(media_path), rating
    # One frame grab at a time: each is a 4K decode.
    with _GRAB_LOCK:
        grabbed = _frame_grab(media, target)
    if grabbed:
        # Mark it: a frame grab is a placeholder, not a poster, and should be
        # retried once OMDb is reachable again.
        marker(target).write_text("1", encoding="utf-8")
        return target, rating
    return None, rating


def marker(target: Path) -> Path:
    return target.with_suffix(".frame")
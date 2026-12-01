#include "catalog.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <strings.h>

// The board ships libsqlite3.so.0 without the -dev package, so the API is
// declared here and the library is linked by soname (-l:libsqlite3.so.0).
extern "C" {
typedef struct sqlite3 sqlite3;
typedef struct sqlite3_stmt sqlite3_stmt;
int sqlite3_open_v2(const char *filename, sqlite3 **ppDb, int flags,
                    const char *zVfs);
int sqlite3_close(sqlite3 *);
int sqlite3_prepare_v2(sqlite3 *, const char *zSql, int nByte,
                       sqlite3_stmt **ppStmt, const char **pzTail);
int sqlite3_step(sqlite3_stmt *);
int sqlite3_finalize(sqlite3_stmt *);
const unsigned char *sqlite3_column_text(sqlite3_stmt *, int iCol);
int sqlite3_column_int(sqlite3_stmt *, int iCol);
long long sqlite3_column_int64(sqlite3_stmt *, int iCol);
double sqlite3_column_double(sqlite3_stmt *, int iCol);
int sqlite3_bind_text(sqlite3_stmt *, int, const char *, int,
                      void (*)(void *));
int sqlite3_bind_double(sqlite3_stmt *, int, double);
int sqlite3_bind_int(sqlite3_stmt *, int, int);
const char *sqlite3_errmsg(sqlite3 *);
}

#ifndef SQLITE_OPEN_READWRITE
#define SQLITE_OPEN_READWRITE 0x00000002
#endif

static std::string col_text(sqlite3_stmt *st, int i) {
    const unsigned char *t = sqlite3_column_text(st, i);
    return t ? std::string((const char *)t) : std::string();
}

std::vector<std::string> Catalog::roots() const {
    std::vector<std::string> out;
    sqlite3 *db = (sqlite3 *)db_;
    if (!db) return out;
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT path FROM roots ORDER BY path", -1, &st,
                           nullptr) != 0)
        return out;
    while (sqlite3_step(st) == 100 /* SQLITE_ROW */)
        out.push_back(col_text(st, 0));
    sqlite3_finalize(st);
    return out;
}

bool Catalog::open(const std::string &db_path) {
    sqlite3 *db = nullptr;
    if (db_) {                       // a reload: drop the previous connection
        sqlite3_close((sqlite3 *)db_);
        db_ = nullptr;
    }
    if (sqlite3_open_v2(db_path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr)
        != 0) {
        fprintf(stderr, "catalog: cannot open %s: %s\n", db_path.c_str(),
                db ? sqlite3_errmsg(db) : "?");
        if (db) sqlite3_close(db);
        return false;
    }
    db_ = db;

    // WATCHED IS GONE as a concept. A finished title now returns to NEW by
    // clearing its position, and the column is no longer written. Existing
    // libraries carry watched=1 with the position at the end; fold those rows
    // into the new model ONCE (the UPDATE clears the flag, so it is
    // idempotent and can never erase progress made under the new model).
    {
        sqlite3_stmt *mv = nullptr;
        if (sqlite3_prepare_v2(db,
                "UPDATE items SET pos=0, watched=0 WHERE watched=1", -1, &mv,
                nullptr) == 0) {
            sqlite3_step(mv);
            sqlite3_finalize(mv);
        }
    }

    // Re-opening is a RELOAD (hide/restore re-reads the list), so the previous
    // rows must go first or every title appears twice.
    items_.clear();

    // The hidden list sits next to the database: <dir>/hidden.txt, one path per
    // line. Missing file = nothing hidden.
    hidden_file_ = db_path.substr(0, db_path.find_last_of('/') + 1) + "hidden.txt";
    hidden_.clear();
    if (FILE *hf = fopen(hidden_file_.c_str(), "r")) {
        char line[4096];
        while (fgets(line, sizeof line, hf)) {
            std::string p(line);
            while (!p.empty() && (p.back() == '\n' || p.back() == '\r'))
                p.pop_back();
            if (!p.empty()) hidden_.insert(p);
        }
        fclose(hf);
    }

    // genre/plot arrived after the first images shipped: read them when the
    // database has them, fall back to the old column list when it does not, so
    // an older card still opens its library.
    const char *sql =
        "SELECT path,title,size,duration,pos,watched,added,last_played,"
        "       COALESCE(imdb,''),COALESCE(year,0),"
        "       COALESCE(genre,''),COALESCE(plot,'') FROM items";
    const char *sqlOld =
        "SELECT path,title,size,duration,pos,watched,added,last_played,"
        "       COALESCE(imdb,''),COALESCE(year,0) FROM items";
    sqlite3_stmt *st = nullptr;
    bool withMeta = sqlite3_prepare_v2(db, sql, -1, &st, nullptr) == 0;
    if (!withMeta &&
        sqlite3_prepare_v2(db, sqlOld, -1, &st, nullptr) != 0) {
        fprintf(stderr, "catalog: %s\n", sqlite3_errmsg(db));
        return false;
    }
    while (sqlite3_step(st) == 100 /* SQLITE_ROW */) {
        Item it;
        it.path = col_text(st, 0);
        it.title = col_text(st, 1);
        // Disc IMAGES are not library items. mpv has no Blu-ray demuxer and a
        // UHD image is AACS-encrypted, so the row could only ever fail and
        // bounce the user back to Home. Filtered here, at read time, so the
        // existing index needs no destructive migration; a folder title
        // (BDMV/STREAM/...) is still indexed normally.
        {
            std::string lower = it.path;
            for (auto &c : lower) c = (char)tolower((unsigned char)c);
            if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".iso") == 0)
                continue;
        }
        // Removed by the user (test files, discs never wanted in the grid).
        if (hidden_.count(it.path)) continue;
        it.size = sqlite3_column_int64(st, 2);
        it.duration = sqlite3_column_double(st, 3);
        it.pos = sqlite3_column_double(st, 4);
        it.watched = sqlite3_column_int(st, 5);
        it.added = sqlite3_column_double(st, 6);
        it.last_played = sqlite3_column_double(st, 7);
        it.imdb = col_text(st, 8);
        it.year = sqlite3_column_int(st, 9);
        if (withMeta) {
            it.genre = col_text(st, 10);
            it.plot = col_text(st, 11);
        }
        items_.push_back(std::move(it));
    }
    sqlite3_finalize(st);
    return true;
}

static bool title_less(const Item *a, const Item *b) {
    int c = strcasecmp(a->title.c_str(), b->title.c_str());
    if (c != 0) return c < 0;
    return a->year < b->year;
}

std::vector<const Item *> Catalog::section_continue() const {
    std::vector<const Item *> out;
    for (const auto &it : items_)
        if (it.pos > kContinueAfterSec && it.last_played > 0)
            out.push_back(&it);
    std::sort(out.begin(), out.end(), [](const Item *a, const Item *b) {
        return a->last_played > b->last_played;
    });
    return out;
}

std::vector<const Item *> Catalog::section_new() const {
    std::vector<const Item *> out;
    for (const auto &it : items_)
        if (it.pos <= kContinueAfterSec) out.push_back(&it);
    std::sort(out.begin(), out.end(), title_less);
    return out;
}

bool Catalog::is_episode(const std::string &title) {
    // \bS\d{1,2}E\d{1,3}\b
    for (size_t i = 0; i + 3 < title.size(); i++) {
        if (title[i] != 'S' && title[i] != 's') continue;
        if (i > 0 && isalnum((unsigned char)title[i - 1])) continue;
        size_t j = i + 1;
        int d1 = 0;
        while (j < title.size() && isdigit((unsigned char)title[j]) && d1 < 2) {
            j++; d1++;
        }
        if (d1 == 0 || j >= title.size() || (title[j] != 'E' && title[j] != 'e'))
            continue;
        size_t k = j + 1;
        int d2 = 0;
        while (k < title.size() && isdigit((unsigned char)title[k]) && d2 < 3) {
            k++; d2++;
        }
        if (d2 == 0) continue;
        if (k < title.size() && isalnum((unsigned char)title[k])) continue;
        return true;
    }
    return false;
}

static std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

bool Catalog::parse_episode(const std::string &title, EpisodeParts &out) {
    for (size_t i = 0; i + 3 < title.size(); i++) {
        if (title[i] != 'S' && title[i] != 's') continue;
        if (i > 0 && isalnum((unsigned char)title[i - 1])) continue;
        size_t j = i + 1;
        int season = 0, digits = 0;
        while (j < title.size() && isdigit((unsigned char)title[j]) && digits < 2) {
            season = season * 10 + (title[j] - '0');
            j++; digits++;
        }
        if (digits == 0 || j >= title.size() || (title[j] != 'E' && title[j] != 'e'))
            continue;
        size_t k = j + 1;
        int episode = 0, d2 = 0;
        while (k < title.size() && isdigit((unsigned char)title[k]) && d2 < 3) {
            episode = episode * 10 + (title[k] - '0');
            k++; d2++;
        }
        if (d2 == 0) continue;
        if (k < title.size() && isalnum((unsigned char)title[k])) continue;
        out.show = trim(title.substr(0, i));
        out.season = season;
        out.episode = episode;
        out.name = trim(title.substr(k));
        return !out.show.empty();
    }
    return false;
}

std::string Catalog::show_art_key(const std::string &show) {
    std::string lower = show;
    for (auto &c : lower) c = (char)tolower((unsigned char)c);
    return "series:" + lower;
}

std::vector<Catalog::ShowInfo> Catalog::shows() const {
    std::vector<ShowInfo> out;
    std::vector<std::vector<const Item *>> groups;

    for (const auto &item : items_) {
        EpisodeParts ep;
        if (!parse_episode(item.title, ep)) continue;
        std::string key = show_art_key(ep.show);
        size_t g = 0;
        for (; g < out.size(); g++)
            if (show_art_key(out[g].name) == key) break;
        if (g == out.size()) {
            ShowInfo si;
            si.name = ep.show;
            si.first = &item;
            out.push_back(si);
            groups.push_back({});
        }
        groups[g].push_back(&item);
    }

    for (size_t g = 0; g < out.size(); g++) {
        std::vector<int> seasons_seen;
        for (const Item *it : groups[g]) {
            EpisodeParts ep;
            parse_episode(it->title, ep);
            if (std::find(seasons_seen.begin(), seasons_seen.end(), ep.season) ==
                seasons_seen.end())
                seasons_seen.push_back(ep.season);
            out[g].episodes++;
            if (it->pos > kContinueAfterSec)
                out[g].any_continue = true;
            if (it->last_played > out[g].last_played)
                out[g].last_played = it->last_played;
        }
        out[g].seasons = (int)seasons_seen.size();
    }

    std::sort(out.begin(), out.end(), [](const ShowInfo &a, const ShowInfo &b) {
        return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    return out;
}

std::vector<int> Catalog::seasons(const std::string &show) const {
    std::vector<int> out;
    std::string key = show_art_key(show);
    for (const auto &item : items_) {
        EpisodeParts ep;
        if (!parse_episode(item.title, ep)) continue;
        if (show_art_key(ep.show) != key) continue;
        if (std::find(out.begin(), out.end(), ep.season) == out.end())
            out.push_back(ep.season);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<const Item *> Catalog::episodes(const std::string &show,
                                            int season) const {
    std::vector<const Item *> out;
    std::string key = show_art_key(show);
    for (const auto &item : items_) {
        EpisodeParts ep;
        if (!parse_episode(item.title, ep)) continue;
        if (show_art_key(ep.show) != key || ep.season != season) continue;
        out.push_back(&item);
    }
    std::sort(out.begin(), out.end(),
              [](const Item *a, const Item *b) {
                  EpisodeParts ea, eb;
                  parse_episode(a->title, ea);
                  parse_episode(b->title, eb);
                  return ea.episode < eb.episode;
              });
    return out;
}

std::string Catalog::clock_text(double seconds) {
    int s = seconds > 0 ? (int)seconds : 0;
    char buf[32];
    if (s >= 3600)
        snprintf(buf, sizeof buf, "%d:%02d:%02d", s / 3600, (s % 3600) / 60,
                 s % 60);
    else
        snprintf(buf, sizeof buf, "%d:%02d", s / 60, s % 60);
    return buf;
}

bool Catalog::hide_path(const std::string &path) {
    if (hidden_file_.empty()) return false;
    hidden_.insert(path);
    FILE *f = fopen(hidden_file_.c_str(), "w");
    if (!f) return false;
    for (const auto &p : hidden_) fprintf(f, "%s\n", p.c_str());
    fclose(f);
    fprintf(stderr, "catalog: hidden %s (%d hidden)\n", path.c_str(),
            (int)hidden_.size());
    return true;
}

bool Catalog::unhide_all() {
    if (hidden_file_.empty()) return false;
    const int n = (int)hidden_.size();
    hidden_.clear();
    remove(hidden_file_.c_str());
    fprintf(stderr, "catalog: restored %d hidden title(s)\n", n);
    return true;
}

void Catalog::save_state(const std::string &path, double pos, double duration) {
    sqlite3 *db = (sqlite3 *)db_;
    if (!db) return;
    const char *sql =
        "UPDATE items SET pos=?, duration=CASE WHEN ?>0 THEN ? ELSE duration END,"
        " last_played=strftime('%s','now') WHERE path=?";
    sqlite3_stmt *st = nullptr;
    if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) != 0) return;
    sqlite3_bind_double(st, 1, pos);
    sqlite3_bind_double(st, 2, duration);
    sqlite3_bind_double(st, 3, duration);
    sqlite3_bind_text(st, 4, path.c_str(), (int)path.size(), nullptr);
    sqlite3_step(st);
    sqlite3_finalize(st);

    // The screen reads sections from memory, not from the database: without
    // this a title just stopped never moves into CONTINUE until a restart.
    for (auto &it : items_) {
        if (it.path != path) continue;
        it.pos = pos;
        if (duration > 0) it.duration = duration;
        it.last_played = (double)time(nullptr);
        break;
    }
}
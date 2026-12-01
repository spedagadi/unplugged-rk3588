// Media catalog: reads the library database produced by the player, and
// exposes the same section/view rules as the 2.1.0 library screen.
#pragma once

#include <set>
#include <string>
#include <vector>

struct Item {
    std::string path;
    std::string title;
    std::string imdb;
    // OMDb metadata, filled at INDEX time only where missing (the key is
    // paid). Empty when unknown — never a placeholder.
    std::string genre;
    std::string plot;
    long long size = 0;
    double duration = 0;
    double pos = 0;
    double added = 0;
    double last_played = 0;
    // LEGACY. The WATCHED state was removed as a product concept: a finished
    // title clears its position and returns to NEW. The database column stays
    // (no destructive migration), and open() folds watched=1 rows into the new
    // model once. Nothing reads this field for behaviour.
    int watched = 0;
    int year = 0;
};

class Catalog {
public:
    bool open(const std::string &db_path);

    const std::vector<Item> &items() const { return items_; }

    // The media roots the index was built from. The rows are a SNAPSHOT: a
    // drive whose power switch is off is not mounted, and every path in the
    // grid still points at it. The screen checks these before it plays.
    std::vector<std::string> roots() const;

    // CONTINUE / NEW. There is no WATCHED shelf: a finished title has its
    // position cleared and appears in NEW again.
    std::vector<const Item *> section_continue() const;
    std::vector<const Item *> section_new() const;

    // Persist playback state; used when stopping. Callers pass pos = 0 when
    // the title finished, which is what returns it to NEW.
    void save_state(const std::string &path, double pos, double duration);

    // HIDE / RESTORE. Some rows on the drive are test material, not library
    // items. The list is a sidecar file next to the database, not a schema
    // change: the indexer owns the items table and rewrites rows, while this
    // is the user's own decision about what the library shows.
    bool hide_path(const std::string &path);
    bool unhide_all();
    int hidden_count() const { return (int)hidden_.size(); }
    const std::set<std::string> &hidden() const { return hidden_; }

    // What counts as "still being watched". A file started and abandoned
    // inside a minute is a stray press, not something to offer to continue;
    // at 4K a 7-across shelf holds seven of these, so noise crowds out the
    // real ones.
    static constexpr double kContinueAfterSec = 60.0;

    static bool is_episode(const std::string &title);
    static std::string clock_text(double seconds);

    // "Stranger Things S05E07 Chapter Seven" ->
    //   show="Stranger Things", season=5, episode=7, name="Chapter Seven"
    struct EpisodeParts {
        std::string show, name;
        int season = 0, episode = 0;
    };
    static bool parse_episode(const std::string &title, EpisodeParts &out);

    struct ShowInfo {
        std::string name;
        const Item *first = nullptr;
        int seasons = 0, episodes = 0;
        bool any_continue = false;
        double last_played = 0;
    };
    std::vector<ShowInfo> shows() const;
    std::vector<int> seasons(const std::string &show) const;
    std::vector<const Item *> episodes(const std::string &show,
                                       int season) const;

    static std::string show_art_key(const std::string &show);

private:
    void *db_ = nullptr;          // sqlite3*
    std::vector<Item> items_;
    std::set<std::string> hidden_;   // paths the user removed from the library
    std::string hidden_file_;        // sidecar next to the database
};
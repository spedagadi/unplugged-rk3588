// Library screen painter: the 2.1.0 vocabulary (tabs, section ribbons,
// poster cards, selection footer) drawn with Cairo/Pango into one surface.
#pragma once

#include "artwork.h"
#include "catalog.h"
#include "facts.h"

#include <cairo/cairo.h>

#include <string>
#include <unordered_map>
#include <vector>

struct Row210;

struct Hit {
    enum Kind { NONE, CARD, TAB, PLAY, PLAY_BEGIN, FOLDERS, RESCAN, SECTION,
                BREADCRUMB, TOP_INFO, TOP_SETTINGS, TOP_PRESET, TOP_MIN,
                TOP_CLOSE, BOT_RESTART, BOT_VP, BOT_MP, BOT_PREV, BOT_REW,
                BOT_PAUSE, BOT_FF, BOT_NEXT, BOT_STOP, BOT_NLS, BOT_MUTE,
                SEEK, VOLUME, SETTINGS_TAB, SETTINGS_ROW, SETTINGS_SECTION, PANEL };
    Kind kind = NONE;
    int index = -1;      // card index, tab index, or section index
    int x = 0, y = 0, w = 0, h = 0;
};

struct UiCard {
    enum Kind { ITEM, SHOW, SEASON } kind = ITEM;
    const Item *item = nullptr;   // ITEM
    std::string title, subtitle;
    std::string art;              // artwork cache key
    std::string chip;             // "3 SEASONS" / "8 EPISODES" badge
    std::string facts_path;       // path used to look up series facts
    int season = 0;
    bool row = false;             // episode view: full-width detail row
    int x = 0, y = 0, w = 0, h = 0;
    // Shelf bookkeeping: which section this card belongs to, its ordinal in
    // that section (0-based), and whether the section is a one-row shelf that
    // slides sideways. Navigation uses these to keep the row in view.
    int sec = -1;
    int ord = 0;
    bool shelf = false;
};

class Ui {
public:
    Ui(Catalog *catalog, Artwork *artwork, FactsStore *facts)
        : catalog_(catalog), artwork_(artwork), facts_(facts) {}

    void set_size(int w, int h);
    // Two versions, because the product is an OS image: the application and
    // the image's build signature. Both are shown; neither is invented here.
    void set_versions(const char *app, const char *fw) {
        appVer_ = app ? app : "";
        fwVer_ = fw ? fw : "";
    }
    // The name the user gave this board; empty means "draw nothing" (the page
    // falls back to the hostname on its own).
    void set_board_name(const char *n) { boardName_ = n ? n : ""; }
    // An update the release channel has confirmed, "" when none. Drawn in the
    // Home bar next to the app version, the same fact the page's banner and
    // the Maintenance row carry.
    void set_update(const char *v) { updateVer_ = v ? v : ""; }
    // The page's URL. Drawn as a QR next to the clock, so a phone can open it
    // without typing an IP address off the TV.
    void set_board_url(const char *u) { boardUrl_ = u ? u : ""; }
    // The board's LAN address, drawn under its name: on DHCP this is the one
    // fact a user needs before they change networks.
    void set_board_ip(const char *a) { boardIp_ = a ? a : ""; }
    // The media drive is a SNAPSHOT in the database: when its power switch is
    // off the volume is not mounted and every card still points at it. The
    // strip says so instead of letting a click fall through to a dead path.
    void set_source_offline(bool off, const char *msg) {
        sourceOffline_ = off;
        if (msg) sourceMsg_ = msg;
    }
    // SOURCES THAT ARE UNREACHABLE RIGHT NOW. Their titles stay in the
    // database (progress, artwork, history are the user's) but they are not
    // laid out: a drive that is not plugged in must not offer titles that can
    // only fail. The caller sets this from its availability probe and calls
    // layout().
    void set_offline_prefixes(std::vector<std::string> p) {
        offline_ = std::move(p);
    }
    bool offline_path(const std::string &path) const;
    void set_view(int view);
    int view() const { return view_; }

    // WHERE THE LIBRARY WAS LEFT. Returning from playback used to land on
    // Movies with nothing selected; the shell carries this place across the
    // player round trip and selects the exact card again.
    const std::string &tv_show() const { return tv_show_; }
    int tv_season() const { return tv_season_; }
    void select_first();
    bool select_path(const std::string &path);      // ITEM cards
    bool select_show(const std::string &name);      // SHOW cards
    bool select_season(int season);                 // SEASON cards
    // Resume rules: the in-progress episode, else the first never played,
    // else the first. At the show level, the season that holds that episode.
    void select_resume_episode(const std::string &show, int season);
    void select_resume_season(const std::string &show);
    // AUTO-NEXT neighbours, captured AT LAUNCH: finishing a title moves it
    // between CONTINUE/NEW/WATCHED, so recomputing after playback would answer
    // with a different card than the one that was visually next.
    std::string next_movie_path(const std::string &path) const;   // "" none
    std::string next_show_name(const std::string &show) const;    // wraps
    int next_season(const std::string &show, int season) const;   // 0 none

    // TV navigation: shows -> seasons -> episodes, as in 2.1.0.
    void enter_show(const std::string &show);
    void enter_season(int season);
    bool back();                       // true if it consumed the key
    void goto_shows();                 // breadcrumb "TV Shows"
    void goto_show_level();            // breadcrumb show name
    void set_mouse(int x, int y) { mouse_x_ = x; mouse_y_ = y; }

    // THE TAB ROW CAN HOLD THE FOCUS (UP from the first row). There is no
    // pointer on this box, so this is the only way to change place between
    // Movies and TV Shows: UP, LEFT/RIGHT, OK.
    int tab_focus() const { return tab_focus_; }
    void clear_tab_focus() { tab_focus_ = -1; }

    // Outer chrome (2.1.0 top bar + transport).
    void toggle_info() {
        info_ = !info_;
        if (info_) settings_open_ = false;
    }
    bool info_visible() const { return info_; }
    void toggle_settings() {
        settings_open_ = !settings_open_;
        if (settings_open_) info_ = false;
    }
    bool settings_visible() const { return settings_open_; }
    void set_settings_tab(int tab) {
        settings_tab_ = tab;
        open_section_.clear();   // 2.1.0: a tab switch collapses sections
        settings_scroll_ = 0;
    }
    void toggle_settings_section(int index);
    void set_show_internals(bool on) { show_internals_ = on; }
    void set_tracks(std::vector<std::string> audio, int asel,
                    std::vector<std::string> subs, int ssel) {
        audio_names_ = std::move(audio);
        audio_sel_ = asel;
        sub_names_ = std::move(subs);
        sub_sel_ = ssel;
    }
    int settings_tab() const { return settings_tab_; }
    int settings_page_count() const;
    void cycle_row(int page, int row);
    std::string row_key(int page, int row) const;
    std::string row_value(int page, int row) const;
    bool row_enabled(int page, int row) const;
    void cycle_preset();
    const std::string &preset() const { return preset_; }
    void set_preset(const std::string &p) { preset_ = p; }
    void toggle_nls() { nls_ = !nls_; }
    bool nls() const { return nls_; }
    void set_playback(double pos, double dur, bool paused, bool media);
    struct StatusRow {
        std::string key, value;
        bool section = false;
    };
    void set_status_rows(std::vector<StatusRow> rows) {
        status_rows_ = std::move(rows);
    }
    bool info_hit(int x, int y) const;
    void scroll_info(int px) { info_scroll_ += px; }
    bool settings_hit(int x, int y) const;
    void scroll_settings(int px) { settings_scroll_ += px; }
    void clear_settings_hits();
    double seek_target(int x) const;
    bool tv_at_top() const { return view_ == 1 && tv_show_.empty(); }

    void layout();
    void paint(cairo_surface_t *surface);

    // Facts badge for a title; caller owns the returned surface.
    cairo_surface_t *paint_badge(const Item *item, const Facts &facts,
                                 bool probing, int *out_w, int *out_h);

    Hit hit_test(int x, int y) const;
    bool card_screen_rect(int card_index, int *x, int *y, int *w, int *h) const;

    const UiCard *card_at(int index) const;
    int selection_index() const { return card_index_of_selection(); }
    int body_bottom() const { return body_bottom_; }
    int body_top() const { return body_top_; }
    int chrome_top() const;
    int chrome_bottom() const;
    // The library's bottom transport bar. Off by default in the product (the
    // phone owns those actions); on restores the 2.1.0 look for a
    // mouse/keyboard session.
    void set_chrome(bool on) { chromeOn_ = on; layout(); }
    bool chrome_on() const { return chromeOn_; }
    const Item *selected() const { return selected_; }
    void select(const Item *item) { selected_ = item; }
    const Item *hover() const { return hover_; }
    void set_hover(const Item *item) { hover_ = item; }
    void set_hover_card(int index) { hover_card_ = index; }
    int hover_card() const { return hover_card_; }

    // WHERE AN ITEM LIVES — USB, SMB, NFS, Plex or the card itself. The full
    // path told the user nothing actionable; a colour-coded source does. The
    // shell classifies the library roots and hands the list in; the UI only
    // matches paths (longest prefix wins).
    struct UiSource {
        std::string prefix;   // library root
        std::string kind;     // "USB", "SMB", "NFS", "PLEX", "NET", "LOCAL"
        std::string name;     // volume / share label ("" for local)
        double col[3] = {0.6, 0.6, 0.6};
    };
    // THE STICKER IS BAKED INTO THE CACHED CARD SURFACE, so a changed source
    // list has to drop that cache: the first paint of a screen used to happen
    // before the sources were known, and every card kept its missing tag for
    // the life of the process.
    void set_sources(std::vector<UiSource> s) {
        bool same = s.size() == sources_.size();
        for (size_t i = 0; same && i < s.size(); i++)
            if (s[i].prefix != sources_[i].prefix ||
                s[i].kind != sources_[i].kind)
                same = false;
        if (!same) invalidate_cards();
        sources_ = std::move(s);
    }
    const UiSource *source_for(const std::string &path) const;

    void move_selection(int dx, int dy);
    void scroll_by(int pixels);
    void toggle_section(int index);
    void invalidate_cards();
    bool section_open(int index) const { return !collapsed_[index]; }

    const std::vector<const Item *> &visible() const { return visible_; }

private:
    void paint_card(cairo_t *cr, const UiCard &card);
    void paint_card_into(cairo_t *cr, const UiCard &card);
    void paint_row(cairo_t *cr, const UiCard &card);
    const Facts &facts_for(const std::string &path);
    cairo_surface_t *card_surface(const UiCard &card);
    void paint_header(cairo_t *cr, const char *name, int count, bool open,
                      int y, int index);
    void paint_top(cairo_t *cr);
        void paint_topbar(cairo_t *cr);
    void paint_bottombar(cairo_t *cr);
    void paint_bottombar_at(cairo_t *cr, int top);
    void paint_info_panel(cairo_t *cr);
    void paint_info_at(cairo_t *cr, int px, int py, int ph);
    void paint_settings_panel(cairo_t *cr);
    void paint_settings_at(cairo_t *cr, int px, int py, int ph);

public:
    // Transport-only surface for playback (published as its own overlay).
    cairo_surface_t *transport_surface();
    // Live status panel as its own surface, for playback over video.
    cairo_surface_t *info_surface();
    cairo_surface_t *top_surface();
    cairo_surface_t *settings_surface();

private:
    void paint_text(cairo_t *cr, double x, double y, double max_w,
                    const std::string &text, int px, bool bold, double r,
                    double g, double b, bool ellipsize = true);
    int card_index_of_selection() const;
    const Row210 *row210(int group, int ordinal) const;
    int row210_count(int group) const;
    bool row_visible(const Row210 &r) const;
    int current_curve() const;

    Catalog *catalog_;
    Artwork *artwork_;
    FactsStore *facts_;
    std::unordered_map<std::string, Facts> facts_cache_;
    int w_ = 0, h_ = 0;
    // Design space -> device scale (2.0 on the 3840x2160 panel). Every metric
    // in ui.cpp is a 1080p number; w_/h_ are stored divided by this.
    double k_ = 1.0;
    int view_ = 0;
    int scroll_ = 0;
    int content_h_ = 0;
    const Item *selected_ = nullptr;
    const Item *hover_ = nullptr;
    int sel_card_ = -1;               // selection for SHOW / SEASON cards
    int hover_card_ = -1;
    std::string tv_show_;
    int tv_season_ = 0;
    // Row geometry, computed in layout(): the gap grows so the cards FILL the
    // body between the margins (the leftover used to sit entirely on the
    // right), and grid_x0_ absorbs the pixels integer division leaves over.
    int gap_ = 19;
    int grid_x0_ = 48;
    std::vector<UiSource> sources_;
    int collapsed_[3] = {0, 0, 1};
    std::vector<UiCard> cards_;
    std::vector<const Item *> visible_;
    std::vector<std::string> tab_labels_;
    struct TabRect {
        std::string label;
        int x = 0, y = 0, w = 0, h = 0;
    };
    std::vector<TabRect> tabs_;
    std::vector<Hit> crumbs_;
    std::vector<Hit> chrome_;
    Hit seek_, volume_;
    bool info_ = false, nls_ = false, paused_ = false, media_ = false;
    bool chromeOn_ = false;   // library bottom transport bar (product: off)
    double pos_ = 0, dur_ = 0;
    std::string preset_ = "Default";
    std::string appVer_, fwVer_, boardName_, updateVer_;
    // QR contents, cached: re-encoding every repaint would be wasted work, and
    // the URL only changes when DHCP moves the board.
    std::string boardUrl_, boardIp_, qrUrl_;
    bool sourceOffline_ = false;
    std::string sourceMsg_;
    std::vector<std::string> offline_;   // roots unavailable right now
    std::vector<unsigned char> qrModules_;
    int qrSize_ = 0;
    std::vector<StatusRow> status_rows_;
    int info_scroll_ = 0;
    int settings_scroll_ = 0;
    std::string open_section_;
    bool show_internals_ = false;
    std::vector<std::string> painted_sections_;
    std::vector<std::string> audio_names_, sub_names_;
    int audio_sel_ = 0, sub_sel_ = 0;
    std::unordered_map<std::string, double> val_;
    bool settings_open_ = false;
    int settings_tab_ = 0;
    std::unordered_map<std::string, int> opt_;
    int mouse_x_ = -1, mouse_y_ = -1;
    int tab_focus_ = -1;   // -1 = the content has the focus, 0/1 = a tab
    Hit play_, begin_, folders_, rescan_;
    std::vector<Hit> headers_;
    std::vector<std::string> section_names_;
    std::vector<int> section_counts_;
    std::vector<int> section_colours_;
    // First visible card of each shelf section. A shelf is ONE row of cards
    // that slides sideways; this is where the row currently starts.
    int shelf_shift_[4] = {0, 0, 0, 0};
    int columns_ = 1;
    int footer_h_ = 0;
    int body_top_ = 0;
    int body_bottom_ = 0;
    std::unordered_map<std::string, cairo_surface_t *> card_cache_;
    cairo_surface_t *logo_ = nullptr;
    bool logo_tried_ = false;
};
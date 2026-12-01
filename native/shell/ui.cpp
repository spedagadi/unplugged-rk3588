#include "ui.h"
#include "settings_rows.h"
// Nayuki's QR Code generator (MIT) — vendored, see third_party/qrcodegen.
#include "third_party/qrcodegen/qrcodegen.hpp"

#include <pango/pangocairo.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

namespace {
// THE LIBRARY IS AUTHORED IN A 1920x1080 DESIGN SPACE. The 2.1.0 numbers were
// pixel-for-pixel desktop metrics; drawn at 3840x2160 they gave 19 posters
// across and 12 px titles, which reads as ants from a sofa. Everything here is
// therefore a 1080p number and paint() applies ONE cairo_scale(k_), so at 4K
// every metric below doubles and the type is rendered at full device
// resolution (Pango follows the CTM, so it stays crisp — this is not an
// upscaled 1080p frame).
//
// Chosen against the approved 4K mock, then rebalanced so THREE poster rows
// fit the body (the 2-row layout left a lot of empty sofa distance and made
// the cards read larger than the wordmark). 10 across, a 308 px poster at 4K.
const int CARD_W = 154;      // 308 at 4K
const int POSTER_H = 231;    // 462 — 2:3
const int CARD_H = 275;      // 550 — poster + one compact caption
const int GAP = 19;          // 38
const int HEADER_H = 36;     // 72 — the shelf ribbon
// A little air between a shelf heading and the posters under it; without it
// the words sat directly on the card tops.
const int HEADER_GAP = 6;    // 12
const int MARGIN = 48;       // 96
const int TOP = 16;
const int TOPBAR_H = 75;     // 150 — room for a 64 px wordmark
const int FOOTER_H = 32;     // 64
const int MAX_CARDS = 240;
// A row is a 78x117 thumbnail plus padding; it PAINTS to ~125, so the stride
// must be larger than that or consecutive episodes overlap (they did: the old
// 78 px stride stacked every row on top of the next).
const int ROW_H = 134;       // 268
const int ROW_GAP = 6;       // 12
const int CHROME_TOP = 85;   // 170 — the top bar
const int CHROME_BOT = 38;   // 76
// The view tabs moved INTO the top bar, so the strip that used to hold them is
// gone; what remains is breathing room under the bar. The poster grid gets the
// reclaimed height.
const int TABSTRIP_H = 14;   // 28

const double ACCENT[3] = {0.910, 0.333, 0.122};
const double TEXT_HI[3] = {0.949, 0.949, 0.949};
const double TEXT_MID[3] = {0.541, 0.541, 0.565};
const double TEXT_LO[3] = {0.353, 0.353, 0.353};
const double BORDER[3] = {0.141, 0.141, 0.157};

const double SECTION_COLOUR[3][3] = {
    {0.608, 0.482, 0.847},
    {0.357, 0.561, 0.816},
    {0.784, 0.627, 0.188},
};

void rgb(cairo_t *cr, const double c[3], double a = 1.0) {
    cairo_set_source_rgba(cr, c[0], c[1], c[2], a);
}

// "Kingdom of Heaven (2005)" -> "Kingdom of Heaven". Only a trailing
// parenthesised four-digit year is removed; anything else is left alone so a
// title that legitimately ends in brackets keeps it.
std::string card_title(const std::string &t) {
    if (t.size() < 7 || t.back() != ')') return t;
    const size_t open = t.rfind('(');
    if (open == std::string::npos || t.size() - open != 6) return t;
    for (size_t i = open + 1; i < t.size() - 1; i++)
        if (!isdigit((unsigned char)t[i])) return t;
    std::string out = t.substr(0, open);
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out.empty() ? t : out;
}

// Width of a run in Inter at `px` design units. Used where a control has to be
// sized before it is drawn (tabs, breadcrumbs, pills).
int text_px_width(cairo_t *cr, const std::string &s, int px, bool bold) {
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, "Inter");
    pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
    pango_font_description_set_weight(fd, bold ? PANGO_WEIGHT_BOLD
                                               : PANGO_WEIGHT_NORMAL);
    pango_layout_set_font_description(l, fd);
    pango_layout_set_text(l, s.c_str(), -1);
    int tw = 0, th = 0;
    pango_layout_get_pixel_size(l, &tw, &th);
    pango_font_description_free(fd);
    g_object_unref(l);
    return tw;
}

enum Icon {
    IC_PREV, IC_REW, IC_PAUSE, IC_PLAY, IC_FF, IC_NEXT, IC_STOP,
    IC_NLS, IC_MUTE, IC_RESTART, IC_VP, IC_MP, IC_MIN, IC_CLOSE,
    IC_HDR, IC_ZION, IC_GEAR
};

// Vector icons: the text glyphs rendered at different sizes depending on the
// font fallback and were barely legible at the transport bar's scale.
void draw_icon(cairo_t *cr, int icon, double cx, double cy, double s,
               double r, double g, double b) {
    const double h = s / 2;
    cairo_set_source_rgb(cr, r, g, b);
    cairo_set_line_width(cr, std::max(2.0, s / 8));
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    auto tri = [&](double x, double y, double w, double hh, bool right) {
        cairo_move_to(cr, x, y);
        cairo_line_to(cr, x, y + hh);
        cairo_line_to(cr, right ? x + w : x - w, y + hh / 2);
        cairo_close_path(cr);
        cairo_fill(cr);
    };

    switch (icon) {
    case IC_PREV:
        cairo_rectangle(cr, cx - h, cy - h, 2.2, s);
        cairo_fill(cr);
        tri(cx + h - 1, cy - h, s * 0.72, s, false);
        break;
    case IC_NEXT:
        cairo_rectangle(cr, cx + h - 2.2, cy - h, 2.2, s);
        cairo_fill(cr);
        tri(cx - h + 1, cy - h, s * 0.72, s, true);
        break;
    case IC_REW:
        tri(cx + 1, cy - h, s * 0.62, s, false);
        tri(cx - h + 2, cy - h, s * 0.62, s, false);
        break;
    case IC_FF:
        tri(cx - 1, cy - h, s * 0.62, s, true);
        tri(cx + h - 2, cy - h, s * 0.62, s, true);
        break;
    case IC_PAUSE:
        cairo_rectangle(cr, cx - h * 0.62, cy - h, 2.6, s);
        cairo_fill(cr);
        cairo_rectangle(cr, cx + h * 0.62 - 2.6, cy - h, 2.6, s);
        cairo_fill(cr);
        break;
    case IC_PLAY:
        tri(cx - h * 0.6, cy - h, s * 0.9, s, true);
        break;
    case IC_STOP:
        cairo_rectangle(cr, cx - h * 0.72, cy - h * 0.72, s * 0.72,
                        s * 0.72);
        cairo_fill(cr);
        break;
    case IC_NLS:
        cairo_move_to(cr, cx - h, cy);
        cairo_line_to(cr, cx + h, cy);
        cairo_stroke(cr);
        tri(cx - h + 1, cy - h * 0.55, h * 0.55, h * 1.1, false);
        tri(cx + h - 1, cy - h * 0.55, h * 0.55, h * 1.1, true);
        break;
    case IC_MUTE:
        cairo_rectangle(cr, cx - h, cy - h * 0.35, h * 0.45, h * 0.7);
        cairo_fill(cr);
        cairo_move_to(cr, cx - h + h * 0.45, cy - h * 0.35);
        cairo_line_to(cr, cx - h * 0.1, cy - h);
        cairo_line_to(cr, cx - h * 0.1, cy + h);
        cairo_line_to(cr, cx - h + h * 0.45, cy + h * 0.35);
        cairo_close_path(cr);
        cairo_fill(cr);
        cairo_move_to(cr, cx + h * 0.25, cy - h * 0.55);
        cairo_line_to(cr, cx + h, cy + h * 0.55);
        cairo_move_to(cr, cx + h, cy - h * 0.55);
        cairo_line_to(cr, cx + h * 0.25, cy + h * 0.55);
        cairo_stroke(cr);
        break;
    case IC_RESTART:
        cairo_arc(cr, cx, cy, h * 0.85, -2.2, 2.6);
        cairo_stroke(cr);
        tri(cx + h * 0.55, cy - h * 0.95, h * 0.5, h * 0.7, true);
        break;
    case IC_VP:
        cairo_rectangle(cr, cx - h, cy - h * 0.7, s, s * 0.72);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, cy + h * 0.02);
        cairo_line_to(cr, cx, cy + h * 0.55);
        cairo_move_to(cr, cx - h * 0.35, cy + h * 0.62);
        cairo_line_to(cr, cx + h * 0.35, cy + h * 0.62);
        cairo_stroke(cr);
        break;
    case IC_MP:
        cairo_rectangle(cr, cx - h, cy - h * 0.7, s, s * 0.72);
        cairo_stroke(cr);
        for (int i = 0; i < 3; i++) {
            double yy = cy - h * 0.45 + i * h * 0.45;
            cairo_rectangle(cr, cx - h * 0.72, yy, 2.4, 2.4);
            cairo_fill(cr);
            cairo_rectangle(cr, cx + h * 0.72 - 2.4, yy, 2.4, 2.4);
            cairo_fill(cr);
        }
        break;
    case IC_MIN:
        cairo_move_to(cr, cx - h * 0.8, cy + h * 0.2);
        cairo_line_to(cr, cx + h * 0.8, cy + h * 0.2);
        cairo_stroke(cr);
        break;
    case IC_CLOSE:
        cairo_move_to(cr, cx - h * 0.7, cy - h * 0.7);
        cairo_line_to(cr, cx + h * 0.7, cy + h * 0.7);
        cairo_move_to(cr, cx + h * 0.7, cy - h * 0.7);
        cairo_line_to(cr, cx - h * 0.7, cy + h * 0.7);
        cairo_stroke(cr);
        break;
    case IC_HDR: {   // sun: disc with rays
        cairo_arc(cr, cx, cy, h * 0.42, 0, 2 * M_PI);
        cairo_stroke(cr);
        for (int i = 0; i < 8; i++) {
            double a = i * M_PI / 4;
            cairo_move_to(cr, cx + cos(a) * h * 0.66, cy + sin(a) * h * 0.66);
            cairo_line_to(cr, cx + cos(a) * h * 0.95, cy + sin(a) * h * 0.95);
        }
        cairo_stroke(cr);
        break;
    }
    case IC_ZION: {  // sparkle
        cairo_move_to(cr, cx, cy - h);
        cairo_line_to(cr, cx + h * 0.28, cy - h * 0.28);
        cairo_line_to(cr, cx + h, cy);
        cairo_line_to(cr, cx + h * 0.28, cy + h * 0.28);
        cairo_line_to(cr, cx, cy + h);
        cairo_line_to(cr, cx - h * 0.28, cy + h * 0.28);
        cairo_line_to(cr, cx - h, cy);
        cairo_line_to(cr, cx - h * 0.28, cy - h * 0.28);
        cairo_close_path(cr);
        cairo_stroke(cr);
        break;
    }
    case IC_GEAR: {  // cog: ring with teeth
        cairo_arc(cr, cx, cy, h * 0.45, 0, 2 * M_PI);
        cairo_stroke(cr);
        for (int i = 0; i < 8; i++) {
            double a = i * M_PI / 4;
            cairo_move_to(cr, cx + cos(a) * h * 0.62, cy + sin(a) * h * 0.62);
            cairo_line_to(cr, cx + cos(a) * h, cy + sin(a) * h);
        }
        cairo_stroke(cr);
        break;
    }
    }
}

// A RATING STAR, DRAWN. The word "IMDb" repeated on every card said nothing
// new; the star says "rating" in one glyph, and a vector star (not '*' and not
// the trademarked logo) keeps the badge legible at 10 px.
void star_path(cairo_t *cr, double cx, double cy, double r) {
    const double inner = r * 0.42;
    cairo_new_path(cr);
    for (int i = 0; i < 10; i++) {
        const double ang = -M_PI / 2 + i * M_PI / 5;
        const double rad = (i % 2 == 0) ? r : inner;
        const double x = cx + std::cos(ang) * rad;
        const double y = cy + std::sin(ang) * rad;
        if (i == 0) cairo_move_to(cr, x, y);
        else cairo_line_to(cr, x, y);
    }
    cairo_close_path(cr);
}

// The rating badge: dark pill, gold star, the number. The star is drawn, the
// number painted by the caller (it needs Pango for the right weight).
const double STAR_GOLD[3] = {0.96, 0.77, 0.09};

void rating_colour(const std::string &text, double out[3]) {
    char *end = nullptr;
    double v = strtod(text.c_str(), &end);
    if (end == text.c_str()) { out[0] = out[1] = out[2] = 0.27; return; }
    v = std::max(0.0, std::min(10.0, v));
    struct Stop { double v, r, g, b; };
    static const Stop stops[] = {
        {0, 0.557, 0.122, 0.122}, {4, 0.690, 0.188, 0.125},
        {6, 0.784, 0.416, 0.125}, {7, 0.784, 0.627, 0.125},
        {8, 0.247, 0.620, 0.310}, {9, 0.184, 0.749, 0.373},
        {10, 0.122, 0.686, 0.561},
    };
    for (size_t i = 1; i < sizeof(stops) / sizeof(stops[0]); i++) {
        if (v <= stops[i].v) {
            double t = (v - stops[i - 1].v) / (stops[i].v - stops[i - 1].v);
            out[0] = stops[i - 1].r + (stops[i].r - stops[i - 1].r) * t;
            out[1] = stops[i - 1].g + (stops[i].g - stops[i - 1].g) * t;
            out[2] = stops[i - 1].b + (stops[i].b - stops[i - 1].b) * t;
            return;
        }
    }
    out[0] = stops[6].r; out[1] = stops[6].g; out[2] = stops[6].b;
}

void poster_colour(const std::string &title, double out[3]) {
    unsigned seed = 0;
    for (size_t i = 0; i < title.size(); i++)
        seed += (unsigned char)title[i] * (unsigned)(i + 7);
    seed &= 0xFFFFFF;
    out[0] = (28 + (seed & 0x3F)) / 255.0;
    out[1] = (26 + ((seed >> 6) & 0x3F)) / 255.0;
    out[2] = (32 + ((seed >> 12) & 0x3F)) / 255.0;
}
}  // namespace

int Ui::chrome_top() const { return CHROME_TOP; }
int Ui::chrome_bottom() const { return chromeOn_ ? CHROME_BOT : 0; }

void Ui::set_size(int w, int h) {
    // The shell hands over the panel's PHYSICAL size; the UI works in the
    // 1080p design space and paint() scales the whole drawing to the device.
    // k_ = 2 on the 4K panel, 1 on a 1080p one — one number sizes the product.
    k_ = (h > 0) ? h / 1080.0 : 1.0;
    w_ = (int)(w / k_ + 0.5);
    h_ = (int)(h / k_ + 0.5);
    layout();
}

void Ui::set_view(int view) {
    view_ = view;
    tv_show_.clear();
    tv_season_ = 0;
    selected_ = nullptr;
    sel_card_ = -1;
    scroll_ = 0;
    for (int &sh : shelf_shift_) sh = 0;
    layout();
}

void Ui::enter_show(const std::string &show) {
    tv_show_ = show;
    tv_season_ = 0;
    selected_ = nullptr;
    sel_card_ = -1;
    scroll_ = 0;
    for (int &sh : shelf_shift_) sh = 0;
    // A single-season show goes straight to its episodes, as in 2.1.0.
    auto ss = catalog_->seasons(show);
    if (ss.size() == 1) tv_season_ = ss[0];
    layout();
}

void Ui::enter_season(int season) {
    tv_season_ = season;
    selected_ = nullptr;
    sel_card_ = -1;
    scroll_ = 0;
    for (int &sh : shelf_shift_) sh = 0;
    layout();
}

void Ui::goto_shows() {
    tv_show_.clear();
    tv_season_ = 0;
    selected_ = nullptr;
    sel_card_ = -1;
    scroll_ = 0;
    for (int &sh : shelf_shift_) sh = 0;
    layout();
}

void Ui::goto_show_level() {
    if (tv_show_.empty()) return;
    // A single-season show has no season level to return to.
    if (catalog_->seasons(tv_show_).size() <= 1) {
        goto_shows();
        return;
    }
    tv_season_ = 0;
    selected_ = nullptr;
    sel_card_ = -1;
    scroll_ = 0;
    for (int &sh : shelf_shift_) sh = 0;
    layout();
}

bool Ui::back() {
    if (view_ != 1) return false;
    if (tv_season_ > 0) {
        tv_season_ = 0;
        auto ss = catalog_->seasons(tv_show_);
        if (ss.size() == 1) {
            tv_show_.clear();
            tv_season_ = 0;
        }
        selected_ = nullptr;
        sel_card_ = -1;
        scroll_ = 0;
    for (int &sh : shelf_shift_) sh = 0;
        layout();
        return true;
    }
    if (!tv_show_.empty()) {
        tv_show_.clear();
        tv_season_ = 0;
        selected_ = nullptr;
        sel_card_ = -1;
        scroll_ = 0;
    for (int &sh : shelf_shift_) sh = 0;
        layout();
        return true;
    }
    return false;
}

// One ordering for the shows grid, used by layout() AND by the auto-next
// neighbour lookup. Two copies of this comparator would drift the moment one
// side changes.
static void sort_shows(std::vector<Catalog::ShowInfo> &shows) {
    std::sort(shows.begin(), shows.end(),
              [](const Catalog::ShowInfo &a, const Catalog::ShowInfo &b) {
                  if (a.any_continue != b.any_continue)
                      return a.any_continue;
                  if (a.any_continue && a.last_played != b.last_played)
                      return a.last_played > b.last_played;
                  return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
              });
}

void Ui::layout() {
    cards_.clear();
    visible_.clear();
    tabs_.clear();
    headers_.clear();
    section_names_.clear();
    section_counts_.clear();
    section_colours_.clear();

    if (w_ <= 0) return;
    // How many cards fit between the margins. At this width: 154 px cards and
    // a 19 px gap give 10 columns in the 1824 px body.
    columns_ = std::max(2, (w_ - MARGIN * 2 + GAP) / (CARD_W + GAP));
    // FILL THE ROW. The card width is fixed, so the leftover space (113 design
    // px at this width — 226 at 4K) used to land entirely on the RIGHT and read
    // as an off-centre tileset. The extra goes into the GAPS, and the couple of
    // pixels left after integer division are split evenly: the margins stay at
    // MARGIN, which is what the section headers use.
    gap_ = GAP;
    if (columns_ > 1) {
        const int avail = w_ - MARGIN * 2;
        const int g = (avail - columns_ * CARD_W) / (columns_ - 1);
        if (g > gap_) gap_ = g;
    }
    {
        const int used = columns_ * CARD_W + (columns_ - 1) * gap_;
        grid_x0_ = MARGIN + std::max(0, (w_ - MARGIN * 2 - used) / 2);
    }

    // The selection footer was retired (its actions live on the page), so the
    // content runs to the bottom margin. Kept as a variable because the body
    // extent is computed from it in one place.
    footer_h_ = 0;
    body_top_ = CHROME_TOP + TABSTRIP_H + 8;
    body_bottom_ = h_ - CHROME_BOT - footer_h_;

    // Each level is a list of sections of cards.
    struct Section {
        std::string name;
        int colour = 1;
        // A SHELF is one row that slides sideways; a grid wraps into as many
        // rows as it needs. CONTINUE and WATCHED are short by nature and read
        // as shelves; NEW is the browsing surface (268 titles here) and has to
        // wrap, or reaching anything past the seventh poster would mean
        // scrolling sideways through the whole library.
        bool shelf = false;
        std::vector<UiCard> cards;
    };
    std::vector<Section> secs;

    auto add_section = [&](const char *name, int colour, bool shelf) {
        Section s;
        s.name = name;
        s.colour = colour;
        s.shelf = shelf;
        secs.push_back(s);
        return secs.size() - 1;
    };

    if (view_ == 1 && tv_show_.empty()) {
        // SHOWS: CONTINUE (in progress) then everything else.
        int cont = add_section("CONTINUE", 0, true);
        int all = add_section("NEW", 1, false);
        auto shows = catalog_->shows();
        sort_shows(shows);
        for (auto &s : shows) {
            // A show whose episodes live on a source that is gone is not
            // offered. One episode is the witness: a show spanning two roots
            // is not a thing this library produces.
            if (s.first && offline_path(s.first->path)) continue;
            UiCard c;
            c.kind = UiCard::SHOW;
            c.title = s.name;
            char sub[64];
            snprintf(sub, sizeof sub, "%d season%s · %d episode%s", s.seasons,
                     s.seasons == 1 ? "" : "s", s.episodes,
                     s.episodes == 1 ? "" : "s");
            c.subtitle = sub;
            c.art = Catalog::show_art_key(s.name);
            c.facts_path = s.first ? s.first->path : "";
            char chip[40];
            if (s.seasons > 1)
                snprintf(chip, sizeof chip, "%d SEASONS", s.seasons);
            else
                snprintf(chip, sizeof chip, "%d EPISODES", s.episodes);
            c.chip = chip;
            secs[s.any_continue ? cont : all].cards.push_back(c);
        }
    } else if (view_ == 1 && tv_season_ == 0) {
        int seasons = add_section("SEASONS", 1, false);
        for (int season : catalog_->seasons(tv_show_)) {
            UiCard c;
            c.kind = UiCard::SEASON;
            c.season = season;
            c.title = "Season " + std::to_string(season);
            char sub[48];
            int n = (int)catalog_->episodes(tv_show_, season).size();
            snprintf(sub, sizeof sub, "%d episode%s", n, n == 1 ? "" : "s");
            c.subtitle = sub;
            c.art = Catalog::show_art_key(tv_show_);
            c.chip = sub;
            auto eps = catalog_->episodes(tv_show_, season);
            c.facts_path = eps.empty() ? "" : eps.front()->path;
            secs[seasons].cards.push_back(c);
        }
    } else if (view_ == 1) {
        // Episode view: one full-width detail row per episode (2.1.0 epList).
        columns_ = 1;
        int y = body_top_ + 4;
        for (auto *i : catalog_->episodes(tv_show_, tv_season_)) {
            if (offline_path(i->path)) continue;
            UiCard c;
            c.kind = UiCard::ITEM;
            c.item = i;
            c.art = Catalog::show_art_key(tv_show_);   // parent series poster
            c.facts_path = i->path;
            c.row = true;
            Catalog::EpisodeParts ep;
            Catalog::parse_episode(i->title, ep);
            c.title = ep.name.empty() ? "Episode " + std::to_string(ep.episode)
                                      : ep.name;
            c.x = MARGIN;
            c.y = y;
            c.w = w_ - MARGIN * 2;
            c.h = ROW_H;
            cards_.push_back(c);
            visible_.push_back(i);
            y += ROW_H + ROW_GAP;
        }
        content_h_ = y + 40;
        int max_scroll = std::max(0, content_h_ - (body_bottom_ - body_top_));
        scroll_ = std::max(0, std::min(scroll_, max_scroll));
        return;
    } else {
        // Movies / folders / episodes of one season.
        std::vector<const Item *> rows;
        if (view_ == 1)
            rows = catalog_->episodes(tv_show_, tv_season_);
        else if (view_ == 0) {
            rows = catalog_->section_new();
            std::vector<const Item *> more = catalog_->section_continue();
            for (auto *i : more)
                if (!Catalog::is_episode(i->title)) rows.push_back(i);
        } else {
            for (auto &i : catalog_->items()) rows.push_back(&i);
        }
        if (view_ == 0)
            std::sort(rows.begin(), rows.end(),
                      [](const Item *a, const Item *b) {
                          return strcasecmp(a->title.c_str(), b->title.c_str()) < 0;
                      });

        int cont = add_section("CONTINUE", 0, true);
        int fresh = add_section("NEW", 1, false);
        for (auto *i : rows) {
            if (view_ != 1 && Catalog::is_episode(i->title)) continue;
            if (offline_path(i->path)) continue;   // source is gone right now
            UiCard c;
            c.kind = UiCard::ITEM;
            c.item = i;
            c.art = i->path;
            if (view_ == 1) {
                Catalog::EpisodeParts ep;
                Catalog::parse_episode(i->title, ep);
                c.title = ep.name.empty() ? i->title : ep.name;
                char sub[96];
                if (i->pos > 5)
                    snprintf(sub, sizeof sub, "S%02dE%02d · %s left", ep.season,
                             ep.episode,
                             Catalog::clock_text(i->duration - i->pos).c_str());
                else
                    snprintf(sub, sizeof sub, "S%02dE%02d", ep.season,
                             ep.episode);
                c.subtitle = sub;
            } else {
                c.title = i->title;
            }
            if (i->pos > Catalog::kContinueAfterSec)
                secs[cont].cards.push_back(c);
            else
                secs[fresh].cards.push_back(c);
        }
        // Continue is ordered by recency, everything else alphabetically.
        if (view_ == 0) {
            std::sort(secs[cont].cards.begin(), secs[cont].cards.end(),
                      [](const UiCard &a, const UiCard &b) {
                          return a.item->last_played > b.item->last_played;
                      });
        }
        // Keep catalog order (alphabetical / episode number) inside sections.
        if (view_ == 1) {
            auto order = [](const UiCard &a, const UiCard &b) {
                Catalog::EpisodeParts ea, eb;
                Catalog::parse_episode(a.item->title, ea);
                Catalog::parse_episode(b.item->title, eb);
                return ea.episode < eb.episode;
            };
            std::sort(secs[cont].cards.begin(), secs[cont].cards.end(), order);
            std::sort(secs[fresh].cards.begin(), secs[fresh].cards.end(), order);
        }
    }

    int y = body_top_ + 4;
    int visible_index = 0;
    for (size_t s = 0; s < secs.size(); s++) {
        auto &sec = secs[s];
        // AN EMPTY SECTION IS NOT A PLACE. A library with nothing in progress
        // and nothing finished opens straight into the grid instead of showing
        // two headings with nothing under them.
        if (sec.cards.empty()) continue;
        int collapse_index = (int)(s < 3 ? s : 1);
        bool open = !collapsed_[collapse_index];

        Hit h;
        h.kind = Hit::SECTION;
        h.index = collapse_index;
        h.x = 0; h.y = y; h.w = w_; h.h = HEADER_H;
        headers_.push_back(h);
        section_names_.push_back(sec.name);
        section_counts_.push_back((int)sec.cards.size());
        section_colours_.push_back(sec.colour);

        if (open) {
            int shown = (int)std::min<size_t>(sec.cards.size(), MAX_CARDS);
            if (sec.shelf) {
                // One row that slides. Every card is laid out (navigation and
                // the focus ring need to reach them); the body clip hides the
                // ones outside the window, and the row is shifted by
                // move_selection when the cursor walks past an edge.
                int &shift = shelf_shift_[s < 4 ? s : 1];
                const int maxShift = std::max(0, shown - columns_);
                shift = std::max(0, std::min(shift, maxShift));
                for (int i = 0; i < shown; i++) {
                    UiCard c = sec.cards[i];
                    c.x = grid_x0_ + (i - shift) * (CARD_W + gap_);
                    c.y = y + HEADER_H + HEADER_GAP;
                    c.w = CARD_W;
                    c.h = CARD_H;
                    c.sec = (int)s;
                    c.ord = i;
                    c.shelf = true;
                    cards_.push_back(c);
                    if (c.kind == UiCard::ITEM) visible_.push_back(c.item);
                    visible_index++;
                }
                y += HEADER_H + HEADER_GAP + CARD_H + 10;
            } else {
                for (int i = 0; i < shown; i++) {
                    UiCard c = sec.cards[i];
                    c.x = grid_x0_ + (i % columns_) * (CARD_W + gap_);
                    c.y = y + HEADER_H + HEADER_GAP + (i / columns_) * (CARD_H + GAP);
                    c.w = CARD_W;
                    c.h = CARD_H;
                    c.sec = (int)s;
                    c.ord = i;
                    cards_.push_back(c);
                    if (c.kind == UiCard::ITEM) visible_.push_back(c.item);
                    visible_index++;
                }
                int rows = (shown + columns_ - 1) / columns_;
                y += HEADER_H + HEADER_GAP + rows * (CARD_H + GAP) + 10;
            }
        } else {
            // A collapsed shelf still shows its heading only.
            y += HEADER_H;
        }
    }
    content_h_ = y + 40;
    int max_scroll = std::max(0, content_h_ - (body_bottom_ - body_top_));
    scroll_ = std::max(0, std::min(scroll_, max_scroll));
}

int Ui::card_index_of_selection() const {
    if (selected_)
        for (size_t i = 0; i < cards_.size(); i++)
            if (cards_[i].kind == UiCard::ITEM && cards_[i].item == selected_)
                return (int)i;
    if (sel_card_ >= 0 && sel_card_ < (int)cards_.size()) return sel_card_;
    return -1;
}

// Longest matching library root: a root may itself live inside another one.
const Ui::UiSource *Ui::source_for(const std::string &path) const {
    const UiSource *best = nullptr;
    for (const auto &s : sources_) {
        if (s.prefix.empty()) continue;
        const bool under =
            path == s.prefix ||
            (path.size() > s.prefix.size() &&
             path.compare(0, s.prefix.size(), s.prefix) == 0 &&
             (s.prefix.back() == '/' || path[s.prefix.size()] == '/'));
        if (under && (!best || s.prefix.size() > best->prefix.size())) best = &s;
    }
    return best;
}

// A path under a root that is unreachable RIGHT NOW. The row keeps existing;
// the card is simply not laid out (see set_offline_prefixes).
bool Ui::offline_path(const std::string &path) const {
    for (const auto &p : offline_) {
        if (p.empty()) continue;
        if (path == p) return true;
        if (path.size() > p.size() && path.compare(0, p.size(), p) == 0 &&
            (p.back() == '/' || path[p.size()] == '/'))
            return true;
    }
    return false;
}

void Ui::scroll_by(int pixels) {
    scroll_ += pixels;
    layout();
}

// ---- selection by identity ------------------------------------------------
// Moving the cursor from outside (after playback) needs to land on a card the
// caller names, not on an index: the grid is rebuilt and re-sorted on every
// return.

bool Ui::select_path(const std::string &path) {
    if (path.empty()) return false;
    for (size_t i = 0; i < cards_.size(); i++) {
        const UiCard &c = cards_[i];
        if (c.kind == UiCard::ITEM && c.item && c.item->path == path) {
            selected_ = c.item;
            sel_card_ = -1;
            layout();
            return true;
        }
    }
    fprintf(stderr, "ui: select_path miss (%zu cards): %s\n", cards_.size(),
            path.c_str());
    return false;
}

bool Ui::select_show(const std::string &name) {
    if (name.empty()) return false;
    for (size_t i = 0; i < cards_.size(); i++) {
        const UiCard &c = cards_[i];
        if (c.kind == UiCard::SHOW && c.title == name) {
            selected_ = nullptr;
            sel_card_ = (int)i;
            layout();
            return true;
        }
    }
    return false;
}

bool Ui::select_season(int season) {
    for (size_t i = 0; i < cards_.size(); i++) {
        const UiCard &c = cards_[i];
        if (c.kind == UiCard::SEASON && c.season == season) {
            selected_ = nullptr;
            sel_card_ = (int)i;
            layout();
            return true;
        }
    }
    return false;
}

void Ui::select_first() {
    if (cards_.empty()) return;
    if (cards_[0].kind == UiCard::ITEM) {
        selected_ = cards_[0].item;
        sel_card_ = -1;
    } else {
        selected_ = nullptr;
        sel_card_ = 0;
    }
    layout();
}

void Ui::select_resume_episode(const std::string &show, int season) {
    const auto eps = catalog_->episodes(show, season);
    const Item *pick = nullptr;
    for (const Item *e : eps)                 // continue what was started
        if (e->pos > 0) { pick = e; break; }
    if (!pick)
        for (const Item *e : eps)             // else the next never played
            if (e->last_played <= 0) { pick = e; break; }
    if (!pick && !eps.empty()) pick = eps.front();   // else the first
    if (pick) {
        // A miss means the resume episode is not in the laid-out list (a
        // filtered/hidden card) — say so once instead of failing silently.
        if (!select_path(pick->path))
            fprintf(stderr, "ui: resume %s S%d: pick not in the grid\n",
                    show.c_str(), season);
    } else if (eps.empty()) {
        fprintf(stderr, "ui: resume %s S%d: no episodes\n", show.c_str(),
                season);
    }
}

void Ui::select_resume_season(const std::string &show) {
    const auto ss = catalog_->seasons(show);
    if (ss.empty()) return;
    int pick = 0;
    for (int s : ss) {                        // season holding the resume episode
        for (const Item *e : catalog_->episodes(show, s))
            if (e->pos > 0) { pick = s; break; }
        if (pick) break;
    }
    if (!pick)
        for (int s : ss) {                    // else the first with anything left
            for (const Item *e : catalog_->episodes(show, s))
                if (e->last_played <= 0) { pick = s; break; }
            if (pick) break;
        }
    if (!pick) pick = ss.front();
    select_season(pick);
}

std::string Ui::next_movie_path(const std::string &path) const {
    if (cards_.empty()) return "";
    int cur = -1;
    for (size_t i = 0; i < cards_.size(); i++)
        if (cards_[i].kind == UiCard::ITEM && cards_[i].item &&
            cards_[i].item->path == path) { cur = (int)i; break; }
    if (cur < 0) return "";
    // The displayed order, wrapping: the last movie answers with the first.
    for (size_t k = 1; k <= cards_.size(); k++) {
        const UiCard &c = cards_[(cur + k) % cards_.size()];
        if (c.kind == UiCard::ITEM && c.item &&
            !Catalog::is_episode(c.item->title))
            return c.item->path;
    }
    return "";
}

std::string Ui::next_show_name(const std::string &show) const {
    auto shows = catalog_->shows();
    sort_shows(shows);
    if (shows.empty()) return "";
    int cur = -1;
    for (size_t i = 0; i < shows.size(); i++)
        if (!strcasecmp(shows[i].name.c_str(), show.c_str())) {
            cur = (int)i;
            break;
        }
    if (cur < 0) return shows.front().name;
    return shows[(cur + 1) % shows.size()].name;   // wraps to the first
}

int Ui::next_season(const std::string &show, int season) const {
    const auto ss = catalog_->seasons(show);
    for (size_t i = 0; i < ss.size(); i++)
        if (ss[i] == season) return (i + 1 < ss.size()) ? ss[i + 1] : 0;
    return 0;
}

void Ui::toggle_section(int index) {
    if (index < 0 || index > 2) return;
    collapsed_[index] = !collapsed_[index];
    layout();
}

void Ui::move_selection(int dx, int dy) {
    // THE TAB ROW TAKES THE FOCUS. With no pointer, UP from the first row is
    // the only way to reach Movies / TV Shows; LEFT/RIGHT moves between the
    // two places, OK commits, DOWN returns to the content.
    if (tab_focus_ >= 0) {
        if (dx != 0) {
            tab_focus_ = std::max(0, std::min(1, tab_focus_ + dx));
            layout();
            return;
        }
        if (dy > 0) {
            tab_focus_ = -1;
            if (card_index_of_selection() < 0 && !cards_.empty()) {
                if (cards_[0].kind == UiCard::ITEM) {
                    selected_ = cards_[0].item;
                    sel_card_ = -1;
                } else {
                    selected_ = nullptr;
                    sel_card_ = 0;
                }
            }
            layout();
            return;
        }
        return;   // nothing above the tabs
    }
    if (cards_.empty()) return;
    // UP from the FIRST row (a shelf, or the grid's top row when there is no
    // shelf above it) walks into the tab row.
    if (dy < 0) {
        const int index = card_index_of_selection();
        if (index >= 0) {
            int top = INT_MAX;
            for (const auto &c : cards_) top = std::min(top, c.y);
            if (cards_[index].y <= top) {
                tab_focus_ = (view_ == 1) ? 1 : 0;
                layout();
                return;
            }
        }
    }
    int index = card_index_of_selection();
    if (index < 0) {
        index = 0;
    } else {
        // Navigation follows the LAID-OUT GEOMETRY, not a flat index. A flat
        // index only works when the whole card list is one uniform grid; the
        // sections are not (CONTINUE restarts at column 0 and is shorter than
        // NEW), so `index += dy * columns_` dropped the cursor at an arbitrary
        // place in the next section instead of staying in the same column.
        //
        // Vertical: step to the NEAREST ROW in that direction, then to the card
        // in it whose centre is nearest this card's centre — that is what
        // "same column" means wherever the row starts and however long it is.
        // Horizontal: the nearest card on the SAME row.
        const UiCard &cur = cards_[index];
        const int curCx = cur.x + cur.w / 2;
        int best = -1;
        if (dy != 0) {
            int rowGap = INT_MAX;
            for (const auto &c : cards_)
                if (dy > 0 ? c.y > cur.y : c.y < cur.y)
                    rowGap = std::min(rowGap, std::abs(c.y - cur.y));
            int colGap = INT_MAX;
            for (size_t i = 0; i < cards_.size(); i++) {
                const auto &c = cards_[i];
                if (dy > 0 ? c.y <= cur.y : c.y >= cur.y) continue;
                if (std::abs(c.y - cur.y) != rowGap) continue;
                const int d = std::abs(c.x + c.w / 2 - curCx);
                if (d < colGap) {
                    colGap = d;
                    best = (int)i;
                }
            }
        } else if (dx != 0) {
            int gap = INT_MAX;
            for (size_t i = 0; i < cards_.size(); i++) {
                const auto &c = cards_[i];
                if (c.y != cur.y) continue;   // one row at a time
                if (dx > 0 ? c.x <= cur.x : c.x >= cur.x) continue;
                const int d = std::abs(c.x - cur.x);
                if (d < gap) {
                    gap = d;
                    best = (int)i;
                }
            }
        }
        if (best >= 0) index = best;
    }
    if (cards_[index].kind == UiCard::ITEM) {
        selected_ = cards_[index].item;
        sel_card_ = -1;
    } else {
        selected_ = nullptr;
        sel_card_ = index;
    }
    // A SHELF FOLLOWS THE CURSOR. The card that was just selected may sit off
    // either end of the window (the layout keeps every card of the row, which
    // is what lets the cursor leave the visible edge); slide the row so it is
    // back inside. layout() runs at the end of this function either way.
    {
        const UiCard &sel = cards_[index];
        if (sel.shelf && sel.sec >= 0 && sel.sec < 4 && columns_ > 0) {
            int &shift = shelf_shift_[sel.sec];
            if (sel.ord < shift)
                shift = sel.ord;
            else if (sel.ord >= shift + columns_)
                shift = sel.ord - columns_ + 1;
            if (shift < 0) shift = 0;
        }
    }
    for (auto &c : cards_) {
        if (c.x == 0 && c.y == 0) continue;
        bool is_sel = (c.kind == UiCard::ITEM && c.item == selected_) ||
                      (&c - &cards_[0] == sel_card_);
        if (!is_sel) continue;
        int top = c.y - body_top_;
        int bottom = c.y + (c.h ? c.h : CARD_H) - body_bottom_;
        if (scroll_ > top) scroll_ = top;
        if (scroll_ < bottom) scroll_ = bottom;
        break;
    }
    layout();
}

void Ui::paint_text(cairo_t *cr, double x, double y, double max_w,
                    const std::string &text, int px, bool bold, double r,
                    double g, double b, bool ellipsize) {
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, "Inter");
    pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
    pango_font_description_set_weight(fd, bold ? PANGO_WEIGHT_BOLD
                                               : PANGO_WEIGHT_NORMAL);
    pango_layout_set_font_description(l, fd);
    if (max_w > 0) {
        pango_layout_set_width(l, (int)(max_w * PANGO_SCALE));
        pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
        if (ellipsize) pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
    }
    pango_layout_set_text(l, text.c_str(), -1);
    cairo_set_source_rgb(cr, r, g, b);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, l);
    pango_font_description_free(fd);
    g_object_unref(l);
}

void Ui::paint_card_into(cairo_t *cr, const UiCard &card) {
    cairo_rectangle(cr, 0, 0, CARD_W, CARD_H);
    cairo_set_source_rgb(cr, 10 / 255.0, 10 / 255.0, 12 / 255.0);
    cairo_fill(cr);

    // Decode the poster at DEVICE resolution and blit it 1:1, so a 460 px card
    // holds a 460 px poster instead of a 230 px one stretched by the CTM.
    cairo_surface_t *poster = artwork_->get(
        card.art, (int)(CARD_W * k_ + 0.5), (int)(POSTER_H * k_ + 0.5));
    if (poster) {
        cairo_save(cr);
        cairo_scale(cr, 1.0 / k_, 1.0 / k_);
        cairo_set_source_surface(cr, poster, 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
    } else {
        double base[3];
        poster_colour(card.title, base);
        cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, POSTER_H);
        cairo_pattern_add_color_stop_rgb(g, 0, std::min(1.0, base[0] * 1.4),
                                         std::min(1.0, base[1] * 1.4),
                                         std::min(1.0, base[2] * 1.4));
        cairo_pattern_add_color_stop_rgb(g, 1, base[0] * 0.6, base[1] * 0.6,
                                         base[2] * 0.6);
        cairo_rectangle(cr, 0, 0, CARD_W, POSTER_H);
        cairo_set_source(cr, g);
        cairo_fill(cr);
        cairo_pattern_destroy(g);
        if (!card.title.empty()) {
            std::string letter(1, (char)toupper((unsigned char)card.title[0]));
            cairo_set_source_rgba(cr, 1, 1, 1, 0.10);
            PangoLayout *l = pango_cairo_create_layout(cr);
            PangoFontDescription *fd = pango_font_description_new();
            pango_font_description_set_family(fd, "Inter");
            pango_font_description_set_absolute_size(fd, 58 * PANGO_SCALE);
            pango_font_description_set_weight(fd, PANGO_WEIGHT_BOLD);
            pango_layout_set_font_description(l, fd);
            pango_layout_set_text(l, letter.c_str(), -1);
            int tw, th;
            pango_layout_get_pixel_size(l, &tw, &th);
            cairo_move_to(cr, (CARD_W - tw) / 2.0, (POSTER_H - th) / 2.0);
            pango_cairo_show_layout(cr, l);
            pango_font_description_free(fd);
            g_object_unref(l);
        }
    }

    std::string rating;
    if (card.kind == UiCard::ITEM && card.item) rating = card.item->imdb;
    if (rating.empty() && !card.facts_path.empty())
        rating = facts_for(card.facts_path).imdb;
    if (rating.empty() && card.kind == UiCard::ITEM && card.item)
        rating = facts_for(card.item->path).imdb;

    if (!rating.empty()) {
        // STAR + NUMBER. "IMDb" on every card repeated the same word; the
        // gold star says "rating" at a glance. Dark pill so it reads on any
        // poster; the number keeps the badge's own width so 9.6 and 6.6 look
        // like the same control.
        const int tw = text_px_width(cr, rating, 12, true);
        const int bh = 24, bw = 10 + 12 + 8 + tw + 10;
        cairo_new_path(cr);
        const double rr = bh * 0.5;
        cairo_arc(cr, 8 + rr, 8 + rr, rr, M_PI, 1.5 * M_PI);
        cairo_arc(cr, 8 + bw - rr, 8 + rr, rr, 1.5 * M_PI, 2 * M_PI);
        cairo_arc(cr, 8 + bw - rr, 8 + bh - rr, rr, 0, 0.5 * M_PI);
        cairo_arc(cr, 8 + rr, 8 + bh - rr, rr, 0.5 * M_PI, M_PI);
        cairo_close_path(cr);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.66);
        cairo_fill(cr);
        star_path(cr, 8 + 16, 8 + bh * 0.5, 7);
        cairo_set_source_rgb(cr, STAR_GOLD[0], STAR_GOLD[1], STAR_GOLD[2]);
        cairo_fill(cr);
        paint_text(cr, 8 + 28, 8 + (bh - 14) / 2.0, 0, rating, 12, true, 1, 1,
                   1, false);
    }

    // SOURCE STICKER on the poster: where this title comes from (USB, SMB, Plex…).
    // A colour, not a word — the legend lives in UI-SPEC.md. External stores
    // only: the card's own library does not need a marker on every poster.
    if (card.kind == UiCard::ITEM && card.item) {
        if (const UiSource *s = source_for(card.item->path)) {
            if (s->kind != "LOCAL") {
                const double d = 16, bx = CARD_W - 8 - d, by = 8;
                cairo_arc(cr, bx + d / 2.0, by + d / 2.0, d / 2.0, 0,
                          2 * M_PI);
                cairo_set_source_rgb(cr, s->col[0], s->col[1], s->col[2]);
                cairo_fill(cr);
                // A dark rim keeps the dot readable on a light poster.
                cairo_arc(cr, bx + d / 2.0, by + d / 2.0, d / 2.0 - 1, 0,
                          2 * M_PI);
                cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
                cairo_set_line_width(cr, 2);
                cairo_stroke(cr);
            }
        }
    }

    if (card.kind == UiCard::ITEM && card.item) {
        const Item *item = card.item;
        if (item->duration > 0 && item->pos > 0) {
            double frac = std::min(1.0, item->pos / item->duration);
            cairo_set_source_rgba(cr, 0, 0, 0, 0.47);
            cairo_rectangle(cr, 0, POSTER_H - 5, CARD_W, 5);
            cairo_fill(cr);
            // Progress is green in 2.1.0, not the selection accent.
            cairo_set_source_rgb(cr, 0.247, 0.788, 0.357);
            cairo_rectangle(cr, 0, POSTER_H - 5, CARD_W * frac, 5);
            cairo_fill(cr);
        }
    }

    // 15 design px = 30 at 4K. The 3-row card is 154 wide, so a compact
    // caption is what keeps a readable title under the poster.
    paint_text(cr, 4, POSTER_H + 7, CARD_W - 8, card_title(card.title), 15,
               true, TEXT_HI[0], TEXT_HI[1], TEXT_HI[2]);

    std::string sub = card.subtitle;
    if (sub.empty() && card.kind == UiCard::ITEM && card.item) {
        const Item *item = card.item;
        if (item->duration > 0 && item->pos > Catalog::kContinueAfterSec)
            sub = Catalog::clock_text(item->pos) + "  ·  " +
                  Catalog::clock_text(item->duration - item->pos) + " left";
        else {
            double gb = item->size / (1024.0 * 1024.0 * 1024.0);
            char buf[64];
            if (gb > 0) snprintf(buf, sizeof buf, "%.1f GB", gb);
            else snprintf(buf, sizeof buf, "New");
            sub = buf;
            // The INDEXED genre (OMDb, fetched once at scan time), so the
            // poster says what the film is without opening anything.
            if (!item->genre.empty()) sub += "  ·  " + item->genre;
        }
    }
    double sr = TEXT_MID[0], sg = TEXT_MID[1], sb = TEXT_MID[2];
    if (card.kind == UiCard::ITEM && card.item &&
        card.item->duration > 0 &&
        card.item->pos > Catalog::kContinueAfterSec) {
        sr = 0.247; sg = 0.788; sb = 0.357;   // green progress text, as in MFC
    }
    // ELLIPSIZED: a genre list must not wrap into a second line under the card.
    paint_text(cr, 4, POSTER_H + 25, CARD_W - 8, sub, 12, false, sr, sg, sb,
               true);
}

cairo_surface_t *Ui::card_surface(const UiCard &card) {
    // The ART FILE's mtime belongs in this key. This cache sits ABOVE
    // Artwork::get(), which invalidates correctly on mtime — but a card
    // rendered before the backfill fetched its poster would otherwise stay a
    // placeholder for the life of the process. That is the "posters only
    // appear after a restart" bug, and it is why this feature kept coming back.
    std::string key = card.art + "@" + card.title + "@" +
                      std::to_string(artwork_ ? artwork_->stamp(card.art) : 0);
    auto found = card_cache_.find(key);
    if (found != card_cache_.end()) return found->second;
    // Rendered at DEVICE resolution with the design CTM on top, so the poster,
    // the caption and the chip are all drawn at 4K and blitted 1:1.
    cairo_surface_t *s = cairo_image_surface_create(
        CAIRO_FORMAT_ARGB32, (int)(CARD_W * k_ + 0.5),
        (int)(CARD_H * k_ + 0.5));
    cairo_t *cr = cairo_create(s);
    cairo_scale(cr, k_, k_);
    paint_card_into(cr, card);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    // One card per title, not one per revision: drop the superseded entries
    // for THIS card, or every poster change would leave a ~1 MB surface behind.
    const std::string prefix = card.art + "@" + card.title + "@";
    for (auto it = card_cache_.begin(); it != card_cache_.end();) {
        if (it->first != key && it->first.rfind(prefix, 0) == 0) {
            if (it->second) cairo_surface_destroy(it->second);
            it = card_cache_.erase(it);
        } else {
            ++it;
        }
    }
    card_cache_[key] = s;
    return s;
}

void Ui::paint_card(cairo_t *cr, const UiCard &card) {
    // The cached card is device-sized: place it at the card's design position
    // and undo the design CTM so one surface pixel lands on one panel pixel.
    cairo_save(cr);
    cairo_translate(cr, card.x, card.y);
    cairo_scale(cr, 1.0 / k_, 1.0 / k_);
    cairo_set_source_surface(cr, card_surface(card), 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    // The chip is drawn live (not into the cached card) so hovering it can
    // highlight it: in 2.1.0 it reads as a control, not a label.
    if (!card.chip.empty()) {
        PangoLayout *l = pango_cairo_create_layout(cr);
        PangoFontDescription *fd = pango_font_description_new();
        pango_font_description_set_family(fd, "Inter");
        pango_font_description_set_absolute_size(fd, 13 * PANGO_SCALE);
        pango_font_description_set_weight(fd, PANGO_WEIGHT_BOLD);
        pango_layout_set_font_description(l, fd);
        pango_layout_set_text(l, card.chip.c_str(), -1);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(l, &tw, &th);
        pango_font_description_free(fd);
        g_object_unref(l);

        int cw = tw + 18, chh = 26;
        int cx = card.x + CARD_W - 8 - cw, cy = card.y + 8;
        bool hot = (int)(&card - cards_.data()) == hover_card_;
        if (hot)
            rgb(cr, ACCENT);
        else
            cairo_set_source_rgba(cr, 0, 0, 0, 0.72);
        cairo_rectangle(cr, cx, cy, cw, chh);
        cairo_fill(cr);
        paint_text(cr, cx + 9, cy + (chh - 14) / 2.0, 0, card.chip, 13, true, 1,
                   1, 1, false);
    }
}

const Facts &Ui::facts_for(const std::string &path) {
    auto it = facts_cache_.find(path);
    if (it != facts_cache_.end()) return it->second;
    Facts f;
    if (facts_) facts_->load(path, f);
    return facts_cache_[path] = f;
}

void Ui::paint_row(cairo_t *cr, const UiCard &card) {
    const Item *item = card.item;
    if (!item) return;
    const int x = card.x, y = card.y, w = card.w, h = card.h;
    // The row is "selected" only while the CONTENT has the focus. Walking UP
    // into the Movies / TV Shows tabs must visibly drop this highlight; the
    // selection itself is kept so DOWN returns to the same episode.
    const bool on = item == selected_ && tab_focus_ < 0;

    // Row pill: selected / hover / normal, as in the 2.1.0 episode list.
    cairo_new_sub_path(cr);
    double r = 8;
    cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
    cairo_arc(cr, x + w - r, y + r, r, 1.5 * M_PI, 2 * M_PI);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, 0.5 * M_PI);
    cairo_arc(cr, x + r, y + h - r, r, 0.5 * M_PI, M_PI);
    cairo_close_path(cr);
    if (on)
        cairo_set_source_rgb(cr, 30 / 255.0, 26 / 255.0, 24 / 255.0);
    else
        cairo_set_source_rgb(cr, 15 / 255.0, 15 / 255.0, 16 / 255.0);
    cairo_fill_preserve(cr);
    if (on) {
        rgb(cr, ACCENT);
        cairo_set_line_width(cr, 2);
        cairo_stroke(cr);
        cairo_rectangle(cr, x + 1, y + 14, 3, h - 28);
        cairo_fill(cr);
    } else {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.07);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    }

    // Thumbnail: the parent series poster, not the episode frame.
    const int tw = 78, th = 117;
    int tx = x + 8, ty = y + 8;
    cairo_surface_t *art = artwork_->get(card.art, tw, th);
    if (art) {
        cairo_set_source_surface(cr, art, tx, ty);
        cairo_paint(cr);
    } else {
        double base[3];
        poster_colour(card.title, base);
        cairo_set_source_rgb(cr, base[0], base[1], base[2]);
        cairo_rectangle(cr, tx, ty, tw, th);
        cairo_fill(cr);
    }

    const Facts &f =
        facts_for(card.facts_path.empty() ? card.art : card.facts_path);
    Catalog::EpisodeParts ep;
    Catalog::parse_episode(item->title, ep);

    int cx = tx + tw + 16;
    int right = x + w - 16;
    int cy = y + 9;

    // Tag chip + title.
    const std::string tag = "EPISODE";
    cairo_set_source_rgb(cr, ACCENT[0], ACCENT[1], ACCENT[2]);
    cairo_rectangle(cr, cx - 7, cy - 2, 62, 20);
    cairo_fill(cr);
    paint_text(cr, cx, cy, 0, tag, 10, true, 1, 1, 1, false);
    int title_right = right;
    // The rating is the INDEXED one first (filled once by the metadata pass),
    // then the legacy facts cache.
    const std::string rating = !item->imdb.empty() ? item->imdb : f.imdb;
    if (!rating.empty()) {
        // Same star badge as the posters: a repeated "IMDb" word said nothing,
        // the glyph says it once. Dark pill, gold star, the number.
        const int tw = text_px_width(cr, rating, 11, true);
        const int bw = 10 + 12 + 8 + tw + 10, bh = 20;
        const int bx = right - bw, by = cy - 1;
        cairo_new_path(cr);
        const double rr = bh * 0.5;
        cairo_arc(cr, bx + rr, by + rr, rr, M_PI, 1.5 * M_PI);
        cairo_arc(cr, bx + bw - rr, by + rr, rr, 1.5 * M_PI, 2 * M_PI);
        cairo_arc(cr, bx + bw - rr, by + bh - rr, rr, 0, 0.5 * M_PI);
        cairo_arc(cr, bx + rr, by + bh - rr, rr, 0.5 * M_PI, M_PI);
        cairo_close_path(cr);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.66);
        cairo_fill(cr);
        star_path(cr, bx + 15, by + bh * 0.5, 6);
        cairo_set_source_rgb(cr, STAR_GOLD[0], STAR_GOLD[1], STAR_GOLD[2]);
        cairo_fill(cr);
        paint_text(cr, bx + 26, by + (bh - 12) / 2.0, 0, rating, 11, true, 1, 1,
                   1, false);
        title_right = bx - 10;
    }
    paint_text(cr, cx + 68, cy, title_right - cx - 68, card.title, 15, true,
               TEXT_HI[0], TEXT_HI[1], TEXT_HI[2]);
    // SOURCE STICKER, top-right of the TITLE. A colour says where the file
    // lives (legend in UI-SPEC.md); the word "USB" on every row was noise.
    // Placed after the measured title, so truncation keeps it beside the end.
    if (const UiSource *s = source_for(item->path)) {
        int ttw = text_px_width(cr, card.title, 15, true);
        const int cap = title_right - cx - 68;
        if (ttw > cap) ttw = cap;
        cairo_arc(cr, cx + 68 + ttw + 10, cy + 7.0, 6, 0, 2 * M_PI);
        cairo_set_source_rgb(cr, s->col[0], s->col[1], s->col[2]);
        cairo_fill(cr);
    }

    char buf[256];
    // ONLY WHAT THE DATABASE KNOWS. The technical lines below this one came
    // from an ffprobe that this appliance never runs: on a 4K remux a probe is
    // seconds per title and made the library sluggish, and the shipped facts
    // cache is empty, so "probing..." / "—" were permanent placeholders.
    // Duration, size, progress and the storage source are all indexed facts;
    // an unknown duration is simply absent, never a dash.
    int at = snprintf(buf, sizeof buf, "S%02dE%02d", ep.season, ep.episode);
    if (item->duration > 0 && at > 0)
        at += snprintf(buf + at, sizeof buf - at, "  ·  %s",
                       Catalog::clock_text(item->duration).c_str());
    if (at > 0)
        at += snprintf(buf + at, sizeof buf - at, "  ·  %.1f GB",
                       item->size / (1024.0 * 1024.0 * 1024.0));
    if (at > 0 && !f.genre.empty())
        snprintf(buf + at, sizeof buf - at, "  ·  %s", f.genre.c_str());
    paint_text(cr, cx, cy + 27, right - cx, buf, 11, false, 0.72, 0.72, 0.72);

    // SYNOPSIS (the series' one line, from the indexed metadata). It fills the
    // space the probed technical lines used to leave empty. Ellipsized to ONE
    // line: a long OMDb plot must never wrap into the chip or the bar.
    const bool has_plot = !item->plot.empty();
    if (has_plot)
        paint_text(cr, cx, cy + 47, right - cx, item->plot, 11, false, 0.60,
                   0.60, 0.62, true);

    // WHERE IT LIVES. The full path answered nothing a viewer can act on; the
    // store does — USB vs a share vs the card. Colour-coded chip, same
    // The VOLUME / SHARE NAME, not the type: the colour sticker beside the title
    // already says USB/SMB/…, so repeating the word here would undo the point.
    // Dim and one line; it tells the user WHICH drive or share without a chip.
    if (const UiSource *s = source_for(item->path)) {
        if (!s->name.empty() && s->name != s->kind) {
            const int name_y = has_plot ? cy + 67 : cy + 47;
            paint_text(cr, cx, name_y + 4, right - cx, s->name, 11, false,
                       0.52, 0.52, 0.56, true);
        }
    }

    // Progress bar and status.
    int bar_y = y + h - 19;
    int bar_w = std::min(230, std::max(80, right - cx));
    cairo_set_source_rgb(cr, 0x2B / 255.0, 0x2B / 255.0, 0x2B / 255.0);
    cairo_rectangle(cr, cx, bar_y, bar_w, 5);
    cairo_fill(cr);
    int pct = item->duration > 0
                  ? (int)(item->pos / item->duration * 100)
                  : 0;
    if (pct > 0) {
        cairo_set_source_rgb(cr, 0x3F / 255.0, 0xC9 / 255.0, 0x5B / 255.0);
        cairo_rectangle(cr, cx, bar_y, bar_w * pct / 100.0, 5);
        cairo_fill(cr);
    }
    std::string status;
    if (pct > 0) status = std::to_string(pct) + "% played";
    else status = "Not started";
    if (pct > 0)
        cairo_set_source_rgb(cr, 0x3F / 255.0, 0xC9 / 255.0, 0x5B / 255.0);
    else
        cairo_set_source_rgb(cr, 0.53, 0.53, 0.53);
    paint_text(cr, cx + bar_w + 10, bar_y - 7, right - cx - bar_w - 10, status,
               11, false, pct > 0 ? 0.25 : 0.53, pct > 0 ? 0.79 : 0.53,
               pct > 0 ? 0.36 : 0.53);
}

void Ui::paint_header(cairo_t *cr, const char *name, int count, bool open,
                      int y, int colour) {
    (void)count;
    // 20 design px = 40 at 4K. A shelf heading, not a masthead: at 26 it
    // competed with the wordmark and made every section feel like a title page.
    rgb(cr, SECTION_COLOUR[colour % 3]);
    cairo_rectangle(cr, 12, y + (HEADER_H - 24) / 2, 5, 24);
    cairo_fill(cr);

    paint_text(cr, 28, y + 8, 400, name, 20, true, TEXT_HI[0], TEXT_HI[1],
               TEXT_HI[2], false);

    if (colour == 2) {
        cairo_set_source_rgb(cr, 30 / 255.0, 30 / 255.0, 30 / 255.0);
        cairo_rectangle(cr, w_ - MARGIN - 30, y + (HEADER_H - 28) / 2, 28, 28);
        cairo_fill(cr);
        cairo_set_source_rgb(cr, 70 / 255.0, 70 / 255.0, 70 / 255.0);
        cairo_set_line_width(cr, 1);
        cairo_rectangle(cr, w_ - MARGIN - 30, y + (HEADER_H - 28) / 2, 28, 28);
        cairo_stroke(cr);
        paint_text(cr, w_ - MARGIN - 22, y + 8, 24, open ? "−" : "+", 20, true,
                   0.867, 0.867, 0.867, false);
    }

    cairo_set_source_rgb(cr, BORDER[0], BORDER[1], BORDER[2]);
    cairo_rectangle(cr, 0, y + HEADER_H - 1, w_, 1);
    cairo_fill(cr);
}

void Ui::paint_top(cairo_t *cr) {
    // TWO PLACES, NOT THREE. "Folders" was a filesystem view of the library —
    // a maintainer's tool, and the owner's decision is that folder browsing
    // moves to the page. What is left are the two things a person looks for:
    // films and series. They sit BELOW the wordmark's weight on purpose: at
    // 34 design px they read as a second logo next to "Unplugged"; 22 keeps
    // them navigation, not identity.
    tabs_.clear();
    const char *names[2] = {"Movies", "TV Shows"};
    // IN THE TOP BAR. The tabs are the first thing on the row: navigation
    // before identity, and the strip they used to occupy now belongs to the
    // poster grid.
    const int tab_px = 22;             // 44 at 4K; the wordmark is 60
    int x = MARGIN;
    int y = (CHROME_TOP - tab_px) / 2 - 4;
    for (int i = 0; i < 2; i++) {
        bool active = i == view_;
        bool focused = tab_focus_ == i;
        // ONE MARKER, ONE OWNER. The rule under the tab is the marker: it sits
        // under the ACTIVE tab while the content has the focus, and follows
        // the FOCUS when the tab row takes it. Drawing two at once read as two
        // active tabs.
        const bool marked = (tab_focus_ >= 0) ? focused : active;
        // MEASURE WITH THE WEIGHT THAT PAINTS. The width used to be measured
        // with `active` while the text was painted with `marked`. Moving the
        // focus onto the other tab painted BOLD "TV Shows" into a regular-
        // weight box; Pango wrapped at that width and the label spilled onto
        // two lines out of the rule (reported 2026-11-26).
        int tw = text_px_width(cr, names[i], tab_px, marked);
        const double rule_y = y + tab_px + 10;
        const double rule_h = 4;
        if (marked) {
            // THE BLOOM BELONGS TO THE RULE, NOT THE TEXT. A halo behind the
            // label read as a second plate and washed the word; the light
            // should come off the accent rule itself. Three nested rounded
            // bars (Cairo has no blur) centred on the rule build the glow, and
            // the solid rule is drawn on top of them below. The FOCUSED tab
            // burns brighter than the merely-active one.
            const double pad[3] = {9.0, 5.0, 2.0};
            const double peak = focused ? 0.24 : 0.14;
            for (int k = 0; k < 3; k++) {
                const double p = pad[k];
                const double rx = x - p, ry = rule_y - p;
                const double rw = tw + p * 2, rh = rule_h + p * 2;
                const double rad = rh * 0.5;
                cairo_new_path(cr);
                cairo_arc(cr, rx + rad, ry + rad, rad, M_PI, 1.5 * M_PI);
                cairo_arc(cr, rx + rw - rad, ry + rad, rad,
                          1.5 * M_PI, 2 * M_PI);
                cairo_arc(cr, rx + rw - rad, ry + rh - rad, rad,
                          0, 0.5 * M_PI);
                cairo_arc(cr, rx + rad, ry + rh - rad, rad,
                          0.5 * M_PI, M_PI);
                cairo_close_path(cr);
                cairo_set_source_rgba(cr, ACCENT[0], ACCENT[1], ACCENT[2],
                                      peak * (0.40 + 0.22 * k));
                cairo_fill(cr);
            }
        }
        paint_text(cr, x, y, tw + 8, names[i], tab_px, marked,
                   marked ? TEXT_HI[0] : TEXT_MID[0],
                   marked ? TEXT_HI[1] : TEXT_MID[1],
                   marked ? TEXT_HI[2] : TEXT_MID[2], false);
        if (marked) {
            rgb(cr, ACCENT);
            cairo_rectangle(cr, x, rule_y, tw, rule_h);
            cairo_fill(cr);
        }
        TabRect t;
        t.label = names[i];
        t.x = x - 8; t.y = y - 8; t.w = tw + 16; t.h = tab_px + 26;
        tabs_.push_back(t);
        x += tw + 36;
    }

    // Breadcrumb while inside a show or a season. Every level above the
    // current one is a control, as in 2.1.0.
    //
    // IT STOPS AT THE WORDMARK. The trail used to be drawn straight through the
    // centred brand ("Season 3" over "Unplugged"). Its budget is the space
    // between the tabs and the wordmark's left edge; when the full trail does
    // not fit, the redundant root goes first (the selected tab already says
    // "TV Shows") and then the show name is ellipsized.
    crumbs_.clear();
    if (view_ == 1 && (!tv_show_.empty() || tv_season_ > 0)) {
        const int crumb_px = 22;
        const int arrow_gap = 18, arrow_w = 28;
        // The brand block, as paint() centres it (logo assumed present: it
        // ships with the app; if it were missing the budget is only stricter).
        const int brand_px = 30, ver_px = 18, logo_w = 60;
        const int title_w = text_px_width(cr, "Unplugged", brand_px, true);
        const int ver_w = appVer_.empty()
                              ? 0
                              : 18 + text_px_width(cr, appVer_, ver_px, false);
        const int block_w = logo_w + title_w + ver_w;
        const int limit = (w_ - block_w) / 2 - 24;
        int bx = x + 24;
        auto seg_w = [&](const std::string &s, bool cur) {
            return text_px_width(cr, s, crumb_px, cur);
        };
        auto arrow = [&]() {
            bx += arrow_gap;
            paint_text(cr, bx, y + 8, 60, "›", crumb_px, false, TEXT_MID[0],
                       TEXT_MID[1], TEXT_MID[2], false);
            bx += arrow_w;
        };
        auto segment = [&](std::string text, int index, bool current, int maxw) {
            int tw = seg_w(text, current);
            if (maxw > 0 && tw > maxw) {
                // Ellipsize one character at a time until "…" fits.
                while (!text.empty()) {
                    text.pop_back();
                    std::string t = text + "…";
                    tw = seg_w(t, current);
                    if (tw <= maxw) { text = t; break; }
                }
            }
            if (current)
                paint_text(cr, bx, y + 8, tw + 12, text, crumb_px, true,
                           TEXT_HI[0], TEXT_HI[1], TEXT_HI[2], false);
            else
                paint_text(cr, bx, y + 8, tw + 12, text, crumb_px, false,
                           TEXT_MID[0], TEXT_MID[1], TEXT_MID[2], false);
            if (index >= 0) {
                Hit h;
                h.kind = Hit::BREADCRUMB;
                h.index = index;
                h.x = bx - 6;
                h.y = y;
                h.w = tw + 12;
                h.h = 48;
                crumbs_.push_back(h);
            }
            bx += tw;
        };
        const std::string season =
            tv_season_ > 0 ? "Season " + std::to_string(tv_season_) : "";
        const bool show_cur = tv_season_ == 0;
        const int need_full =
            seg_w("TV Shows", false) + arrow_gap + arrow_w + seg_w(tv_show_, show_cur) +
            (season.empty() ? 0 : arrow_gap + arrow_w + seg_w(season, true));
        if (x + 24 + need_full <= limit) {
            segment("TV Shows", 0, false, 0);
            arrow();
        }
        const int reserve =
            season.empty() ? 0 : arrow_gap + arrow_w + seg_w(season, true);
        segment(tv_show_, 1, show_cur,
                std::max(60, (limit - bx) - reserve));
        if (!season.empty()) {
            arrow();
            // No hit: the season is the CURRENT level (the old code drew it as
            // plain text, and a breadcrumb click must not target itself).
            segment(season, -1, true, std::max(0, limit - bx));
        }
    }

    // No RESCAN and no FOLDERS on the panel: both are maintenance jobs and both
    // belong to the page. The "N titles" counter went with them — it answered a
    // question nobody asks from the sofa.
}

void Ui::cycle_preset() {
    static const char *presets[] = {"Default", "Cinema", "Sports", "Night"};
    for (size_t i = 0; i < 4; i++)
        if (preset_ == presets[i]) {
            preset_ = presets[(i + 1) % 4];
            return;
        }
    preset_ = "Default";
}

void Ui::set_playback(double pos, double dur, bool paused, bool media) {
    pos_ = pos;
    dur_ = dur;
    paused_ = paused;
    media_ = media;
}

double Ui::seek_target(int x) const {
    if (dur_ <= 0 || seek_.w <= 0) return 0;
    double f = (double)(x - seek_.x) / seek_.w;
    f = std::max(0.0, std::min(1.0, f));
    return f * dur_;
}

namespace {
struct RowDef {
    const char *key;
    const char *label;
    const char *const *opts;
    int n;
    int def;
    bool enabled;
    const char *note;
};
struct PageDef {
    const char *name;
    const char *glyph;     // 2.1.0 uses tinted symbol glyphs, not line icons
    double tint[3];
    const RowDef *rows;
    int n;
};

const char *kCurve[] = {"Unplugged", "GT7 Adapt"};
const char *kNits[] = {"100", "120", "150", "200"};
const char *kTrim[] = {"-4", "-2", "0", "+2", "+4"};
const char *kTM[] = {"Auto", "Hable", "Spline", "GT7 Adapt"};
const char *kPrim[] = {"bt.709", "bt.2020"};
const char *kTrc[] = {"bt.1886", "srgb"};
const char *kPeak[] = {"100", "203", "400"};
const char *kOnOff[] = {"Off", "On"};

const RowDef kPlayback[] = {
    {"toneCurve", "Tone curve", kCurve, 2, 0, true, nullptr},
    {"sdrNits", "SDR nits", kNits, 4, 1, true, nullptr},
    {"exposure", "Exposure", kTrim, 5, 2, true, nullptr},
    {"shadow", "Shadow detail", kTrim, 5, 2, true, nullptr},
    {"contrast", "Contrast", kTrim, 5, 2, true, nullptr},
};
const RowDef kHdr[] = {
    {"tone-mapping", "Tone mapping", kTM, 4, 0, true, nullptr},
    {"target-prim", "Target primaries", kPrim, 2, 0, true, nullptr},
    {"target-trc", "Target transfer", kTrc, 2, 0, true, nullptr},
    {"target-peak", "Peak nits", kPeak, 3, 0, true, nullptr},
};
const RowDef kZion[] = {
    {"zion.enable", "Zion ML grade", kOnOff, 2, 0, false,
     "not available in this build"},
    {"zion.model", "Grade model", kOnOff, 2, 0, false,
     "not available in this build"},
};
const RowDef kOutput[] = {
    {"output.hdr", "HDR passthrough", kOnOff, 2, 0, false,
     "tone-mapped SDR output only"},
    {"output.mode", "Output mode", kOnOff, 2, 0, false,
     "renderer-owned"},
};
const RowDef kSystem[] = {
    {"system.version", "Version", nullptr, 0, 0, false, "2.1.0 (cm3588)"},
    {"system.preset", "Active preset", nullptr, 0, 0, false, nullptr},
};

const RowDef kSource[] = {
    {"source.input", "Input", kOnOff, 2, 0, false,
     "live capture is not in this build"},
    {"source.device", "Capture device", nullptr, 0, 0, false, "HDMI RX not wired"},
    {"source.edid", "EDID", nullptr, 0, 0, false, "HDMI RX not wired"},
};

// Glyph, label and tint transcribed from native_ui.cpp groups[] (2.1.0).
const PageDef kPages[] = {
    {"PLAYBACK", "▶", {0x8A / 255.0, 0x7C / 255.0, 0xD8 / 255.0},
     kPlayback, 5},
    {"SOURCE", "◈", {0x5B / 255.0, 0x8F / 255.0, 0xD0 / 255.0},
     kSource, 3},
    {"HDR", "◑", {0xC8 / 255.0, 0xA0 / 255.0, 0x30 / 255.0}, kHdr, 4},
    {"ZION", "✦", {0xC8 / 255.0, 0x70 / 255.0, 0x40 / 255.0}, kZion, 2},
    {"OUTPUT", "▣", {0x4C / 255.0, 0xAF / 255.0, 0x78 / 255.0}, kOutput, 2},
    {"SYSTEM", "≡", {0x90 / 255.0, 0x90 / 255.0, 0x90 / 255.0},
     kSystem, 2},
};
const int kPageCount = 6;

// Rows that need a spoken explanation. The text is painted under the row (not
// in its label, which the panel truncates), so a workaround can say why it
// exists without overloading the control's name.
struct RowHint {
    const char *key;
    const char *text;
};
const RowHint kRowHints[] = {
    {"out.integerRefresh",
     "Some AVRs drop HD audio at fractional refresh rates (e.g. 23.976, "
     "29.97, 59.94); integer output refresh rates address audio dropouts on "
     "this platform."},
};
const char *row_hint(const char *key) {
    if (!key || !*key) return nullptr;
    for (const RowHint &h : kRowHints)
        if (!strcmp(h.key, key)) return h.text;
    return nullptr;
}

}  // namespace

// ---- the real 2.1.0 row table -------------------------------------------
int Ui::current_curve() const {
    auto it = opt_.find("hdr.toneMapCurve");
    return it == opt_.end() ? 7 : it->second;   // 7 = Unplugged
}

// native_ui.cpp Vis(): empty-label rows (unused SOURCE port slots), dev rows
// unless ui.showInternals, and rows whose curves mask excludes this curve.
bool Ui::row_visible(const Row210 &r) const {
    if (!r.label || !*r.label) return false;
    if (r.dev && !show_internals_) return false;
    if (r.curves && !(r.curves & (1 << current_curve()))) return false;
    return true;
}

const Row210 *Ui::row210(int group, int ordinal) const {
    int k = 0;
    for (int i = 0; i < kRows210Count; i++) {
        const Row210 &r = kRows210[i];
        if (r.group != group || !row_visible(r)) continue;
        if (k == ordinal) return &r;
        k++;
    }
    return nullptr;
}

int Ui::row210_count(int group) const {
    int k = 0;
    for (int i = 0; i < kRows210Count; i++)
        if (kRows210[i].group == group && row_visible(kRows210[i])) k++;
    return k;
}

void Ui::toggle_settings_section(int index) {
    if (index < 0 || index >= (int)painted_sections_.size()) return;
    const std::string &name = painted_sections_[index];
    if (open_section_ == name)
        open_section_.clear();
    else
        open_section_ = name;
}

std::vector<std::string> split_units(const char *s, char sep) {
    std::vector<std::string> out;
    if (!s || !*s) return out;
    std::string cur;
    for (const char *p = s; *p; ++p) {
        if (*p == sep) {
            out.push_back(cur);
            cur.clear();
        } else {
            cur += *p;
        }
    }
    out.push_back(cur);
    return out;
}

std::string option_label(const Row210 &r, int value) {
    auto labels = split_units(r.opts, '\x1f');
    auto vals = split_units(r.optvals, '|');
    for (size_t i = 0; i < labels.size() && i < vals.size(); i++)
        if (atoi(vals[i].c_str()) == value) return labels[i];
    return labels.empty() ? std::string() : labels.front();
}

int option_next(const Row210 &r, int value) {
    auto vals = split_units(r.optvals, '|');
    if (vals.empty()) return value;
    for (size_t i = 0; i < vals.size(); i++)
        if (atoi(vals[i].c_str()) == value)
            return atoi(vals[(i + 1) % vals.size()].c_str());
    return atoi(vals.front().c_str());
}
int Ui::settings_page_count() const { return kPageCount; }

std::string Ui::row_key(int page, int row) const {
    const Row210 *r = row210(page, row);
    return r ? r->key : std::string();
}

bool Ui::row_enabled(int page, int row) const {
    return row210(page, row) != nullptr;
}

std::string Ui::row_value(int page, int row) const {
    const Row210 *r = row210(page, row);
    if (!r) return std::string();
    std::string kind = r->kind;
    if (kind == "combo") {
        auto it = opt_.find(r->key);
        return option_label(*r, it == opt_.end() ? r->def : it->second);
    }
    if (kind == "bool") {
        auto it = opt_.find(r->key);
        int v = it == opt_.end() ? r->def : it->second;
        return v ? "On" : "Off";
    }
    if (kind == "slider") {
        auto it = val_.find(r->key);
        double v = it == val_.end() ? (double)r->def : it->second;
        char b[64];
        snprintf(b, sizeof b, "%.6g", v);
        return b;
    }
    if (r->key == std::string("pb.audioTrack")) {
        if (audio_names_.empty()) return "—";
        int i = std::max(0, std::min(audio_sel_, (int)audio_names_.size() - 1));
        return audio_names_[i];
    }
    if (r->key == std::string("pb.subTrack")) {
        if (sub_names_.empty()) return "—";
        int i = std::max(0, std::min(sub_sel_, (int)sub_names_.size() - 1));
        return sub_names_[i];
    }
    if (kind == "track" || kind == "subtrack") return "—";
    if (kind == "action" || kind == "button") return "";
    return "—";
}

void Ui::cycle_row(int page, int row) {
    const Row210 *r = row210(page, row);
    if (!r) return;
    std::string kind = r->kind;
    if (kind == "combo") {
        auto it = opt_.find(r->key);
        opt_[r->key] = option_next(*r, it == opt_.end() ? r->def : it->second);
    } else if (kind == "bool") {
        auto it = opt_.find(r->key);
        opt_[r->key] = (it == opt_.end() ? r->def : it->second) ? 0 : 1;
    } else if (kind == "slider") {
        auto it = val_.find(r->key);
        double v = it == val_.end() ? (double)r->def : it->second;
        double step = r->st > 0 ? r->st : 1;
        v += step;
        if (v > r->mx) v = r->mn;
        val_[r->key] = v;
    }
}

bool Ui::settings_hit(int x, int y) const {
    return settings_open_ && x >= w_ - 440 && y >= CHROME_TOP &&
           y < h_ - CHROME_BOT;
}

bool Ui::info_hit(int x, int y) const {
    return info_ && x >= 8 && x < 8 + 340 && y >= body_top_ &&
           y < body_bottom_;
}

cairo_surface_t *Ui::info_surface() {
    int ph = std::max(1, body_bottom_ - body_top_);
    cairo_surface_t *s =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 340, ph);
    cairo_t *cr = cairo_create(s);
    size_t keep = chrome_.size();
    paint_info_at(cr, 0, 0, ph);
    chrome_.resize(keep);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

void Ui::paint_info_panel(cairo_t *cr) {
    // 2.1.0: status rail sits at ox+8, not the content margin.
    paint_info_at(cr, 8, body_top_, body_bottom_ - body_top_);
}

void Ui::paint_info_at(cairo_t *cr, int px, int py, int ph) {
    const int PW = 340;   // 2.1.0 statW
    cairo_set_source_rgba(cr, 14 / 255.0, 14 / 255.0, 16 / 255.0, 0.97);
    cairo_rectangle(cr, px, py, PW, ph);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, BORDER[0], BORDER[1], BORDER[2]);
    cairo_set_line_width(cr, 1);
    cairo_rectangle(cr, px + 0.5, py + 0.5, PW - 1, ph - 1);
    cairo_stroke(cr);

    paint_text(cr, px + 16, py + 8, 0, "Live", 13, true, TEXT_HI[0],
               TEXT_HI[1], TEXT_HI[2], false);
    rgb(cr, ACCENT);
    cairo_rectangle(cr, px, py + 42, PW, 2);
    cairo_fill(cr);

    const int top = py + 50;
    // Content height, so the wheel scroll can be clamped.
    int content = 0;
    for (auto &r : status_rows_) content += r.section ? 34 : 36;
    int view = ph - 50;
    int maxs = std::max(0, content - view);
    info_scroll_ = std::max(0, std::min(info_scroll_, maxs));

    cairo_save(cr);
    cairo_rectangle(cr, px + 1, top, PW - 2, view);
    cairo_clip(cr);

    int y = top - info_scroll_;
    for (auto &r : status_rows_) {
        if (r.section) {
            paint_text(cr, px + 14, y + 6, PW - 28, r.key, 12, true,
                       ACCENT[0], ACCENT[1], ACCENT[2], false);
            y += 34;
        } else {
            paint_text(cr, px + 14, y, PW - 28, r.key, 12, false, 0.72, 0.72,
                       0.72, false);
            double c = (r.value == "—") ? 0.42 : 0.93;
            paint_text(cr, px + 14, y + 17, PW - 28, r.value, 13, false, c, c,
                       c, false);
            y += 36;
        }
    }
    cairo_restore(cr);
}

cairo_surface_t *Ui::top_surface() {
    cairo_surface_t *s =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w_, CHROME_TOP);
    cairo_t *cr = cairo_create(s);
    // paint_topbar clears the shared hit list; painting an overlay must not
    // destroy the screen-space rects the library paint installed.
    std::vector<Hit> saved = chrome_;
    paint_topbar(cr);
    chrome_ = std::move(saved);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

void Ui::clear_settings_hits() {
    chrome_.erase(std::remove_if(chrome_.begin(), chrome_.end(),
                                 [](const Hit &h) {
                                     return h.kind == Hit::SETTINGS_TAB ||
                                            h.kind == Hit::SETTINGS_ROW ||
                                            h.kind == Hit::SETTINGS_SECTION;
                                 }),
                  chrome_.end());
}

cairo_surface_t *Ui::settings_surface() {
    int ph = std::max(1, h_ - CHROME_TOP - CHROME_BOT);
    // Keep every non-settings rect; replace the settings rows with this
    // surface's, translated into screen space.
    std::vector<Hit> base;
    for (auto &h : chrome_)
        if (h.kind != Hit::SETTINGS_TAB && h.kind != Hit::SETTINGS_ROW &&
            h.kind != Hit::SETTINGS_SECTION)
            base.push_back(h);
    chrome_.clear();

    cairo_surface_t *s =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 440, ph);
    cairo_t *cr = cairo_create(s);
    paint_settings_at(cr, 0, 0, ph);
    cairo_destroy(cr);
    for (auto &h : chrome_) {
        h.x += w_ - 440;
        h.y += CHROME_TOP;
    }
    base.insert(base.end(), chrome_.begin(), chrome_.end());
    chrome_ = std::move(base);
    cairo_surface_flush(s);
    return s;
}

void Ui::paint_settings_panel(cairo_t *cr) {
    paint_settings_at(cr, w_ - 440, CHROME_TOP, h_ - CHROME_TOP - CHROME_BOT);
}

void Ui::paint_settings_at(cairo_t *cr, int px, int py, int ph) {
    const int PW = 440;    // 2.1.0 RIGHT_W
    const int RAIL = 80;   // 2.1.0 RAIL_W
    // Hover coordinates for a standalone surface offset by the panel origin.
    int mx = mouse_x_ - (w_ - 440) + px;
    int my = mouse_y_ - CHROME_TOP + py;

    cairo_set_source_rgb(cr, 0x0E / 255.0, 0x0E / 255.0, 0x10 / 255.0);
    cairo_rectangle(cr, px, py, PW, ph);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, BORDER[0], BORDER[1], BORDER[2]);
    cairo_rectangle(cr, px, py, 1, ph);
    cairo_fill(cr);

    // Icon rail.
    cairo_set_source_rgb(cr, 12 / 255.0, 12 / 255.0, 14 / 255.0);
    cairo_rectangle(cr, px, py, RAIL, ph);
    cairo_fill(cr);
    auto glyph = [&](const char *g, double cx, double cy, int px, double r,
                     double gg, double b) {
        PangoLayout *l = pango_cairo_create_layout(cr);
        PangoFontDescription *fd = pango_font_description_new();
        pango_font_description_set_family(fd, "DejaVu Sans");
        pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
        pango_font_description_set_weight(fd, PANGO_WEIGHT_BOLD);
        pango_layout_set_font_description(l, fd);
        pango_layout_set_text(l, g, -1);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(l, &tw, &th);
        cairo_set_source_rgb(cr, r, gg, b);
        cairo_move_to(cr, cx - tw / 2.0, cy - th / 2.0);
        pango_cairo_show_layout(cr, l);
        pango_font_description_free(fd);
        g_object_unref(l);
    };

    for (int i = 0; i < kPageCount; i++) {
        int ty = py + 16 + i * 78;
        bool active = i == settings_tab_;
        bool hh = mx >= px && mx < px + RAIL && my >= ty && my < ty + 70;
        if (active) {
            cairo_set_source_rgba(cr, 1, 1, 1, 0.07);
            cairo_rectangle(cr, px + 4, ty, RAIL - 8, 70);
            cairo_fill(cr);
            rgb(cr, ACCENT);
            cairo_rectangle(cr, px, ty, 3, 70);
            cairo_fill(cr);
        } else if (hh) {
            cairo_set_source_rgba(cr, 1, 1, 1, 0.04);
            cairo_rectangle(cr, px + 4, ty, RAIL - 8, 70);
            cairo_fill(cr);
        }
        // Tinted symbol face, exactly the 2.1.0 vocabulary.
        glyph(kPages[i].glyph, px + RAIL / 2.0, ty + 26, 26, kPages[i].tint[0],
              kPages[i].tint[1], kPages[i].tint[2]);
        // Label beneath, 10 px uppercase.
        {
            PangoLayout *l = pango_cairo_create_layout(cr);
            PangoFontDescription *fd = pango_font_description_new();
            pango_font_description_set_family(fd, "Inter");
            pango_font_description_set_absolute_size(fd, 12 * PANGO_SCALE);
            pango_font_description_set_weight(fd, PANGO_WEIGHT_BOLD);
            pango_layout_set_font_description(l, fd);
            pango_layout_set_text(l, kPages[i].name, -1);
            int tw = 0, th = 0;
            pango_layout_get_pixel_size(l, &tw, &th);
            if (active)
                cairo_set_source_rgb(cr, TEXT_HI[0], TEXT_HI[1], TEXT_HI[2]);
            else
                cairo_set_source_rgb(cr, TEXT_MID[0], TEXT_MID[1], TEXT_MID[2]);
            cairo_move_to(cr, px + (RAIL - tw) / 2.0, ty + 48);
            pango_cairo_show_layout(cr, l);
            pango_font_description_free(fd);
            g_object_unref(l);
        }
        Hit h;
        h.kind = Hit::SETTINGS_TAB;
        h.index = i;
        h.x = px + 4; h.y = ty; h.w = RAIL - 8; h.h = 70;
        chrome_.push_back(h);
    }

    // 2.1.0 metrics: category line 26 px, rows 40 px, label from the content
    // edge, control column at a FIXED x (234 design px) rather than flush
    // right — that is what stops the value drifting across the whole panel.
    int cx = px + RAIL + 16;              // PAD
        paint_text(cr, cx, py + 6, 0, kPages[settings_tab_].name, 12, true,
               TEXT_MID[0], TEXT_MID[1], TEXT_MID[2], false);

    // Visible sections for this tab, in table order.
    int nrows = row210_count(settings_tab_);
    std::vector<std::string> secs;
    {
        std::string last;
        for (int i = 0; i < nrows; i++) {
            const Row210 *r = row210(settings_tab_, i);
            std::string s = r->section ? r->section : "";
            if (s != last) {
                if (!s.empty()) secs.push_back(s);
                last = s;
            }
        }
    }
    // 2.1.0 accordion: one open at a time, all collapsed by default, and a
    // single-section tab is always open.
    bool multi = secs.size() > 1;
    auto section_open = [&](const std::string &s) {
        return !multi || open_section_ == s;
    };

    int content = 0;
    {
        std::string last;
        bool skip = false;
        for (int i = 0; i < nrows; i++) {
            const Row210 *r = row210(settings_tab_, i);
            std::string s = r->section ? r->section : "";
            if (s != last) {
                if (!s.empty()) {
                    content += 28;
                    skip = !section_open(s);
                }
                last = s;
            }
            if (skip) continue;
            content += 40;
            if (row_hint(r->key)) content += 46;
        }
    }
    int view = ph - 34;
    int maxs = std::max(0, content - view);
    settings_scroll_ = std::max(0, std::min(settings_scroll_, maxs));

    cairo_save(cr);
    cairo_rectangle(cr, px + RAIL, py + 34, PW - RAIL, view);
    cairo_clip(cr);

    int ry = py + 34 - settings_scroll_;
    std::string last;
    bool skip = false;
    painted_sections_.clear();
    for (int i = 0; i < nrows; i++) {
        const Row210 *r = row210(settings_tab_, i);
        std::string s = r->section ? r->section : "";
        if (s != last) {
            if (!s.empty()) {
                bool open = section_open(s);
                glyph(open ? "▼" : "▶", cx + 7, ry + 12, 11, ACCENT[0],
                      ACCENT[1], ACCENT[2]);
                paint_text(cr, cx + 18, ry + 4, PW - RAIL - 44, s, 12, true,
                           ACCENT[0], ACCENT[1], ACCENT[2], false);
                Hit hs;
                hs.kind = Hit::SETTINGS_SECTION;
                hs.index = (int)painted_sections_.size();
                hs.x = px + RAIL + 2; hs.y = ry; hs.w = PW - RAIL - 4;
                hs.h = 28;
                chrome_.push_back(hs);
                painted_sections_.push_back(s);
                ry += 28;
                skip = !open;
            }
            last = s;
        }
        if (skip) continue;
        bool hh = mx >= px + RAIL && mx < px + PW && my >= ry &&
                  my < ry + 40;
        if (hh) {
            cairo_set_source_rgba(cr, 1, 1, 1, 0.05);
            cairo_rectangle(cr, px + RAIL + 2, ry, PW - RAIL - 4, 40);
            cairo_fill(cr);
        }
        // The label column ends where THIS row's control begins — the control
    // column differs per kind (combo 210, slider at x=234, switch 46).
        std::string kind = r->kind;
        int cright = px + PW - 16;
        int control_left;
        if (kind == "combo") control_left = cright - 210;
        else if (kind == "slider") control_left = px + 234;
        else if (kind == "bool") control_left = cright - 58;
        else if (kind == "port") control_left = cright - 120;
        else control_left = cright - 160;
        int label_x = px + RAIL + 22;   // PAD + 6
        int label_w = control_left - 12 - label_x;
        if (label_w < 40) label_w = 40;
        paint_text(cr, label_x, ry + 11, label_w, r->label, 12, false, 0.88,
                   0.88, 0.88, false);
        if (kind == "bool") {
            int on = opt_.count(r->key) ? opt_[r->key] : r->def;
            double bx = cright - 46, by = ry + 9, bw = 46, bh = 22;
            if (on) {
                cairo_set_source_rgb(cr, ACCENT[0], ACCENT[1], ACCENT[2]);
            } else {
                cairo_set_source_rgb(cr, 0x22 / 255.0, 0x22 / 255.0,
                                     0x24 / 255.0);
            }
            cairo_rectangle(cr, bx, by, bw, bh);
            cairo_fill(cr);
            cairo_set_source_rgb(cr, on ? 1.0 : 0.25, on ? 1.0 : 0.25,
                                 on ? 1.0 : 0.25);
            cairo_set_line_width(cr, 1);
            cairo_rectangle(cr, bx + 0.5, by + 0.5, bw - 1, bh - 1);
            cairo_stroke(cr);
            paint_text(cr, bx + (on ? 12 : 8), by + 3, 0, on ? "ON" : "OFF",
                       13, false, on ? 0.05 : 0.55, on ? 0.05 : 0.55,
                       on ? 0.05 : 0.55, false);
        } else if (kind == "slider") {
            double v = val_.count(r->key) ? val_[r->key] : (double)r->def;
            double frac = r->mx > r->mn ? (v - r->mn) / (r->mx - r->mn) : 0;
            frac = std::max(0.0, std::min(1.0, frac));
            int gx = px + 234, gw = 132;   // 2.1.0 SliderR
            cairo_set_source_rgb(cr, 0x2B / 255.0, 0x2B / 255.0, 0x2B / 255.0);
            cairo_rectangle(cr, gx, ry + 17, gw, 4);
            cairo_fill(cr);
            cairo_set_source_rgb(cr, ACCENT[0], ACCENT[1], ACCENT[2]);
            cairo_rectangle(cr, gx, ry + 17, gw * frac, 4);
            cairo_fill(cr);
            cairo_set_source_rgb(cr, 0.9, 0.9, 0.9);
            cairo_arc(cr, gx + gw * frac, ry + 19, 5, 0, 2 * M_PI);
            cairo_fill(cr);
            char b[32];
            snprintf(b, sizeof b, "%.0f", r->mn);
            paint_text(cr, gx, ry + 24, 44, b, 12, false, 0.6, 0.6, 0.6, false);
            snprintf(b, sizeof b, "%.0f", r->mx);
            paint_text(cr, gx + gw - 44, ry + 24, 44, b, 12, false, 0.6, 0.6,
                       0.6, false);
            snprintf(b, sizeof b, "%.4g", v);
            paint_text(cr, cright - 58, ry + 11, 58, b, 13, false, 0.95, 0.95,
                       0.95, false);
        } else if (kind == "action") {
            const char *cta = "";
            std::string key = r->key;
            if (key.find("reset") != std::string::npos) cta = "Reset";
            else if (key.find("capFrame") != std::string::npos) cta = "Save…";
            else if (key.find("report") != std::string::npos) cta = "Report…";
            if (!*cta) cta = "Apply";
            paint_text(cr, cright - 120, ry + 11, 120, cta, 13, false,
                       ACCENT[0], ACCENT[1], ACCENT[2], false);
        } else if (kind == "file") {
            paint_text(cr, cright - 160, ry + 11, 160, "Set…", 13, false, 0.55,
                       0.55, 0.55, false);
        } else if (kind == "port") {
            cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
            cairo_arc(cr, px + RAIL + 14, ry + 20, 5, 0, 2 * M_PI);
            cairo_stroke(cr);
        } else if (kind == "combo" || kind == "track" || kind == "subtrack") {
            // Chevron frame, value left-aligned inside it.
            int cl = cright - 210;
            glyph("‹", cl + 7, ry + 19, 14, ACCENT[0], ACCENT[1],
                  ACCENT[2]);
            glyph("›", cright - 8, ry + 19, 14, ACCENT[0], ACCENT[1],
                  ACCENT[2]);
            std::string value = row_value(settings_tab_, i);
            paint_text(cr, cl + 18, ry + 11, 210 - 40, value, 13, false, 0.95,
                       0.95, 0.95, false);
        } else {
            std::string value = row_value(settings_tab_, i);
            if (!value.empty() && value != "—")
                paint_text(cr, cright - 160, ry + 11, 160, value, 13, false,
                           0.85, 0.85, 0.85, false);
        }
        cairo_set_source_rgba(cr, 1, 1, 1, 0.07);
        cairo_rectangle(cr, cx, ry + 39, PW - RAIL - 24, 1);
        cairo_fill(cr);
        Hit h;
        h.kind = Hit::SETTINGS_ROW;
        h.index = settings_tab_ * 100 + i;
        h.x = px + RAIL + 2; h.y = ry; h.w = PW - RAIL - 4; h.h = 40;
        chrome_.push_back(h);
        if (const char *hint = row_hint(r->key)) {
            paint_text(cr, cx, ry + 46, PW - RAIL - 24, hint, 10, false,
                       0.55, 0.55, 0.55, false);
            ry += 46;
        }
        ry += 40;
    }
    cairo_restore(cr);
}

void Ui::paint_topbar(cairo_t *cr) {
    chrome_.clear();
    cairo_set_source_rgb(cr, 0x0E / 255.0, 0x0E / 255.0, 0x10 / 255.0);
    cairo_rectangle(cr, 0, 0, w_, CHROME_TOP);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, BORDER[0], BORDER[1], BORDER[2]);
    cairo_rectangle(cr, 0, CHROME_TOP - 1, w_, 1);
    cairo_fill(cr);

    auto tw_of = [&](const std::string &s, int px, bool bold) {
        PangoLayout *l = pango_cairo_create_layout(cr);
        PangoFontDescription *fd = pango_font_description_new();
        pango_font_description_set_family(fd, "Inter");
        pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
        pango_font_description_set_weight(fd, bold ? PANGO_WEIGHT_BOLD
                                                   : PANGO_WEIGHT_NORMAL);
        pango_layout_set_font_description(l, fd);
        pango_layout_set_text(l, s.c_str(), -1);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(l, &tw, &th);
        pango_font_description_free(fd);
        g_object_unref(l);
        return tw;
    };
    // BRAND IN THE MIDDLE. The left of this bar now belongs to the view tabs, so
    // the name and the build are CENTRED: the row reads "where can I go" on the
    // left, "what is this box" in the middle, "what time is it" on the right.
    // (The 2.1.0 desktop chrome — Info, preset pill, minimise/close, Settings
    // link — has no job on this box and stays off the screen.)
    int logo_w = 0;
    if (!logo_tried_) {
        logo_tried_ = true;
        const char *home = getenv("HOME");
        std::string path = std::string(home ? home : ".") +
                           "/.unplugged_mpv/assets/unplugged-mark-64.png";
        logo_ = cairo_image_surface_create_from_png(path.c_str());
        if (logo_ && cairo_surface_status(logo_) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(logo_);
            logo_ = nullptr;
        }
    }

    const int brand_px = 30;    // 60 at 4K
    const int ver_px = 18;      // 36 at 4K
    const int logo_px = 44;     // 88 at 4K
    if (logo_) logo_w = logo_px + 16;
    const int title_w = tw_of("Unplugged", brand_px, true);
    // VERSION ONLY. The image build signature lives on the Device tab; the
    // home bar carries just the app version.
    const char *ver = appVer_.empty() ? "" : appVer_.c_str();
    const int ver_w = *ver ? tw_of(ver, ver_px, false) : 0;
    // UPDATE BADGE: the same fact the page banner carries. Only when the
    // channel has confirmed a newer signed release.
    char upd[64] = {0};
    if (!updateVer_.empty())
        snprintf(upd, sizeof upd, "[v%s Available!]", updateVer_.c_str());
    const int upd_w = *upd ? tw_of(upd, ver_px, true) : 0;
    const int block_w = logo_w + title_w + (*ver ? 18 + ver_w : 0) +
                        (*upd ? 18 + upd_w : 0);
    const int bx = (w_ - block_w) / 2;
    const int by = (CHROME_TOP - brand_px) / 2 - 3;
    if (logo_) {
        int iw = cairo_image_surface_get_width(logo_);
        int ih = cairo_image_surface_get_height(logo_);
        if (iw > 0 && ih > 0) {
            double s = (double)logo_px / (iw > ih ? iw : ih);
            cairo_save(cr);
            cairo_translate(cr, bx, (CHROME_TOP - logo_px) / 2);
            cairo_scale(cr, s, s);
            cairo_set_source_surface(cr, logo_, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
            cairo_paint(cr);
            cairo_restore(cr);
        }
    }
    paint_text(cr, bx + logo_w, by, 0, "Unplugged", brand_px, true, TEXT_HI[0],
               TEXT_HI[1], TEXT_HI[2], false);
    // "app version · image build" — the image build is what a flashed card is.
        if (*ver)
        paint_text(cr, bx + logo_w + title_w + 18, by + 8, 0, ver, ver_px, false,
                   TEXT_MID[0],
                   TEXT_MID[1], TEXT_MID[2], false);
    if (*upd) {
        const int ux = bx + logo_w + title_w + 18 + ver_w + 18;
        // Accent-coloured, so it reads as an ACTION the user can take, not a
        // second version number.
        paint_text(cr, ux, by + 8, 0, upd, ver_px, true, 0.98, 0.70, 0.30,
                   false);
    }

        // THE CLOCK, top right. Time prominent, date beneath — the corner is
        // otherwise dead space, and a room with a TV in it stops needing a
        // clock on the wall. Repainted once a minute by the library loop
        // (a static screen would otherwise freeze it).
        {
            const time_t nowT = time(nullptr);
            struct tm lt;
            localtime_r(&nowT, &lt);
            char hhmm[16], day[48];
            strftime(hhmm, sizeof hhmm, "%H:%M", &lt);
            strftime(day, sizeof day, "%a %d %b", &lt);
            const int clock_px = 34;   // 68 at 4K
            const int day_px = 20;     // 40 at 4K
            int cw = text_px_width(cr, hhmm, clock_px, true);
            int dw = text_px_width(cr, day, day_px, false);
            const int blockW = cw > dw ? cw : dw;
            // THE QR, immediately left of the clock: scanning it opens the
            // control page. Encoded once per URL (qrcodegen, MIT, vendored).
            int right = w_ - MARGIN - blockW - 24;   // where the name ends
            if (!boardUrl_.empty()) {
                if (boardUrl_ != qrUrl_ || qrSize_ <= 0) {
                    try {
                        qrcodegen::QrCode qr = qrcodegen::QrCode::encodeText(
                            boardUrl_.c_str(), qrcodegen::QrCode::Ecc::MEDIUM);
                        qrSize_ = qr.getSize();
                        qrModules_.assign((size_t)qrSize_ * (size_t)qrSize_, 0);
                        for (int y = 0; y < qrSize_; y++)
                            for (int x = 0; x < qrSize_; x++)
                                if (qr.getModule(x, y))
                                    qrModules_[(size_t)y * qrSize_ + x] = 1;
                        qrUrl_ = boardUrl_;
                    } catch (...) {
                        // Never let a banner detail take the screen down.
                        qrSize_ = 0;
                        qrModules_.clear();
                        qrUrl_ = boardUrl_;
                    }
                }
                // Integer PIXELS per module, quiet zone included: a scaled or
                // smoothed QR is a QR a camera cannot read.
                const int quiet = 2;
                int mod = 68 / (qrSize_ + 2 * quiet);
                if (mod > 4) mod = 4;
                if (mod < 1) mod = 1;
                const int side = (qrSize_ + 2 * quiet) * mod;
                const int qx = right - side;
                const int qy = (CHROME_TOP - side) / 2;
                // White plate: the bar is dark and a QR needs its contrast.
                cairo_set_source_rgb(cr, 1, 1, 1);
                cairo_rectangle(cr, qx, qy, side, side);
                cairo_fill(cr);
                cairo_set_source_rgb(cr, 0, 0, 0);
                for (int y = 0; y < qrSize_; y++)
                    for (int x = 0; x < qrSize_; x++)
                        if (qrModules_[(size_t)y * qrSize_ + x])
                            cairo_rectangle(cr, qx + (quiet + x) * mod,
                                            qy + (quiet + y) * mod, mod, mod);
                cairo_fill(cr);
                right = qx - 20;
            }
            // THE BOARD'S NAME, left of the QR (or of the clock when there is
            // no URL). "Which box is this" belongs in the corner that already
            // answers "what time is it": in a room with several of these, the
            // banner is how you tell them apart.
            if (!boardName_.empty()) {
                const int name_px = 22;   // 44 at 4K
                const int nw = text_px_width(cr, boardName_.c_str(), name_px, false);
                if (right - nw > 420)
                    paint_text(cr, right - nw, 18, 0, boardName_.c_str(),
                               name_px, false, TEXT_MID[0], TEXT_MID[1],
                               TEXT_MID[2], false);
            }
            // THE ADDRESS, under the name. DHCP moves it, and the QR encodes
            // it, but a person reading the screen wants the number itself.
            if (!boardIp_.empty()) {
                const int ip_px = 16;   // 32 at 4K
                const int iw = text_px_width(cr, boardIp_.c_str(), ip_px, false);
                if (right - iw > 420)
                    paint_text(cr, right - iw, 46, 0, boardIp_.c_str(), ip_px,
                               false, TEXT_MID[0] * 0.75, TEXT_MID[1] * 0.75,
                               TEXT_MID[2] * 0.75, false);
            }
            paint_text(cr, w_ - MARGIN - cw, 8, 0, hhmm, clock_px, true,
                       TEXT_HI[0], TEXT_HI[1], TEXT_HI[2], false);
            paint_text(cr, w_ - MARGIN - dw, 50, 0, day, day_px, false,
                       TEXT_MID[0], TEXT_MID[1], TEXT_MID[2], false);
        }
}

cairo_surface_t *Ui::transport_surface() {
    cairo_surface_t *s =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w_, CHROME_BOT);
    cairo_t *cr = cairo_create(s);
    std::vector<Hit> saved = chrome_;
    paint_bottombar_at(cr, 0);
    chrome_ = std::move(saved);   // screen-space rects come from the library
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

void Ui::paint_bottombar(cairo_t *cr) { paint_bottombar_at(cr, h_ - CHROME_BOT); }

void Ui::paint_bottombar_at(cairo_t *cr, int top) {
    cairo_set_source_rgb(cr, 0x0E / 255.0, 0x0E / 255.0, 0x10 / 255.0);
    cairo_rectangle(cr, 0, top, w_, CHROME_BOT);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, BORDER[0], BORDER[1], BORDER[2]);
    cairo_rectangle(cr, 0, top, w_, 1);
    cairo_fill(cr);

    auto tw_of = [&](const std::string &s, int px) {
        PangoLayout *l = pango_cairo_create_layout(cr);
        PangoFontDescription *fd = pango_font_description_new();
        pango_font_description_set_family(fd, "Inter");
        pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
        pango_layout_set_font_description(l, fd);
        pango_layout_set_text(l, s.c_str(), -1);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(l, &tw, &th);
        pango_font_description_free(fd);
        g_object_unref(l);
        return tw;
    };
    int my = mouse_y_ - (h_ - CHROME_BOT) + top;
    auto hot = [&](int x, int y, int w, int h) {
        return mouse_x_ >= x && mouse_x_ < x + w && my >= y &&
               my < y + h;
    };
    auto button = [&](int x, int w, int h, int icon,
                      Hit::Kind kind, bool active, bool enabled = true) {
        int y = top + (CHROME_BOT - h) / 2;
        bool hh = hot(x, y, w, h);
        if (active) {
            cairo_set_source_rgb(cr, ACCENT[0], ACCENT[1], ACCENT[2]);
            cairo_rectangle(cr, x, y, w, h);
            cairo_fill(cr);
        } else if (hh) {
            cairo_set_source_rgb(cr, 44 / 255.0, 44 / 255.0, 48 / 255.0);
            cairo_rectangle(cr, x, y, w, h);
            cairo_fill(cr);
        }
        double c = active ? 0.05 : (enabled ? 0.88 : 0.35);
        draw_icon(cr, icon, x + w / 2.0, y + h / 2.0, 16, c, c, c);
        Hit hit;
        hit.kind = kind;
        hit.x = x; hit.y = y; hit.w = w; hit.h = h;
        chrome_.push_back(hit);
        return x + w;
    };

    int cy = top + CHROME_BOT / 2;
    int x = MARGIN;

    // Restart pill.
    {
        int bw = std::max(112, tw_of("Restart", 12) + 60);
        int y = cy - 17;
        bool hh = hot(x, y, bw, 34);
        cairo_set_source_rgb(cr, hh ? 44 / 255.0 : 30 / 255.0,
                             hh ? 44 / 255.0 : 30 / 255.0,
                             hh ? 48 / 255.0 : 30 / 255.0);
        cairo_rectangle(cr, x, y, bw, 34);
        cairo_fill(cr);
        draw_icon(cr, IC_RESTART, x + 20, y + 17, 13, 0.85, 0.85, 0.85);
        paint_text(cr, x + 34, y + 9, 0, "Restart", 12, false, 0.85, 0.85,
                   0.85, false);
        Hit h;
        h.kind = Hit::BOT_RESTART;
        h.x = x; h.y = y; h.w = bw; h.h = 34;
        chrome_.push_back(h);
        x += bw + 10;
    }
    x = button(x, 34, 34, IC_VP, Hit::BOT_VP, false) + 10;
    x = button(x, 34, 34, IC_MP, Hit::BOT_MP, true) + 18;

    x = button(x, 28, 34, IC_PREV, Hit::BOT_PREV, false, media_) + 6;
    x = button(x, 28, 34, IC_REW, Hit::BOT_REW, false, media_) + 6;
    x = button(x, 28, 34, paused_ ? IC_PLAY : IC_PAUSE, Hit::BOT_PAUSE,
               false, media_) + 6;
    x = button(x, 28, 34, IC_FF, Hit::BOT_FF, false, media_) + 6;
    x = button(x, 28, 34, IC_NEXT, Hit::BOT_NEXT, false, media_) + 6;
    x = button(x, 30, 34, IC_STOP, Hit::BOT_STOP, false, media_) + 12;

    // Times and seek bar.
    char pos[32], dur[32];
    auto fmt = [](double s, char *out, size_t n) {
        int t = (int)s;
        if (t < 0) t = 0;
        if (t >= 3600) snprintf(out, n, "%d:%02d:%02d", t / 3600, (t / 60) % 60, t % 60);
        else snprintf(out, n, "%d:%02d", t / 60, t % 60);
    };
    if (media_) { fmt(pos_, pos, sizeof pos); fmt(dur_, dur, sizeof dur); }
    else { snprintf(pos, sizeof pos, "0:00"); snprintf(dur, sizeof dur, "--:--"); }
    paint_text(cr, x, cy - 9, 0, pos, 11, false, 0.75, 0.75, 0.75, false);
    int posx = x;
    x += 54;

    // Right cluster: NLS, mute, volume.
    int rx = w_ - MARGIN;
    int vol_w = 90;
    int vol_x = rx - vol_w;
    int mute_x = vol_x - 10 - 34;
    int nls_x = mute_x - 10 - 34;
    int dur_x = nls_x - 24 - 46;

    int sr = dur_x - 10;
    int sl = x;
    seek_.kind = Hit::SEEK;
    seek_.x = sl; seek_.y = cy - 10; seek_.w = sr - sl; seek_.h = 20;
    chrome_.push_back(seek_);
    cairo_set_source_rgb(cr, 0x2B / 255.0, 0x2B / 255.0, 0x2B / 255.0);
    cairo_rectangle(cr, sl, cy - 2, sr - sl, 4);
    cairo_fill(cr);
    double frac = dur_ > 0 ? std::max(0.0, std::min(1.0, pos_ / dur_)) : 0.0;
    if (frac > 0) {
        cairo_set_source_rgb(cr, ACCENT[0], ACCENT[1], ACCENT[2]);
        cairo_rectangle(cr, sl, cy - 2, (sr - sl) * frac, 4);
        cairo_fill(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_arc(cr, sl + (sr - sl) * frac, cy, 7, 0, 2 * M_PI);
        cairo_fill(cr);
    }
    paint_text(cr, dur_x, cy - 9, 0, dur, 11, false, 0.75, 0.75, 0.75, false);

    button(nls_x, 34, 34, IC_NLS, Hit::BOT_NLS, nls_);
    button(mute_x, 34, 34, IC_MUTE, Hit::BOT_MUTE, false);

    volume_.kind = Hit::VOLUME;
    volume_.x = vol_x; volume_.y = cy - 10; volume_.w = vol_w; volume_.h = 20;
    chrome_.push_back(volume_);
    cairo_set_source_rgb(cr, 0x2B / 255.0, 0x2B / 255.0, 0x2B / 255.0);
    cairo_rectangle(cr, vol_x, cy - 2, vol_w, 4);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 0x50 / 255.0, 0x50 / 255.0, 0x50 / 255.0);
    cairo_rectangle(cr, vol_x, cy - 2, vol_w * 0.75, 4);
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 0.85, 0.85, 0.85);
    cairo_arc(cr, vol_x + vol_w * 0.75, cy, 6, 0, 2 * M_PI);
    cairo_fill(cr);
    (void)posx;
}


void Ui::paint(cairo_surface_t *surface) {
    if (w_ <= 0 || !surface) return;
    cairo_t *cr = cairo_create(surface);
    // Design space -> device pixels. Everything below (and every cached card
    // surface) is authored at 1080p; this is the only place the panel size
    // enters, so geometry AND type scale together and stay sharp at 4K.
    cairo_scale(cr, k_, k_);

    cairo_set_source_rgb(cr, 10 / 255.0, 10 / 255.0, 12 / 255.0);
    cairo_paint(cr);

    paint_topbar(cr);
    paint_top(cr);

    cairo_save(cr);
    cairo_rectangle(cr, 0, body_top_, w_, body_bottom_ - body_top_);
    cairo_clip(cr);
    cairo_translate(cr, 0, -scroll_);

    for (size_t i = 0; i < headers_.size(); i++) {
        // The colour travels with the heading: empty sections are skipped, so
        // the heading index no longer identifies the section.
        int colour = i < section_colours_.size() ? section_colours_[i] : 1;
        paint_header(cr, section_names_[i].c_str(), section_counts_[i],
                     section_open(headers_[i].index), headers_[i].y, colour);
        if (section_open(headers_[i].index) && section_counts_[i] == 0)
            paint_text(cr, MARGIN, headers_[i].y + HEADER_H + 6, 400,
                       "Nothing here", 12, false, TEXT_LO[0], TEXT_LO[1],
                       TEXT_LO[2], false);
    }
    for (auto &c : cards_) {
        // A shelf keeps every card laid out so the cursor can walk past the
        // edge and slide the row. The ones left entirely outside the margin
        // are not drawn — otherwise a sliver of the previous card would show
        // in the gutter.
        if (c.shelf && (c.x + c.w <= MARGIN || c.x >= w_ - MARGIN)) continue;
        if (c.row)
            paint_row(cr, c);
        else
            paint_card(cr, c);
    }

    // Selection glow: the selected item, or the selected show/season card.
    // While the TAB ROW holds the focus the content shows no selection: the
    // accent belongs to the tab you are on, and leaving the card ring lit was
    // the "two things highlighted at once" bug on the Continue row.
    int sel_index = (tab_focus_ < 0) ? card_index_of_selection() : -1;
    for (size_t i = 0; i < cards_.size(); i++) {
        if ((int)i != sel_index) continue;
        const UiCard &c = cards_[i];
        if (c.row) break;   // the row already paints its own selection state
        const double x = c.x, y = c.y;
        // A FOCUS RING, not a hairline. At 1080p the 2 px outline was a
        // desktop affordance; on a 65" panel it is 4 device pixels and
        // disappears from the sofa. Design width 4 (8 at 4K) plus the glow.
        for (int k = 5; k >= 1; k--) {
            cairo_set_source_rgba(cr, ACCENT[0], ACCENT[1], ACCENT[2],
                                  0.05 * k);
            cairo_set_line_width(cr, k * 2.4);
            cairo_rectangle(cr, x, y, CARD_W, POSTER_H);
            cairo_stroke(cr);
        }
        rgb(cr, ACCENT);
        cairo_set_line_width(cr, 4);
        cairo_rectangle(cr, x + 2, y + 2, CARD_W - 4, POSTER_H - 4);
        cairo_stroke(cr);
        break;
    }
    cairo_restore(cr);

    // NO BOTTOM BAR. It held the selected title's metadata and two mouse-era
    // pills, "Play" and "Play From Beginning". On this box OK plays and the
    // remote owns the rest; the actions move to the page. What is left of the
    // selection is the focus ring and the card itself.

    // THE DRIVE IS A SNAPSHOT. When its power switch is off the volume is not
    // mounted but every card is still laid out from the last scan. This strip
    // is the explanation for "the title does nothing" — and it names the fix.
    if (sourceOffline_) {
        const double barH = 36;
        cairo_set_source_rgb(cr, 0.42, 0.07, 0.07);
        cairo_rectangle(cr, 0, h_ - barH, w_, barH);
        cairo_fill(cr);
        paint_text(cr, MARGIN, h_ - barH + 9, w_ - 2 * MARGIN,
                   sourceMsg_.empty()
                       ? "Media drive not available — titles are from the "
                         "last scan"
                       : sourceMsg_,
                   14, true, 0.98, 0.86, 0.55, false);
    }

    // Side panels (Info / Settings) sit above the content, under the chrome.
    if (settings_open_) paint_settings_panel(cr);
    if (info_) paint_info_panel(cr);

    // The transport chrome (Restart, play keys, volume) is a leftover from the
    // media shell: on the library screen every one of those actions is on the
    // phone, so by default it is not drawn and its space belongs to the grid.
    // set_chrome(true) brings it back for a mouse/keyboard session.
    if (chromeOn_) paint_bottombar(cr);
    cairo_destroy(cr);
}

cairo_surface_t *Ui::paint_badge(const Item *item, const Facts &facts,
                                 bool probing, int *out_w, int *out_h) {
    struct Line {
        std::string text;
        double r, g, b;
    };
    std::vector<Line> lines;

    static const double DIM[3] = {0x86 / 255.0, 0x86 / 255.0, 0x86 / 255.0};
    static const double GRAY[3] = {0xC0 / 255.0, 0xC0 / 255.0, 0xC0 / 255.0};
    static const double GREEN[3] = {0x3F / 255.0, 0xC9 / 255.0, 0x5B / 255.0};
    static const double DVP[3] = {0xB0 / 255.0, 0x8C / 255.0, 0xFF / 255.0};
    static const double HDRC[3] = {0xA8 / 255.0, 0xA8 / 255.0, 0xA8 / 255.0};
    static const double HDR10[3] = {0xE0 / 255.0, 0xB8 / 255.0, 0x50 / 255.0};
    static const double HLGC[3] = {0x4C / 255.0, 0xC9 / 255.0, 0xB0 / 255.0};

    char buf[192];
    std::string line1;
    if (item->year > 0) line1 = std::to_string(item->year);
    if (!facts.genre.empty()) {
        if (!line1.empty()) line1 += "  ·  ";
        line1 += facts.genre;
    }
    if (line1.empty()) line1 = "—";
    lines.push_back({line1, DIM[0], DIM[1], DIM[2]});

    if (probing) {
        lines.push_back({"Duration / bitrate / aspect: probing...", DIM[0], DIM[1], DIM[2]});
        lines.push_back({"HDR / gamut: probing...", DIM[0], DIM[1], DIM[2]});
        lines.push_back({"Audio: probing...", DIM[0], DIM[1], DIM[2]});
    } else {
        char dur[32] = "—";
        if (facts.duration > 0) {
            int t = (int)(facts.duration + 0.5);
            if (t >= 3600) snprintf(dur, sizeof dur, "%dh %02dm", t / 3600, (t / 60) % 60);
            else snprintf(dur, sizeof dur, "%dm", t / 60);
        }
        if (facts.bitrate > 0)
            snprintf(buf, sizeof buf, "%s  ·  %.1f Mbps  ·  %s", dur,
                     facts.bitrate / 1e6,
                     facts.ar.empty() ? "—" : facts.ar.c_str());
        else
            snprintf(buf, sizeof buf, "%s  ·  %s", dur,
                     facts.ar.empty() ? "—" : facts.ar.c_str());
        lines.push_back({buf, GRAY[0], GRAY[1], GRAY[2]});

        const double *hc = HDRC;
        if (facts.hdr == "Dolby Vision") hc = DVP;
        else if (facts.hdr == "HDR10") hc = HDR10;
        else if (facts.hdr == "HLG") hc = HLGC;
        // Name the PROFILE, not just the vendor. The library knows 5/7/8 from
        // the ffprobe cache; FEL vs MEL needs a live enhancement layer, which
        // only the player can see, so it is added there. hdr stays the category
        // so the colour choices above keep working.
        char hdrBuf[64];
        const char *hdr_txt = facts.hdr.empty() ? "—" : facts.hdr.c_str();
        if (facts.hdr == "Dolby Vision" && facts.dv_profile > 0) {
            snprintf(hdrBuf, sizeof hdrBuf, "Dolby Vision Profile %d",
                     facts.dv_profile);
            hdr_txt = hdrBuf;
        }
        const char *gam_txt = facts.gamut.empty() ? "—" : facts.gamut.c_str();
        if (facts.cll > 0)
            snprintf(buf, sizeof buf, "%s  ·  %s  ·  MaxCLL %d", hdr_txt,
                     gam_txt, facts.cll);
        else
            snprintf(buf, sizeof buf, "%s  ·  %s", hdr_txt, gam_txt);
        lines.push_back({buf, hc[0], hc[1], hc[2]});

        if (facts.dv_profile == 8) {
            snprintf(buf, sizeof buf, "Profile 8 metadata  ·  base layer %s",
                     facts.hdr.c_str());
            lines.push_back({buf, DVP[0], DVP[1], DVP[2]});
        }
        if (!facts.audio.empty()) {
            snprintf(buf, sizeof buf, "%s%s", facts.audio.c_str(),
                     facts.hd ? "  (HD)" : "");
            const double *ac = facts.hd ? GREEN : GRAY;
            lines.push_back({buf, ac[0], ac[1], ac[2]});
        } else {
            lines.push_back({"Audio: —", DIM[0], DIM[1], DIM[2]});
        }
    }
    if (item->duration > 0 && item->pos > 0) {
        int pct = (int)(item->pos / item->duration * 100);
        if (pct > 0 && pct < 100) {
            snprintf(buf, sizeof buf, "%d%% played", pct);
            lines.push_back({buf, GREEN[0], GREEN[1], GREEN[2]});
        }
    }

    cairo_surface_t *scratch =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *sm = cairo_create(scratch);
    auto measure = [&](const std::string &text, int px, bool bold) {
        PangoLayout *l = pango_cairo_create_layout(sm);
        PangoFontDescription *fd = pango_font_description_new();
        pango_font_description_set_family(fd, "Inter");
        pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
        pango_font_description_set_weight(fd, bold ? PANGO_WEIGHT_BOLD
                                                   : PANGO_WEIGHT_NORMAL);
        pango_layout_set_font_description(l, fd);
        pango_layout_set_text(l, text.c_str(), -1);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(l, &tw, &th);
        pango_font_description_free(fd);
        g_object_unref(l);
        return tw;
    };
    int maxw = measure(item->title, 13, true);
    for (auto &l : lines) maxw = std::max(maxw, measure(l.text, 11, false));
    cairo_destroy(sm);
    cairo_surface_destroy(scratch);

    int w = std::max(340, maxw + 32);
    int h = 14 + 20 + (int)lines.size() * 18 + 10;

    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(s);
    double radius = 8;
    cairo_new_sub_path(cr);
    cairo_arc(cr, radius, radius, radius, M_PI, 1.5 * M_PI);
    cairo_arc(cr, w - radius, radius, radius, 1.5 * M_PI, 2 * M_PI);
    cairo_arc(cr, w - radius, h - radius, radius, 0, 0.5 * M_PI);
    cairo_arc(cr, radius, h - radius, radius, 0.5 * M_PI, M_PI);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, 14 / 255.0, 14 / 255.0, 14 / 255.0);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 100 / 255.0, 100 / 255.0, 100 / 255.0);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);

    paint_text(cr, 16, 12, w - 32, item->title, 13, true, TEXT_HI[0],
               TEXT_HI[1], TEXT_HI[2]);
    int y = 38;
    for (auto &l : lines) {
        paint_text(cr, 16, y, w - 32, l.text, 11, false, l.r, l.g, l.b);
        y += 18;
    }
    cairo_destroy(cr);
    cairo_surface_flush(s);
    if (out_w) *out_w = w;
    if (out_h) *out_h = h;
    return s;
}

bool Ui::card_screen_rect(int card_index, int *x, int *y, int *w,
                          int *h) const {
    if (card_index < 0 || card_index >= (int)cards_.size()) return false;
    *x = cards_[card_index].x;
    *y = cards_[card_index].y - scroll_;
    *w = cards_[card_index].row ? cards_[card_index].w : CARD_W;
    *h = cards_[card_index].row ? cards_[card_index].h : POSTER_H;
    return true;
}

const UiCard *Ui::card_at(int index) const {
    if (index < 0 || index >= (int)cards_.size()) return nullptr;
    return &cards_[index];
}

Hit Ui::hit_test(int x, int y) const {
    Hit none;
    for (size_t i = 0; i < tabs_.size(); i++) {
        const auto &t = tabs_[i];
        if (x >= t.x && x < t.x + t.w && y >= t.y && y < t.y + t.h) {
            Hit h;
            h.kind = Hit::TAB;
            h.index = (int)i;
            return h;
        }
    }
    for (const auto &c : chrome_)
        if (x >= c.x && x < c.x + c.w && y >= c.y && y < c.y + c.h) return c;
    // Open side panels cover the library: nothing underneath may take hover
    // or clicks while the pointer is on the panel.
    if (info_ && x >= 8 && x < 8 + 340 && y >= body_top_ &&
        y < body_bottom_) {
        Hit h;
        h.kind = Hit::PANEL;
        return h;
    }
    if (settings_open_ && x >= w_ - 440 && y >= CHROME_TOP &&
        y < h_ - CHROME_BOT) {
        Hit h;
        h.kind = Hit::PANEL;
        return h;
    }
    for (const auto &c : crumbs_)
        if (x >= c.x && x < c.x + c.w && y >= c.y && y < c.y + c.h) return c;
    for (const Hit *b : {&folders_, &rescan_, &play_, &begin_})
        if (b->kind != Hit::NONE && x >= b->x && x < b->x + b->w &&
            y >= b->y && y < b->y + b->h)
            return *b;
    if (y < body_top_ || y >= body_bottom_) return none;
    int sy = y + scroll_;
    for (auto &h : headers_)
        if (sy >= h.y && sy < h.y + h.h) return h;
    for (size_t i = 0; i < cards_.size(); i++) {
        const UiCard &c = cards_[i];
        int cw = c.w ? c.w : CARD_W, chh = c.h ? c.h : CARD_H;
        if (x >= c.x && x < c.x + cw && sy >= c.y && sy < c.y + chh) {
            Hit h;
            h.kind = Hit::CARD;
            h.index = (int)i;
            return h;
        }
    }
    return none;
}

void Ui::invalidate_cards() {
    facts_cache_.clear();   // probe results may have arrived
    for (auto &kv : card_cache_)
        if (kv.second) cairo_surface_destroy(kv.second);
    card_cache_.clear();
}
// The INFO overlay card, in product geometry.
//
// Authored at 1920x1080 (the same design space the Home UI uses) and scaled by
// the painter, so one layout serves the 4K panel, a VP frame and the PNG that
// the page serves. Two levels: a five-column glance strip (auto-dismissed) and
// the detail card (source / metadata + measured / applied, then the NLS and
// diagnostics bands). The data model is filled by whoever owns the facts: the
// Home screen has board state, the player has the renderer's status.
#pragma once

#include <cairo.h>

#include <string>
#include <utility>
#include <vector>

struct InfoRow {
    std::string k, v;
};

struct InfoGroup {
    std::string h;
    std::vector<InfoRow> rows;
};

struct InfoQuickCol {
    std::string h, l1, l2, l3;   // header + three lines (third is dim)
};

struct InfoCard {
    std::string heading;         // card title ("Player information")
    std::string title;           // footer, left ("28 Years Later (2025)")
    std::string position;        // footer ("1:16:33 / 1:55:06")
    std::string badge;           // top right ("DV P7 · Atmos")
    std::string trims;           // quick strip only: the CSV line
    std::vector<InfoQuickCol> quick;      // 1..5 columns
    std::vector<InfoGroup> left;          // detail column 1 (source / audio)
    std::vector<InfoGroup> middle;        // detail column 2 (metadata / measured)
    std::vector<InfoGroup> right;         // detail column 3 (applied)
    std::vector<InfoGroup> nls;           // band, drawn only when non-empty
    std::vector<InfoGroup> diag;          // band, three groups
};

enum { INFO_LEVEL_QUICK = 1, INFO_LEVEL_DETAIL = 2 };

// Paint one level over the current frame. Does nothing for level 0.
void info_card_paint(cairo_t *cr, int w, int h, const InfoCard &card, int level);

// The same card as an ASS document, for the player: vo_zion already draws
// subtitle bitmaps, so an ASS "subtitle" is the one overlay path that works on
// the shipped mpv build. The shell adds it as a selected subtitle track and
// removes it when the card closes.
std::string info_card_ass(const InfoCard &card, int level);
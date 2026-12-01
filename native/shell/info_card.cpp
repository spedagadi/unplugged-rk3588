// INFO overlay painter. Authored at 1920x1080 and scaled to the target surface,
// same rule as ui.cpp: one layout, sharp at 4K, identical in a PNG.
#include "info_card.h"

#include <pango/pangocairo.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

const double ACCENT[3] = {0.949, 0.455, 0.227};   // #F2743A
const double GOOD[3] = {0.373, 0.827, 0.604};
const double TEXT[3] = {0.925, 0.933, 0.949};
const double MUT[3] = {0.596, 0.608, 0.643};

void rgb(cairo_t *cr, const double c[3], double a = 1.0) {
    cairo_set_source_rgba(cr, c[0], c[1], c[2], a);
}

PangoLayout *layout(cairo_t *cr, const char *s, int px, bool bold,
                    double width = -1, bool ellipsize = false) {
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, "Inter");
    pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
    pango_font_description_set_weight(fd, bold ? PANGO_WEIGHT_BOLD
                                               : PANGO_WEIGHT_NORMAL);
    pango_layout_set_font_description(l, fd);
    pango_font_description_free(fd);
    pango_layout_set_text(l, s ? s : "", -1);
    if (width > 0) {
        pango_layout_set_width(l, (int)(width * PANGO_SCALE));
        pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
    }
    if (ellipsize) pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
    return l;
}

double layout_h(PangoLayout *l) {
    int w = 0, h = 0;
    pango_layout_get_pixel_size(l, &w, &h);
    return h;
}

void draw(cairo_t *cr, PangoLayout *l, double x, double y,
          const double c[3], double a = 1.0) {
    cairo_move_to(cr, x, y);
    rgb(cr, c, a);
    pango_cairo_show_layout(cr, l);
}

void text(cairo_t *cr, double x, double y, double w, const char *s, int px,
          bool bold, const double c[3], bool ellipsize = false) {
    PangoLayout *l = layout(cr, s, px, bold, w, ellipsize);
    draw(cr, l, x, y, c);
    g_object_unref(l);
}

double hairline(cairo_t *cr, double x, double y, double w) {
    cairo_set_source_rgba(cr, 1, 1, 1, 0.12);
    cairo_set_line_width(cr, 1);
    cairo_move_to(cr, x, y + 0.5);
    cairo_line_to(cr, x + w, y + 0.5);
    cairo_stroke(cr);
    return y + 1;
}

// One key/value row. Label keeps a fixed column, value starts right after it
// (the mockup's rule: no dead gap), wraps when long, and reports its height.
double row(cairo_t *cr, double x, double y, double w, const InfoRow &r) {
    const double labelW = w * 0.46;
    PangoLayout *lk = layout(cr, r.k.c_str(), 15, false, labelW, true);
    PangoLayout *lv = layout(cr, r.v.c_str(), 15, false, w - labelW - 12);
    draw(cr, lk, x, y, MUT);
    draw(cr, lv, x + labelW + 12, y, TEXT);
    const double h = std::max(layout_h(lk), layout_h(lv));
    g_object_unref(lk);
    g_object_unref(lv);
    return h + 5;   // padding: 2.5 design px top and bottom
}

// A group: accent heading, ONE hairline under it, then rows. Returns height.
double group(cairo_t *cr, double x, double y, double w, const InfoGroup &g) {
    const double top = y;
    text(cr, x, y, w, g.h.c_str(), 13, true, ACCENT, true);
    y += 18;
    y = hairline(cr, x, y - 3, w);
    y += 3;
    for (const auto &r : g.rows) y += row(cr, x, y, w, r);
    return y - top;
}

// A band group: rows laid into `cols` stacked columns (three matches the
// card's own columns, keeping the key/value gap short everywhere).
double bandGroup(cairo_t *cr, double x, double y, double w, const InfoGroup &g,
                 int cols = 3) {
    const double top = y;
    text(cr, x, y, w, g.h.c_str(), 12, true, ACCENT, true);
    y += 16;
    y = hairline(cr, x, y - 3, w);
    y += 3;
    const int per = (int)((g.rows.size() + cols - 1) / cols);
    const double cw = (w - (cols - 1) * 30) / cols;
    double maxY = y;
    for (int c = 0; c < cols; c++) {
        double cy = y;
        for (int i = c * per; i < (int)g.rows.size() && i < (c + 1) * per; i++)
            cy += row(cr, x + c * (cw + 30), cy, cw, g.rows[i]);
        maxY = std::max(maxY, cy);
    }
    return maxY - top;
}

double band(cairo_t *cr, double x, double y, double w,
            const std::vector<InfoGroup> &groups) {
    if (groups.empty()) return 0;
    // ONE group (NLS): its rows use three sub-columns across the band.
    // SEVERAL groups (diagnostics): the groups themselves sit side by side,
    // one column each — never stacked on the same x.
    if (groups.size() == 1) return bandGroup(cr, x, y, w, groups[0], 3);
    const double cw = (w - (groups.size() - 1) * 30) / groups.size();
    double h = 0;
    for (size_t i = 0; i < groups.size(); i++)
        h = std::max(h,
                     bandGroup(cr, x + i * (cw + 30), y, cw, groups[i], 1));
    return h;
}

void quickStrip(cairo_t *cr, int w, int h, const InfoCard &c) {
    // Gradient bottom band, like the mockup's strip.
    cairo_pattern_t *g = cairo_pattern_create_linear(0, h * 0.62, 0, h);
    cairo_pattern_add_color_stop_rgba(g, 0, 0.024, 0.027, 0.035, 0.0);
    cairo_pattern_add_color_stop_rgba(g, 0.45, 0.024, 0.027, 0.035, 0.88);
    cairo_pattern_add_color_stop_rgba(g, 1, 0.024, 0.027, 0.035, 0.97);
    cairo_set_source(cr, g);
    cairo_rectangle(cr, 0, h * 0.62, w, h * 0.38);
    cairo_fill(cr);
    cairo_pattern_destroy(g);

    const double pad = 38;
    const int n = c.quick.empty() ? 1 : (int)c.quick.size();
    const double cw = (w - 2 * pad - (n - 1) * 28) / n;
    double y = h - 190;
    for (int i = 0; i < n; i++) {
        const double x = pad + i * (cw + 28);
        const InfoQuickCol &q = c.quick[i];
        text(cr, x, y, cw, q.h.c_str(), 14, true, ACCENT, true);
        text(cr, x, y + 24, cw, q.l1.c_str(), 17, false, TEXT, true);
        text(cr, x, y + 47, cw, q.l2.c_str(), 17, false, TEXT, true);
        text(cr, x, y + 70, cw, q.l3.c_str(), 17, false, MUT, true);
    }
    double ty = h - 64;
    if (!c.trims.empty()) {
        text(cr, pad, ty, 110, "TRIMS", 12, true, ACCENT, true);
        text(cr, pad + 100, ty, w - 2 * pad - 100, c.trims.c_str(), 15,
             false, MUT, true);
        ty += 24;
    }
    const std::string footer = c.position.empty()
                                   ? c.title
                                   : c.title + " · " + c.position;
    text(cr, pad, ty, w - 2 * pad - 260, footer.c_str(), 14, false, MUT, true);
    text(cr, w - pad - 250, ty, 250, "INFO AGAIN  ▸  DETAILS", 14, true,
         ACCENT);
}

// Draws the card body in design space and returns the y where it ended. A
// measuring pass on a scratch surface sizes the panel, so the box has no
// dead space below the content.
double detailBody(cairo_t *cr, double x, double y, double cw,
                  const InfoCard &c) {
    const double pad = 30;
    double cy = y + 22;
    text(cr, x + pad, cy, cw - 400,
         c.heading.empty() ? "Player information" : c.heading.c_str(), 22,
         true, TEXT);
    text(cr, x + cw - pad - 340, cy, 340, c.badge.c_str(), 14, false, MUT,
         true);
    cy += 34;

    const double colW = (cw - 2 * pad - 2 * 34) / 3;
    double maxY = cy;
    for (int i = 0; i < 3; i++) {
        const std::vector<InfoGroup> &col =
            i == 0 ? c.left : i == 1 ? c.middle : c.right;
        double gy = cy;
        for (size_t k = 0; k < col.size(); k++)
            gy += group(cr, x + pad + i * (colW + 34), gy, colW, col[k]) + 12;
        maxY = std::max(maxY, gy);
    }
    cy = maxY + 6;
    if (!c.nls.empty()) cy += band(cr, x + pad, cy, cw - 2 * pad, c.nls) + 10;
    if (!c.diag.empty()) cy += band(cr, x + pad, cy, cw - 2 * pad, c.diag) + 10;
    return cy;
}

void detailCard(cairo_t *cr, int w, int h, const InfoCard &c) {
    const double x = 70, y = 24, cw = w - 2 * x;

    // Measure on a scratch surface: same layout code, no pixels kept.
    cairo_surface_t *scratch =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8, 8);
    cairo_t *m = cairo_create(scratch);
    const double bottom = detailBody(m, x, y, cw, c);
    cairo_destroy(m);
    cairo_surface_destroy(scratch);

    const double footerH = 46;
    double ph = bottom - y + footerH;
    if (ph > h - y - 20) ph = h - y - 20;   // never past the frame

    cairo_set_source_rgba(cr, 0.035, 0.039, 0.047, 0.97);
    cairo_rectangle(cr, x, y, cw, ph);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.10);
    cairo_set_line_width(cr, 1);
    cairo_rectangle(cr, x, y, cw, ph);
    cairo_stroke(cr);

    detailBody(cr, x, y, cw, c);
    const double pad = 30;
    const std::string footer = c.position.empty()
                                   ? c.title
                                   : c.title + " · " + c.position;
    text(cr, x + pad, y + ph - 30, cw - 400, footer.c_str(), 14, false, MUT,
         true);
    text(cr, x + cw - pad - 320, y + ph - 30, 320,
         "INFO closes · save from the page", 14, false, MUT, true);
}

}  // namespace

void info_card_paint(cairo_t *cr, int w, int h, const InfoCard &card,
                     int level) {
    if (level <= 0 || w <= 0 || h <= 0) return;
    cairo_save(cr);
    const double k = w / 1920.0;
    cairo_scale(cr, k, k);
    const int DW = 1920, DH = (int)(h / k);
    if (level == INFO_LEVEL_QUICK) quickStrip(cr, DW, DH, card);
    else detailCard(cr, DW, DH, card);
    cairo_restore(cr);
}

// ---------------------------------------------------------------------------
// ASS document
// ---------------------------------------------------------------------------
namespace {

std::string ass_escape(const std::string &s) {
    std::string o;
    for (char c : s) {
        if (c == '{' || c == '}' || c == '\\') o += ' ';
        else if (c == '\n') o += ' ';
        else o += c;
    }
    return o;
}

std::string ev(const char *style, int layer, double x, double y, int an,
               const std::string &text) {
    char head[128];
    snprintf(head, sizeof head,
             "Dialogue: %d,0:00:00.00,9:59:59.00,%s,,0,0,0,,{\\an%d\\pos(%d,%d)}",
             layer, style, an, (int)x, (int)y);
    return std::string(head) + text + "\n";
}

std::string rect(int x, int y, int w, int h, const char *alpha) {
    char b[256];
    snprintf(b, sizeof b,
             "Dialogue: 0,0:00:00.00,9:59:59.00,R,,0,0,0,,"
             "{\\an7\\pos(%d,%d)\\p1\\1a&H%s&\\1c&H000000&}"
             "m 0 0 l %d 0 %d %d 0 %d{\\p0}\n",
             x, y, alpha, w, w, h, h);
    return b;
}

}  // namespace

std::string info_card_ass(const InfoCard &c, int level) {
    std::string a;
    a += "[Script Info]\nScriptType: v4.00+\nPlayResX: 1920\nPlayResY: 1080\n"
         "WrapStyle: 2\nScaledBorderAndShadow: yes\n\n";
    a += "[V4+ Styles]\nFormat: Name, Fontname, Fontsize, PrimaryColour, "
         "SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, "
         "StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, "
         "Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n";
    // Font: Inter is what the Home UI uses; libass falls back if absent.
    a += "Style: HEAD,Inter,26,&H003A74F2,&H003A74F2,&H00000000,&H00000000,"
         "-1,0,0,0,100,100,1,0,1,0,0,7,0,0,0,1\n";
    a += "Style: KEY,Inter,24,&H00A49B98,&H00A49B98,&H00000000,&H00000000,"
         "0,0,0,0,100,100,0,0,1,0,0,7,0,0,0,1\n";
    a += "Style: VAL,Inter,24,&H00FFFFFF,&H00FFFFFF,&H00000000,&H00000000,"
         "0,0,0,0,100,100,0,0,1,0,0,7,0,0,0,1\n";
    a += "Style: DIM,Inter,24,&H00A49B98,&H00A49B98,&H00000000,&H00000000,"
         "0,0,0,0,100,100,0,0,1,0,0,7,0,0,0,1\n";
    a += "Style: BIG,Inter,40,&H00FFFFFF,&H00FFFFFF,&H00000000,&H00000000,"
         "-1,0,0,0,100,100,0,0,1,0,0,7,0,0,0,1\n";
    a += "Style: R,Inter,10,&H00000000,&H00000000,&H00000000,&H00000000,"
         "0,0,0,0,100,100,0,0,1,0,0,7,0,0,0,1\n\n";
    a += "[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, "
         "MarginV, Effect, Text\n";

    if (level == INFO_LEVEL_QUICK) {
        a += rect(0, 760, 1920, 320, "28");
        int n = (int)c.quick.size();
        for (int i = 0; i < n && i < 5; i++) {
            const int x = 40 + i * 372;
            const InfoQuickCol &q = c.quick[i];
            a += ev("HEAD", 1, x, 880, 7, ass_escape(q.h));
            a += ev("VAL", 1, x, 918, 7, ass_escape(q.l1));
            a += ev("VAL", 1, x, 952, 7, ass_escape(q.l2));
            a += ev("DIM", 1, x, 986, 7, ass_escape(q.l3));
        }
        if (!c.trims.empty()) {
            a += ev("HEAD", 1, 40, 1030, 7, "TRIMS");
            a += ev("DIM", 1, 150, 1030, 7, ass_escape(c.trims));
        }
        a += ev("DIM", 1, 40, 1060, 7, ass_escape(c.title + " · " + c.position));
        a += ev("HEAD", 1, 1880, 1060, 9, "INFO AGAIN  ▸  DETAILS");
        return a;
    }

    a += rect(70, 30, 1780, 960, "08");
    a += ev("BIG", 2, 100, 56, 7, "Player information");
    a += ev("DIM", 2, 1820, 66, 8, ass_escape(c.badge));

    const int xs[3] = {100, 720, 1340};
    const char *colx[3] = {"", "", ""};
    (void)colx;
    int maxY = 140;
    for (int ci = 0; ci < 3; ci++) {
        const std::vector<InfoGroup> &col =
            ci == 0 ? c.left : ci == 1 ? c.middle : c.right;
        int y = 140;
        for (const auto &g : col) {
            a += ev("HEAD", 2, xs[ci], y, 7, ass_escape(g.h));
            y += 32;
            for (const auto &r : g.rows) {
                a += ev("KEY", 2, xs[ci], y, 7, ass_escape(r.k));
                std::string v = r.v.size() > 30 ? r.v.substr(0, 29) + "…" : r.v;
                a += ev("VAL", 2, xs[ci] + 250, y, 7, ass_escape(v));
                y += 30;
            }
            y += 14;
        }
        if (y > maxY) maxY = y;
    }
    // Bands: NLS and diagnostics, drawn across the three columns below.
    int by = maxY + 10;
    auto bandRows = [&](const InfoGroup &g, int x, int y) {
        a += ev("HEAD", 3, x, y, 7, ass_escape(g.h));
        y += 30;
        for (const auto &r : g.rows) {
            a += ev("KEY", 3, x, y, 7, ass_escape(r.k));
            std::string v = r.v.size() > 26 ? r.v.substr(0, 25) + "…" : r.v;
            a += ev("VAL", 3, x + 230, y, 7, ass_escape(v));
            y += 28;
        }
        return y;
    };
    if (!c.nls.empty()) {
        int y = by;
        for (const auto &g : c.nls) y = bandRows(g, 100, y);
        by = y + 6;
    }
    if (!c.diag.empty()) {
        int x = 100;
        for (const auto &g : c.diag) {
            bandRows(g, x, by);
            x += 600;
        }
    }
    a += ev("DIM", 4, 100, 960, 7, ass_escape(c.title + " · " + c.position));
    a += ev("DIM", 4, 1820, 960, 9, "INFO closes");
    return a;
}
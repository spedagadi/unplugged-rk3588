#include "publish.h"

#include <pango/pangocairo.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

bool Publisher::set(cairo_surface_t *surface, int screen_w, int screen_h) {
    if (!mpv_ || !surface) return false;
    cairo_surface_flush(surface);
    unsigned char *data = cairo_image_surface_get_data(surface);
    int stride = cairo_image_surface_get_stride(surface);
    int w = cairo_image_surface_get_width(surface);
    int h = cairo_image_surface_get_height(surface);
    if (w <= 0 || h <= 0) return false;

    // Cairo ARGB32 on little-endian is BGRA premultiplied, which is what
    // mpv's overlay wants. &<address> passes a pointer into this process,
    // so there is no file or socket hop.
    char ptr[64];
    snprintf(ptr, sizeof ptr, "&%llu", (unsigned long long)(uintptr_t)data);
    std::string sw = std::to_string(w), sh = std::to_string(h);
    std::string ss = std::to_string(stride);
    std::string dw = std::to_string(screen_w), dh = std::to_string(screen_h);

    const char *cmd[] = {"overlay-add", "1", "0", "0", ptr, "0", "bgra",
                         sw.c_str(), sh.c_str(), ss.c_str(), dw.c_str(),
                         dh.c_str(), nullptr};
    int rc = mpv_command(mpv_, cmd);
    if (rc < 0) {
        fprintf(stderr, "overlay-add failed: %d\n", rc);
        return false;
    }
    shown_ = true;
    return true;
}

void Publisher::show_cursor(bool on) {
    if (!mpv_ || cursor_shown_ == on) return;
    if (!on) {
        const char *cmd[] = {"overlay-remove", "9", nullptr};
        mpv_command(mpv_, cmd);
    }
    cursor_shown_ = on;
}

void Publisher::cursor(int x, int y, bool hand) {
    if (!mpv_) return;

    if (hand && !hand_surf_) {
        // Pointing hand: palm, index finger and thumb, outlined so it reads
        // over both posters and video.
        const int S = 28;
        hand_surf_ = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, S, S);
        cairo_t *cr = cairo_create(hand_surf_);
        auto rrect = [&](double rx, double ry, double rw, double rh, double r) {
            cairo_new_sub_path(cr);
            cairo_arc(cr, rx + r, ry + r, r, M_PI, 1.5 * M_PI);
            cairo_arc(cr, rx + rw - r, ry + r, r, 1.5 * M_PI, 2 * M_PI);
            cairo_arc(cr, rx + rw - r, ry + rh - r, r, 0, 0.5 * M_PI);
            cairo_arc(cr, rx + r, ry + rh - r, r, 0.5 * M_PI, M_PI);
            cairo_close_path(cr);
        };
        // Fill white and outline each part: the internal edges read as the
        // separations between a pointing index finger and three curled ones,
        // which is what stops it looking like a rude gesture.
        auto part = [&](double rx, double ry, double rw, double rh, double r) {
            rrect(rx, ry, rw, rh, r);
            cairo_set_source_rgb(cr, 1, 1, 1);
            cairo_fill_preserve(cr);
            cairo_set_source_rgba(cr, 0, 0, 0, 0.75);
            cairo_set_line_width(cr, 1.1);
            cairo_stroke(cr);
        };
        part(7.5, 12, 17, 14, 4.5);      // palm
        part(4.0, 14, 5.5, 8, 2.75);     // thumb
        part(15, 7.5, 4, 9, 2);          // middle finger, curled
        part(19, 9.5, 4, 7.5, 2);        // ring finger, curled
        part(22.5, 11.5, 3.5, 6, 1.75);  // little finger, curled
        part(10, 2, 4.5, 14, 2.25);      // pointing index finger
        cairo_destroy(cr);
        cairo_surface_flush(hand_surf_);
    }
    bool use_hand = hand && hand_surf_;
    cursor_hand_ = use_hand;

    if (!cursor_surf_) {
        // A normal arrow pointer, tip at (0,0), with a dark outline so it
        // reads over both posters and video.
        const int S = 28;
        cursor_surf_ = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, S, S);
        cairo_t *cr = cairo_create(cursor_surf_);
        cairo_move_to(cr, 0.5, 0.5);
        cairo_line_to(cr, 0.5, 18.0);
        cairo_line_to(cr, 5.0, 13.8);
        cairo_line_to(cr, 8.2, 21.0);
        cairo_line_to(cr, 11.4, 19.5);
        cairo_line_to(cr, 8.2, 12.3);
        cairo_line_to(cr, 14.0, 12.3);
        cairo_close_path(cr);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
        cairo_set_line_width(cr, 3.0);
        cairo_stroke_preserve(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_set_line_width(cr, 1.4);
        cairo_stroke_preserve(cr);
        cairo_fill(cr);
        cairo_destroy(cr);
        cairo_surface_flush(cursor_surf_);
    }
    // Keep exactly ONE cursor command in flight. Every motion used to queue
    // another async overlay-add; during 4K decoding mpv drained them slower
    // than they arrived, the queue grew, and the pointer lagged seconds.
    cursor_x_ = x;
    cursor_y_ = y;
    cursor_hand_wanted_ = hand;
    if (cursor_inflight_) {
        cursor_pending_ = true;
        return;
    }
    send_cursor(x, y, use_hand);
}

void Publisher::send_cursor(int x, int y, bool hand) {
    cairo_surface_t *surf = hand ? hand_surf_ : cursor_surf_;
    if (!surf) return;
    char px[16], py[16];
    snprintf(px, sizeof px, "%d", x);
    snprintf(py, sizeof py, "%d", y);
    char ptr[64];
    snprintf(ptr, sizeof ptr, "&%llu",
             (unsigned long long)(uintptr_t)cairo_image_surface_get_data(surf));
    std::string stride =
        std::to_string(cairo_image_surface_get_stride(surf));
    // id 9: above the transport (5) so the seek bar is usable.
    const char *cmd[] = {"overlay-add", "9", px, py, ptr, "0", "bgra", "28",
                         "28", stride.c_str(), "28", "28", nullptr};
    mpv_command_async(mpv_, CURSOR_REPLY, cmd);
    cursor_inflight_ = true;
    cursor_shown_ = true;
    cursor_sends_++;
}

void Publisher::cursor_reply() {
    cursor_inflight_ = false;
    cursor_replies_++;
    if (!cursor_pending_) return;
    cursor_pending_ = false;
    send_cursor(cursor_x_, cursor_y_, cursor_hand_wanted_ && hand_surf_);
}

void Publisher::hover_off() {
    if (!mpv_ || !hover_shown_) return;
    const char *cmd[] = {"overlay-remove", "3", nullptr};
    mpv_command_async(mpv_, 0, cmd);
    hover_shown_ = false;
}

void Publisher::hover(int x, int y, int w, int h, const std::string &chip,
                      int clip_h) {
    if (!mpv_) return;
    if (!hover_surf_ || hover_w_ != w || hover_h_ != h ||
        hover_chip_ != chip || hover_clip_ != clip_h) {
        if (hover_surf_) cairo_surface_destroy(hover_surf_);
        hover_surf_ = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
        hover_w_ = w;
        hover_h_ = h;
        hover_chip_ = chip;
        hover_clip_ = clip_h;
        cairo_t *cr = cairo_create(hover_surf_);
        // Never paint into the chrome below the content area.
        if (clip_h >= 0 && clip_h < h) {
            cairo_rectangle(cr, 0, 0, w, clip_h);
            cairo_clip(cr);
        }
        cairo_set_source_rgba(cr, 0.910, 0.333, 0.122, 1.0);
        cairo_set_line_width(cr, 1.0);
        cairo_rectangle(cr, 1, 1, w - 2, h - 2);
        cairo_stroke(cr);

        // The show/season chip highlights on hover, as in 2.1.0.
        if (!chip.empty()) {
            PangoLayout *l = pango_cairo_create_layout(cr);
            PangoFontDescription *fd = pango_font_description_new();
            pango_font_description_set_family(fd, "Inter");
            pango_font_description_set_absolute_size(fd, 10 * PANGO_SCALE);
            pango_font_description_set_weight(fd, PANGO_WEIGHT_BOLD);
            pango_layout_set_font_description(l, fd);
            pango_layout_set_text(l, chip.c_str(), -1);
            int tw = 0, th = 0;
            pango_layout_get_pixel_size(l, &tw, &th);
            int cw = tw + 14, chh = 20;
            int cx = w - 6 - cw, cy = 6;
            cairo_set_source_rgba(cr, 0.910, 0.333, 0.122, 1.0);
            cairo_rectangle(cr, cx, cy, cw, chh);
            cairo_fill(cr);
            cairo_set_source_rgb(cr, 1, 1, 1);
            cairo_move_to(cr, cx + 7, cy + (chh - th) / 2.0);
            pango_cairo_show_layout(cr, l);
            pango_font_description_free(fd);
            g_object_unref(l);
        }
        cairo_destroy(cr);
        cairo_surface_flush(hover_surf_);
    }
    char px[16], py[16], sw[16], sh[16];
    snprintf(px, sizeof px, "%d", x);
    snprintf(py, sizeof py, "%d", y);
    snprintf(sw, sizeof sw, "%d", w);
    snprintf(sh, sizeof sh, "%d", h);
    char ptr[64];
    snprintf(ptr, sizeof ptr, "&%llu",
             (unsigned long long)(uintptr_t)cairo_image_surface_get_data(hover_surf_));
    std::string stride =
        std::to_string(cairo_image_surface_get_stride(hover_surf_));
    const char *cmd[] = {"overlay-add", "3", px, py, ptr, "0", "bgra", sw, sh,
                         stride.c_str(), sw, sh, nullptr};
    mpv_command_async(mpv_, 0, cmd);
    hover_shown_ = true;
}

void Publisher::badge_off() {
    if (!mpv_ || !badge_shown_) return;
    const char *cmd[] = {"overlay-remove", "4", nullptr};
    mpv_command(mpv_, cmd);
    badge_shown_ = false;
}

bool Publisher::badge(cairo_surface_t *surface, int x, int y) {
    if (!mpv_ || !surface) return false;
    cairo_surface_flush(surface);
    int w = cairo_image_surface_get_width(surface);
    int h = cairo_image_surface_get_height(surface);
    std::string stride =
        std::to_string(cairo_image_surface_get_stride(surface));
    std::string sw = std::to_string(w), sh = std::to_string(h);
    char px[16], py[16];
    snprintf(px, sizeof px, "%d", x);
    snprintf(py, sizeof py, "%d", y);
    char ptr[64];
    snprintf(ptr, sizeof ptr, "&%llu",
             (unsigned long long)(uintptr_t)cairo_image_surface_get_data(surface));
    const char *cmd[] = {"overlay-add", "4", px, py, ptr, "0", "bgra",
                         sw.c_str(), sh.c_str(), stride.c_str(), sw.c_str(),
                         sh.c_str(), nullptr};
    if (mpv_command(mpv_, cmd) < 0) return false;
    badge_shown_ = true;
    return true;
}

bool Publisher::transport(cairo_surface_t *surface, int x, int y) {
    if (!mpv_ || !surface) return false;
    cairo_surface_flush(surface);
    int w = cairo_image_surface_get_width(surface);
    int h = cairo_image_surface_get_height(surface);
    std::string stride =
        std::to_string(cairo_image_surface_get_stride(surface));
    std::string sw = std::to_string(w), sh = std::to_string(h);
    char px[16], py[16];
    snprintf(px, sizeof px, "%d", x);
    snprintf(py, sizeof py, "%d", y);
    char ptr[64];
    snprintf(ptr, sizeof ptr, "&%llu",
             (unsigned long long)(uintptr_t)cairo_image_surface_get_data(surface));
    const char *cmd[] = {"overlay-add", "5", px, py, ptr, "0", "bgra",
                         sw.c_str(), sh.c_str(), stride.c_str(), sw.c_str(),
                         sh.c_str(), nullptr};
    if (mpv_command(mpv_, cmd) < 0) return false;
    transport_shown_ = true;
    return true;
}

bool Publisher::put(int id, cairo_surface_t *surface, int x, int y) {
    if (!mpv_ || !surface) return false;
    cairo_surface_flush(surface);
    int w = cairo_image_surface_get_width(surface);
    int h = cairo_image_surface_get_height(surface);
    std::string stride =
        std::to_string(cairo_image_surface_get_stride(surface));
    std::string sw = std::to_string(w), sh = std::to_string(h);
    char px[16], py[16], sid[8];
    snprintf(px, sizeof px, "%d", x);
    snprintf(py, sizeof py, "%d", y);
    snprintf(sid, sizeof sid, "%d", id);
    char ptr[64];
    snprintf(ptr, sizeof ptr, "&%llu",
             (unsigned long long)(uintptr_t)cairo_image_surface_get_data(surface));
    const char *cmd[] = {"overlay-add", sid, px, py, ptr, "0", "bgra",
                         sw.c_str(), sh.c_str(), stride.c_str(), sw.c_str(),
                         sh.c_str(), nullptr};
    return mpv_command(mpv_, cmd) >= 0;
}

void Publisher::remove_overlay(int id) {
    if (!mpv_) return;
    char sid[8];
    snprintf(sid, sizeof sid, "%d", id);
    const char *cmd[] = {"overlay-remove", sid, nullptr};
    mpv_command(mpv_, cmd);
}

bool Publisher::top(cairo_surface_t *surface, int x, int y) {
    bool ok = put(8, surface, x, y);
    if (ok) top_shown_ = true;
    return ok;
}

void Publisher::top_off() {
    if (!top_shown_) return;
    remove_overlay(8);
    top_shown_ = false;
}

bool Publisher::settings(cairo_surface_t *surface, int x, int y) {
    bool ok = put(7, surface, x, y);
    if (ok) settings_shown_ = true;
    return ok;
}

void Publisher::settings_off() {
    if (!settings_shown_) return;
    remove_overlay(7);
    settings_shown_ = false;
}

bool Publisher::status(cairo_surface_t *surface, int x, int y) {
    if (!mpv_ || !surface) return false;
    cairo_surface_flush(surface);
    int w = cairo_image_surface_get_width(surface);
    int h = cairo_image_surface_get_height(surface);
    std::string stride =
        std::to_string(cairo_image_surface_get_stride(surface));
    std::string sw = std::to_string(w), sh = std::to_string(h);
    char px[16], py[16];
    snprintf(px, sizeof px, "%d", x);
    snprintf(py, sizeof py, "%d", y);
    char ptr[64];
    snprintf(ptr, sizeof ptr, "&%llu",
             (unsigned long long)(uintptr_t)cairo_image_surface_get_data(surface));
    const char *cmd[] = {"overlay-add", "6", px, py, ptr, "0", "bgra",
                         sw.c_str(), sh.c_str(), stride.c_str(), sw.c_str(),
                         sh.c_str(), nullptr};
    if (mpv_command(mpv_, cmd) < 0) return false;
    status_shown_ = true;
    return true;
}

void Publisher::status_off() {
    if (!mpv_ || !status_shown_) return;
    const char *cmd[] = {"overlay-remove", "6", nullptr};
    mpv_command(mpv_, cmd);
    status_shown_ = false;
}

void Publisher::transport_off() {
    if (!mpv_ || !transport_shown_) return;
    const char *cmd[] = {"overlay-remove", "5", nullptr};
    mpv_command(mpv_, cmd);
    transport_shown_ = false;
}

void Publisher::hide() {
    if (!mpv_ || !shown_) return;
    const char *cmd[] = {"overlay-remove", "1", nullptr};
    mpv_command(mpv_, cmd);
    shown_ = false;
}
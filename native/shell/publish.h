// Publishes a Cairo surface to mpv as an overlay. mpv owns the display, so
// this is how our chrome reaches the screen.
#pragma once

#include <cairo/cairo.h>
#include <mpv/client.h>

#include <string>

class Publisher {
public:
    explicit Publisher(mpv_handle *mpv) : mpv_(mpv) {}

    // Copies the surface into mpv; call on UI change only.
    bool set(cairo_surface_t *surface, int screen_w, int screen_h);
    void hide();

    // A separate tiny overlay so pointer motion never repaints the screen.
    void cursor(int x, int y, bool hand = false);
    // Called when mpv replies to a cursor command: sends the latest position.
    void cursor_reply();
    unsigned long cursor_sends() const { return cursor_sends_; }
    unsigned long cursor_replies() const { return cursor_replies_; }
    static constexpr uint64_t CURSOR_REPLY = 0x43555253ULL;  // "CURS"
    void show_cursor(bool on);

    // Hover highlight as its own overlay over the poster it belongs to, so
    // moving the pointer costs a few hundred KB, not the whole screen.
    void hover(int x, int y, int w, int h, const std::string &chip = "",
               int clip_h = -1);
    void hover_off();

    // Facts badge overlay (synchronous: it changes on selection only, and the
    // caller owns the surface).
    bool badge(cairo_surface_t *surface, int x, int y);
    void badge_off();

    // Transport bar over video during playback (its own overlay).
    bool transport(cairo_surface_t *surface, int x, int y);
    void transport_off();

    // Live status panel over video during playback.
    bool status(cairo_surface_t *surface, int x, int y);
    void status_off();

    // App top bar and settings panel over video.
    bool top(cairo_surface_t *surface, int x, int y);
    void top_off();
    bool settings(cairo_surface_t *surface, int x, int y);
    void settings_off();

private:
    bool put(int id, cairo_surface_t *surface, int x, int y);
    void remove_overlay(int id);
    void send_cursor(int x, int y, bool hand);

public:

private:
    mpv_handle *mpv_;
    bool shown_ = false;
    cairo_surface_t *cursor_surf_ = nullptr;   // arrow
    cairo_surface_t *hand_surf_ = nullptr;     // over an interactive target
    bool cursor_shown_ = false;
    bool cursor_hand_ = false;
    bool cursor_inflight_ = false;
    bool cursor_pending_ = false;
    int cursor_x_ = 0, cursor_y_ = 0;
    unsigned long cursor_sends_ = 0, cursor_replies_ = 0;
    bool cursor_hand_wanted_ = false;
    cairo_surface_t *hover_surf_ = nullptr;
    bool hover_shown_ = false;
    std::string hover_chip_;
    int hover_w_ = 0, hover_h_ = 0, hover_clip_ = -1;
    bool badge_shown_ = false;
    bool transport_shown_ = false;
    bool status_shown_ = false;
    bool top_shown_ = false;
    bool settings_shown_ = false;
};
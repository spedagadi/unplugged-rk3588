// Unplugged shell for CM3588.
//
// libmpv owns the DRM display (vo=gpu-next, gpu-context=drm) and therefore
// owns presentation and vsync timing. This process is the shell: it reads the
// catalog, paints the library with Cairo/Pango, publishes it as an mpv
// overlay, and sends playback commands.
//
//   ./unplugged [--db path] [--file file]
//
// Keys: arrows navigate, Enter plays, Esc stops, M/T/F switch view,
// Space pauses, Left/Right seek while playing.

#include "artwork.h"
#include "catalog.h"
#include "facts.h"
#include "input.h"
#include "publish.h"
#include "remote_server.h"
#include "ui.h"

#include <linux/input.h>
#include <mpv/client.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

static std::string home_dir() {
    const char *h = getenv("HOME");
    return h ? h : ".";
}

static double prop_double(mpv_handle *mpv, const char *name) {
    double v = -1;
    if (mpv_get_property(mpv, name, MPV_FORMAT_DOUBLE, &v) < 0) return -1;
    return v;
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::string db_path = home_dir() + "/.unplugged_mpv/library.db";
    std::string first_file;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--db") && i + 1 < argc) db_path = argv[++i];
        else if (!strcmp(argv[i], "--file") && i + 1 < argc) first_file = argv[++i];
    }

    Catalog catalog;
    if (!catalog.open(db_path)) return 1;
    printf("catalog: %d items\n", (int)catalog.items().size());

    Artwork artwork;
    artwork.open();

    FactsStore facts_store;
    facts_store.open();

    mpv_handle *mpv = mpv_create();
    mpv_set_option_string(mpv, "vo", "gpu-next");
    mpv_set_option_string(mpv, "gpu-context", "drm");
    // 8-bit DRM scanout: the vendor EGL/XR30 10-bit path is violet on this
    // board (see the mpv/libplacebo investigation), so the shell pins XR24.
    mpv_set_option_string(mpv, "drm-format", "xrgb8888");
    mpv_set_option_string(mpv, "hwdec", "rkmpp-copy");
    mpv_set_option_string(mpv, "config", "no");
    mpv_set_option_string(mpv, "idle", "yes");
    mpv_set_option_string(mpv, "force-window", "yes");
    mpv_set_option_string(mpv, "keep-open", "no");
    mpv_set_option_string(mpv, "osd-level", "0");
    mpv_set_option_string(mpv, "input-terminal", "no");
    mpv_set_option_string(mpv, "terminal", "no");
    mpv_set_option_string(mpv, "target-colorspace-hint", "no");
    mpv_set_option_string(mpv, "target-prim", "bt.709");
    mpv_set_option_string(mpv, "target-trc", "bt.1886");
    mpv_set_option_string(mpv, "target-peak", "100");
    mpv_set_option_string(mpv, "background-color", "#0A0A0C");
    if (mpv_initialize(mpv) < 0) {
        fprintf(stderr, "mpv_initialize failed\n");
        return 1;
    }

    // The VO configures the display itself; ask it how big it is.
    int W = 0, H = 0;
    for (int i = 0; i < 500 && (W <= 0 || H <= 0); i++) {
        int64_t v = 0;
        if (mpv_get_property(mpv, "display-width", MPV_FORMAT_INT64, &v) >= 0 && v > 0)
            W = (int)v;
        if (mpv_get_property(mpv, "display-height", MPV_FORMAT_INT64, &v) >= 0 && v > 0)
            H = (int)v;
        if (W > 0 && H > 0) break;
        usleep(10 * 1000);
    }
    // 3840x2160 is the output requirement; 3440x1440 was a development panel.
    if (W <= 0 || H <= 0) { W = 3840; H = 2160; }
    printf("display: %dx%d\n", W, H);

    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "cairo surface failed\n");
        return 1;
    }

    printf("stage: surface ready\n");
    Ui ui(&catalog, &artwork, &facts_store);
    ui.set_size(W, H);
    printf("stage: sized\n");
    ui.layout();
    printf("stage: laid out (%zu cards)\n", ui.visible().size());
    ui.paint(surface);
    printf("stage: painted\n");

    Publisher publisher(mpv);
    publisher.set(surface, W, H);
    printf("stage: published\n");

    Input input;
    input.open(W, H);
    printf("stage: input open\n");

    // The phone remote: one HTTP page, actions queued for this loop below.
    RemoteServer remote;
    {
        const char *p = getenv("UNPLUGGED_HTTP_PORT");
        const int port = p ? atoi(p) : 8080;
        const char *ww = getenv("UNPLUGGED_WWW");
        const std::string www = (ww && *ww) ? ww : "/home/pi/shell/www";
        if (!remote.start(port, www))
            fprintf(stderr, "remote: HTTP unavailable (port %d)\n", port);
    }

    bool playing = false;
    bool paused = false;
    bool quit = false;
    std::string current;
    bool dirty = false;
    // A requested PNG waits for any in-flight seek: screenshot-to-file on a
    // paused player with no frame ready writes nothing.
    bool snap_pending = false;

    // Facts badge state. The MFC tip is hover-driven with a short dwell, so a
    // card is armed when the pointer enters it and shown only after the pause.
    std::function<void(const Item *)> update_badge;
    const Item *badge_target = nullptr;
    const Item *badge_pending = nullptr;
    bool badge_armed = false;
    std::chrono::steady_clock::time_point badge_due;

    auto repaint = [&]() {
        auto t0 = std::chrono::steady_clock::now();
        ui.paint(surface);
        publisher.set(surface, W, H);
        // The hover overlay does not move with the content, so re-place it
        // (or clear it) whenever the screen has been rebuilt.
        if (!playing) {
            Hit h = ui.hit_test(input.cursor_x(), input.cursor_y());
            const Item *hv =
                (h.kind == Hit::CARD && h.index < (int)ui.visible().size())
                    ? ui.visible()[h.index]
                    : nullptr;
            if (hv != ui.hover()) {
                ui.set_hover(hv);
                if (hv) {
                    badge_pending = hv;
                    badge_due = std::chrono::steady_clock::now() +
                                std::chrono::milliseconds(350);
                    badge_armed = true;
                } else {
                    badge_armed = false;
                    if (update_badge) update_badge(nullptr);
                }
            }
            int cx, cy, cw, ch;
            const UiCard *hc =
                h.kind == Hit::CARD ? ui.card_at(h.index) : nullptr;
            if (hc && ui.card_screen_rect(h.index, &cx, &cy, &cw, &ch)) {
                int clip = ui.body_bottom() - cy;
                if (clip > 4)
                    publisher.hover(cx, cy, cw, ch, hc->chip, clip);
                else
                    publisher.hover_off();
            } else {
                publisher.hover_off();
            }
        }
        dirty = false;
        double ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0).count();
        if (ms > 40) {
            printf("repaint %.0f ms\n", ms);
            fflush(stdout);
        }
    };

    // ---- facts badge -------------------------------------------------------
    std::mutex facts_mu;
    std::condition_variable facts_cv;
    std::deque<std::string> facts_queue;
    std::string facts_current;
    std::atomic<bool> index_paused{false};
    std::atomic<bool> art_updated{false};
    std::mutex art_mu;
    std::vector<std::string> art_fixed;
    Facts facts_data;
    bool facts_probing = false;
    bool facts_stop = false;
    std::atomic<bool> facts_updated{false};

    // One probe at a time: ffprobe on a 70 GB remux is heavy on the USB drive.
    auto enqueue_facts = [&](const std::string &path, bool urgent) {
        std::lock_guard<std::mutex> lk(facts_mu);
        for (auto &p : facts_queue)
            if (p == path) return;
        if (urgent)
            facts_queue.push_front(path);
        else
            facts_queue.push_back(path);
        facts_cv.notify_one();
    };

    std::thread facts_worker([&] {
        for (;;) {
            std::string path;
            {
                std::unique_lock<std::mutex> lk(facts_mu);
                facts_cv.wait(lk, [&] { return facts_stop || !facts_queue.empty(); });
                if (facts_stop) return;
                path = facts_queue.front();
                facts_queue.pop_front();
            }
            // Never compete with playback for the USB drive.
            while (index_paused.load()) usleep(200 * 1000);

            std::string title;
            int year = 0;
            for (const auto &it : catalog.items())
                if (it.path == path) {
                    title = it.title;
                    year = it.year;
                    break;
                }
            // An episode's metadata belongs to its series: query the show, not the
            // episode title (which OMDb has never heard of).
            Catalog::EpisodeParts ep;
            if (Catalog::parse_episode(title, ep)) {
                title = ep.show;
                year = 0;
            }
            Facts f = facts_store.probe(path, title, year);
            std::lock_guard<std::mutex> lk(facts_mu);
            // Even a thin result ends the "probing..." state; otherwise a
            // disc image that cannot be read would wait forever.
            if (path == facts_current) {
                facts_data = f;
                facts_probing = false;
                facts_updated.store(true);
            }
        }
    });
    facts_worker.detach();

    // One-time full index: every title gets probed and genre-fetched, not
    // only the ones the pointer happens to visit. Cached entries are skipped,
    // so this costs nothing after the first pass.
    std::thread facts_indexer([&] {
        usleep(500 * 1000);
        int queued = 0, art_count = 0;
        for (const auto &it : catalog.items()) {
            while (index_paused.load()) usleep(200 * 1000);
            // Posters first: a failed lookup or a 16:9 frame grab is not
            // artwork, so refetch it from OMDb.
            // Episodes keep their frame grabs: OMDb has no poster per episode.
            if (!Catalog::is_episode(it.title) &&
                artwork.needs_fetch(it.path) &&
                artwork.fetch(it.path, it.title, it.year)) {
                {
                    std::lock_guard<std::mutex> lk(art_mu);
                    art_fixed.push_back(it.path);
                }
                art_updated.store(true);
                art_count++;
            }
            Facts cached;
            if (facts_store.load(it.path, cached)) continue;
            enqueue_facts(it.path, false);
            queued++;
        }
        // Series posters: one per show, not one per episode.
        for (const auto &show : catalog.shows()) {
            while (index_paused.load()) usleep(200 * 1000);
            std::string key = Catalog::show_art_key(show.name);
            if (!artwork.needs_fetch(key)) continue;
            if (artwork.fetch(key, show.name, 0)) {
                {
                    std::lock_guard<std::mutex> lk(art_mu);
                    art_fixed.push_back(key);
                }
                art_updated.store(true);
                art_count++;
            }
        }
        printf("index: %d titles queued, %d posters fixed\n", queued, art_count);
        fflush(stdout);
    });
    facts_indexer.detach();

    cairo_surface_t *badge_surf = nullptr;

    update_badge = [&](const Item *item) {
        if (playing || !item) {
            publisher.badge_off();
            badge_target = nullptr;
            return;
        }
        bool probing = false;
        Facts f;
        bool need_probe = false;
        {
            std::lock_guard<std::mutex> lk(facts_mu);
            if (facts_current != item->path) {
                facts_current = item->path;
                facts_data = Facts();
                Facts cached;
                if (facts_store.load(item->path, cached)) {
                    facts_data = cached;
                    facts_probing = false;
                } else {
                    facts_probing = true;
                    need_probe = true;
                }
            }
            probing = facts_probing;
            f = facts_data;
        }
        // Outside the lock: enqueue_facts takes the same mutex.
        if (need_probe) enqueue_facts(item->path, true);
        int bw = 0, bh = 0;
        cairo_surface_t *s = ui.paint_badge(item, f, probing, &bw, &bh);
        if (!s) return;
        // Same anchor as the MFC tip: 18 px below-right of the pointer, flipping
        // to the other side of it only when the card would leave the screen.
        const int mx = input.cursor_x(), my = input.cursor_y();
        int x = mx + 18, y = my + 18;
        if (x + bw > W - 4) x = mx - bw - 14;
        if (y + bh > H - 4) y = my - bh - 14;
        if (x < 4) x = 4;
        if (y < 4) y = 4;
        publisher.badge(s, x, y);
        if (badge_surf) cairo_surface_destroy(badge_surf);
        badge_surf = s;
        badge_target = item;
    };

    // Playback chrome: reveals on activity, auto-hides after a short idle.
    bool chrome_visible = false;
    auto last_activity = std::chrono::steady_clock::now();
    // The live panel is an overlay of its own so it can stay up over video.
    auto publish_status = [&] {
        if (!ui.info_visible()) {
            publisher.status_off();
            return;
        }
        cairo_surface_t *s = ui.info_surface();
        publisher.status(s, 8, ui.body_top());
        cairo_surface_destroy(s);
    };
    auto publish_settings = [&] {
        if (!ui.settings_visible()) {
            publisher.settings_off();
            ui.clear_settings_hits();
            return;
        }
        cairo_surface_t *s = ui.settings_surface();
        publisher.settings(s, W - 440, ui.chrome_top());
        cairo_surface_destroy(s);
    };

    // "Chrome up" means the WHOLE chrome, as in 2.1.0: top bar, transport
    // and any panel that was already open.
    auto show_transport = [&](bool touch = true) {
        cairo_surface_t *top = ui.top_surface();
        publisher.top(top, 0, 0);
        cairo_surface_destroy(top);
        cairo_surface_t *ts = ui.transport_surface();
        publisher.transport(ts, 0, H - ui.chrome_bottom());
        cairo_surface_destroy(ts);
        publish_status();
        publish_settings();
        chrome_visible = true;
        if (touch) last_activity = std::chrono::steady_clock::now();
    };
    auto hide_transport = [&] {
        publisher.top_off();
        publisher.transport_off();
        publisher.status_off();
        publisher.settings_off();
        ui.clear_settings_hits();
        publisher.show_cursor(false);
        chrome_visible = false;
    };

    // Track state is declared before play/on_input, which both use it.
    std::vector<std::string> audio_names, sub_names;
    std::vector<long long> audio_ids, sub_ids;
    int audio_sel = 0, sub_sel = 0;
    std::function<void()> refresh_tracks;

    auto play = [&](const Item *item, bool from_start) {
        if (!item) return;
        double resume = from_start ? 0 : item->pos;
        current = item->path;
        index_paused = true;
        publisher.hover_off();
        publisher.badge_off();
        publisher.hide();
        publisher.show_cursor(false);
        show_transport();
        publish_status();
        char start[64];
        snprintf(start, sizeof start, "%.3f", resume > 5 ? resume : 0.0);
        mpv_set_property_string(mpv, "start", start);
        const char *cmd[] = {"loadfile", item->path.c_str(), "replace", nullptr};
        mpv_command(mpv, cmd);
        // Subtitles are Off on every load, per the 2.1.0 contract.
        mpv_set_property_string(mpv, "sid", "no");
        refresh_tracks();
        playing = true;
        paused = false;
        printf("play: %s (resume %.1f)\n", item->path.c_str(), resume);
        fflush(stdout);
    };

    auto finish = [&](bool reached_end) {
        if (!playing) return;
        double pos = prop_double(mpv, "time-pos");
        double dur = prop_double(mpv, "duration");
        if (pos < 0) pos = 0;
        bool finished = reached_end;
        if (!finished && dur > 0)
            finished = (dur - pos) <= 30.0 || (pos / dur >= 0.9 && dur >= 300);
        // WATCHED is gone: a finished title clears its position and returns to
        // NEW instead of moving to a watched shelf.
        catalog.save_state(current, finished ? 0.0 : pos, dur);
        const char *cmd[] = {"stop", nullptr};
        mpv_command(mpv, cmd);
        playing = false;
        paused = false;
        printf("stop: %.1fs / %.1fs finished=%d\n", pos, dur, finished ? 1 : 0);
        fflush(stdout);
        index_paused = false;
        hide_transport();
        publisher.status_off();
        publisher.show_cursor(true);
        ui.invalidate_cards();   // progress bars and "Watched" changed
        ui.layout();
        dirty = true;
        update_badge(nullptr);   // hover re-arms it after the repaint
    };

    int pending_x = -1, pending_y = -1;
    bool pending_hand = false;
    int last_mouse_x = -1, last_mouse_y = -1;
    // Previous / next item in catalog order, as the transport's prev/next do.
    auto play_offset = [&](int dir) {
        const auto &items = catalog.items();
        int idx = -1;
        for (size_t i = 0; i < items.size(); i++)
            if (items[i].path == current) {
                idx = (int)i;
                break;
            }
        if (idx < 0 || items.empty()) return;
        int n = (int)items.size();
        int j = ((idx + dir) % n + n) % n;
        play(&items[j], false);
    };
    auto toggle_mute = [&] {
        char *m = mpv_get_property_string(mpv, "mute");
        bool muted = m && !strcmp(m, "yes");
        mpv_free(m);
        mpv_set_property_string(mpv, "mute", muted ? "no" : "yes");
    };

    auto on_input = [&](const InputEvent &e) {
        if (playing && e.type != InputEvent::MOVE) {
            if (!chrome_visible) show_transport();
            last_activity = std::chrono::steady_clock::now();
        }
        if (e.type == InputEvent::MOVE) {
            if (playing) {
                publisher.show_cursor(true);
                if (!chrome_visible) show_transport();
                last_activity = std::chrono::steady_clock::now();
            }
            // Coalesce: a burst of motion events costs one overlay update,
            // sent after the poll returns, so the pointer never queues up.
            pending_x = e.x;
            pending_y = e.y;
            Hit h = ui.hit_test(e.x, e.y);
            // Breadcrumb segments highlight under the pointer, so a change of
            // that hover state needs one repaint.
            Hit before = ui.hit_test(last_mouse_x, last_mouse_y);
            ui.set_mouse(e.x, e.y);
            last_mouse_x = e.x;
            last_mouse_y = e.y;
            if ((before.kind == Hit::BREADCRUMB) != (h.kind == Hit::BREADCRUMB))
                dirty = true;
            // Everything we draw that answers a click gets the hand pointer.
            pending_hand = h.kind != Hit::NONE;
            const Item *hover = nullptr;
            const UiCard *hc = ui.card_at(h.index);
            if (h.kind == Hit::CARD && hc && hc->kind == UiCard::ITEM)
                hover = hc->item;
            if (hover != ui.hover()) {
                ui.set_hover(hover);
                // Hover is a small moving overlay, not a repaint: the full
                // overlay is 19.8 MB and costs mpv ~45 ms to copy.
                if (!playing) {
                    Hit hh = ui.hit_test(e.x, e.y);
                    int cx, cy, cw, ch;
                    const UiCard *hc =
                        hh.kind == Hit::CARD ? ui.card_at(hh.index) : nullptr;
                    if (hc && ui.card_screen_rect(hh.index, &cx, &cy, &cw, &ch)) {
                        int clip = ui.body_bottom() - cy;
                        if (clip > 4)
                            publisher.hover(cx, cy, cw, ch, hc->chip, clip);
                        else
                            publisher.hover_off();
                    } else {
                        publisher.hover_off();
                    }

                    // Same dwell as the MFC tip: the badge appears only once
                    // the pointer rests on a card, and leaves with it.
                    if (hover) {
                        badge_pending = hover;
                        badge_due = std::chrono::steady_clock::now() +
                                    std::chrono::milliseconds(350);
                        badge_armed = true;
                    } else {
                        badge_armed = false;
                        update_badge(nullptr);
                    }
                }
            }
            return;
        }
        if (e.type == InputEvent::SCROLL) {
            if (ui.info_visible() && ui.info_hit(e.x, e.y)) {
                ui.scroll_info(-e.code * 48);
                dirty = true;
                return;
            }
            if (ui.settings_visible() && ui.settings_hit(e.x, e.y)) {
                ui.scroll_settings(-e.code * 48);
                dirty = true;
                return;
            }
            if (!playing) {
                ui.scroll_by(-e.code * 110);
                dirty = true;
                // The badge is anchored to the pointer, not to a card: once
                // the list moves underneath it, it is stale.
                badge_armed = false;
                update_badge(nullptr);
            }
            return;
        }
        if (e.type == InputEvent::BUTTON && e.down) {
            Hit h = ui.hit_test(e.x, e.y);
            printf("click %d,%d -> kind=%d index=%d (settings_tab=%d)\n", e.x,
                   e.y, (int)h.kind, h.index, ui.settings_tab());
            fflush(stdout);
            switch (h.kind) {
            case Hit::CARD: {
                const UiCard *card = ui.card_at(h.index);
                if (!card) break;
                if (card->kind == UiCard::SHOW) {
                    ui.enter_show(card->title);
                } else if (card->kind == UiCard::SEASON) {
                    ui.enter_season(card->season);
                } else {
                    ui.select(card->item);
                    ui.layout();
                    update_badge(ui.selected());
                }
                dirty = true;
                break;
            }
            case Hit::TAB:
                ui.set_view(h.index);
                dirty = true;
                break;
            case Hit::PLAY:
                play(ui.selected(), false);
                break;
            case Hit::PLAY_BEGIN:
                play(ui.selected(), true);
                break;
            case Hit::SECTION:
                ui.toggle_section(h.index);
                dirty = true;
                break;
            case Hit::TOP_INFO:
                ui.toggle_info();
                // 2.1.0: an explicit toggle brings the chrome up with it.
                if (playing) {
                    if (!chrome_visible)
                        show_transport();
                    else
                        publish_status();
                }
                dirty = true;
                break;
            case Hit::TOP_SETTINGS:
                ui.toggle_settings();
                if (playing) {
                    if (!chrome_visible)
                        show_transport();
                    else
                        publish_settings();
                }
                dirty = true;
                break;
            case Hit::SETTINGS_TAB:
                ui.set_settings_tab(h.index);
                if (playing) publish_settings();
                dirty = true;
                break;
            case Hit::SETTINGS_SECTION:
                ui.toggle_settings_section(h.index);
                if (playing) publish_settings();
                dirty = true;
                break;
            case Hit::SETTINGS_ROW: {
                int page = h.index / 100, row = h.index % 100;
                if (!ui.row_enabled(page, row)) break;
                ui.cycle_row(page, row);
                std::string key = ui.row_key(page, row);
                std::string value = ui.row_value(page, row);
                // Rows that map to real mpv options are applied immediately;
                // the rest are UI state pending their engine work.
                if (key == "target-prim" || key == "target-trc" ||
                    key == "target-peak") {
                    mpv_set_property_string(mpv, key.c_str(), value.c_str());
                }
                // Live audio/subtitle track selection.
                if (key == "pb.audioTrack" && !audio_ids.empty()) {
                    audio_sel = (audio_sel + 1) % (int)audio_ids.size();
                    mpv_set_property_string(
                        mpv, "aid",
                        std::to_string(audio_ids[audio_sel]).c_str());
                    std::vector<std::string> subs;
                    subs.push_back("Off");
                    for (auto &s : sub_names) subs.push_back(s);
                    ui.set_tracks(audio_names, audio_sel, subs, sub_sel);
                    value = audio_names[audio_sel];
                } else if (key == "pb.subTrack") {
                    int n = (int)sub_names.size() + 1;
                    sub_sel = (sub_sel + 1) % n;
                    if (sub_sel == 0)
                        mpv_set_property_string(mpv, "sid", "no");
                    else
                        mpv_set_property_string(
                            mpv, "sid",
                            std::to_string(sub_ids[sub_sel - 1]).c_str());
                    std::vector<std::string> subs;
                    subs.push_back("Off");
                    for (auto &s : sub_names) subs.push_back(s);
                    ui.set_tracks(audio_names, audio_sel, subs, sub_sel);
                    value = subs[sub_sel];
                } else if (key == "audio.mode") {
                    // Bitstream needs a sink that accepts IEC958 passthrough.
                    // A monitor with stereo speakers has none: enabling it
                    // there goes silent, so keep PCM and say why.
                    bool passthrough = false;
                    if (FILE *p = popen(
                            "wpctl inspect @DEFAULT_AUDIO_SINK@ 2>/dev/null "
                            "| grep -ci iec958",
                            "r")) {
                        int v = 0;
                        if (fscanf(p, "%d", &v) == 1) passthrough = v > 0;
                        pclose(p);
                    }
                    if (value == "Bitstream" && !passthrough) {
                        ui.cycle_row(page, row);   // revert to PCM
                        value = ui.row_value(page, row);
                        printf("audio: bitstream unsupported by sink "
                               "(no IEC958 passthrough); PCM kept\n");
                        fflush(stdout);
                        mpv_set_property_string(mpv, "audio-spdif", "");
                    } else {
                        mpv_set_property_string(
                            mpv, "audio-spdif",
                            value == "Bitstream"
                                ? "ac3,eac3,dts,dts-hd,truehd"
                                : "");
                    }
                }
                printf("setting %s = %s\n", key.c_str(), value.c_str());
                fflush(stdout);
                if (playing) publish_settings();
                dirty = true;
                break;
            }
            case Hit::TOP_PRESET:
                ui.cycle_preset();
                dirty = true;
                break;
            case Hit::TOP_MIN:
                printf("minimize: no window manager on DRM\n");
                fflush(stdout);
                break;
            case Hit::TOP_CLOSE:
                quit = true;
                break;
            case Hit::BOT_NLS:
                ui.toggle_nls();
                dirty = true;
                break;
            case Hit::BOT_PAUSE:
                if (playing) {
                    paused = !paused;
                    mpv_set_property_string(mpv, "pause", paused ? "yes" : "no");
                }
                break;
            case Hit::BOT_STOP:
                if (playing) finish(false);
                break;
            case Hit::BOT_PREV:
                play_offset(-1);
                break;
            case Hit::BOT_NEXT:
                play_offset(1);
                break;
            case Hit::BOT_REW: {
                const char *c[] = {"seek", "-30", "relative", nullptr};
                if (playing) mpv_command(mpv, c);
                break;
            }
            case Hit::BOT_FF: {
                const char *c[] = {"seek", "30", "relative", nullptr};
                if (playing) mpv_command(mpv, c);
                break;
            }
            case Hit::BOT_MUTE:
                toggle_mute();
                break;
            case Hit::VOLUME:
                // Volume groove: x within the control sets 0-100.
                if (h.w > 0) {
                    double f = (double)(e.x - h.x) / h.w;
                    f = std::max(0.0, std::min(1.0, f));
                    int vol = (int)(f * 100);
                    mpv_set_property_string(mpv, "volume",
                                            std::to_string(vol).c_str());
                }
                break;
            case Hit::SEEK:
                if (playing && ui.seek_target(e.x) > 0) {
                    const char *c[] = {"seek",
                                       std::to_string(ui.seek_target(e.x)).c_str(),
                                       "absolute", nullptr};
                    mpv_command(mpv, c);
                }
                break;
            case Hit::BREADCRUMB:
                if (h.index == 0)
                    ui.goto_shows();
                else
                    ui.goto_show_level();
                dirty = true;
                badge_armed = false;
                update_badge(nullptr);
                break;
            default:
                break;
            }
            return;
        }
        if (e.type != InputEvent::KEY) return;

        // Keyboard map transcribed from native_ui.cpp:10539-10586.
        auto seek_rel = [&](int secs) {
            const char *c[] = {"seek", std::to_string(secs).c_str(),
                               "relative", nullptr};
            mpv_command(mpv, c);
        };
        auto vol_delta = [&](int d) {
            double v = prop_double(mpv, "volume");
            if (v < 0) v = 100;
            int nv = std::max(0, std::min(130, (int)v + d));
            mpv_set_property_string(mpv, "volume", std::to_string(nv).c_str());
        };
        auto seek_pct = [&](int pct) {
            char b[32];
            snprintf(b, sizeof b, "%d%%", pct);
            const char *c[] = {"seek", b, "absolute-percent", nullptr};
            mpv_command(mpv, c);
        };
        if (playing) {
            switch (e.code) {
            case KEY_ESC:
                // Ladder: chrome first, then stop to library.
                if (chrome_visible)
                    hide_transport();
                else
                    finish(false);
                break;
            case KEY_BACKSPACE:
                finish(false);
                break;
            case KEY_SPACE:
            case KEY_ENTER:
            case KEY_KPENTER: {
                paused = !paused;
                mpv_set_property_string(mpv, "pause", paused ? "yes" : "no");
                break;
            }
            case KEY_LEFT: {
                int step = 10;
                seek_rel(-step);
                break;
            }
            case KEY_RIGHT: {
                int step = 10;
                seek_rel(step);
                break;
            }
            case KEY_UP:   // 2.1.0: Up toggles the chrome
                if (chrome_visible)
                    hide_transport();
                else
                    show_transport();
                break;
            case KEY_DOWN:
                vol_delta(-5);
                break;
            case KEY_HOME: {
                const char *c[] = {"seek", "0", "absolute", nullptr};
                mpv_command(mpv, c);
                break;
            }
            case KEY_END: {
                const char *c[] = {"seek", "100", "absolute-percent", nullptr};
                mpv_command(mpv, c);
                break;
            }
            case KEY_PAGEDOWN: {
                const char *c[] = {"add", "chapter", "1", nullptr};
                mpv_command(mpv, c);
                break;
            }
            case KEY_PAGEUP: {
                const char *c[] = {"add", "chapter", "-1", nullptr};
                mpv_command(mpv, c);
                break;
            }
            case KEY_I:
                // Info panel over video (2.1.0 top-bar panel).
                ui.toggle_info();
                if (chrome_visible)
                    publish_status();
                else
                    show_transport();
                break;
            case KEY_P: {
                // Snapshot of the rendered frame for the web remote. Freeze
                // first so the frame shown is the frame saved; the grab itself
                // is issued from the loop once any seek has settled.
                if (!paused) {
                    paused = true;
                    mpv_set_property_string(mpv, "pause", "yes");
                }
                snap_pending = true;
                break;
            }
            case KEY_M: {
                char *m = mpv_get_property_string(mpv, "mute");
                bool muted = m && !strcmp(m, "yes");
                mpv_free(m);
                mpv_set_property_string(mpv, "mute", muted ? "no" : "yes");
                break;
            }
            case KEY_N:
                ui.toggle_nls();
                break;
            case KEY_S:
                finish(false);
                break;
            case KEY_MINUS: case KEY_KPMINUS:
                vol_delta(-5);
                break;
            case KEY_EQUAL: case KEY_KPPLUS:
                vol_delta(5);
                break;
            default:
                if (e.code >= KEY_0 && e.code <= KEY_9)
                    seek_pct((e.code - KEY_0) * 10);
                break;
            }
            return;
        }

        switch (e.code) {
        case KEY_LEFT:
            ui.move_selection(-1, 0); dirty = true; update_badge(ui.selected()); break;
        case KEY_RIGHT:
            ui.move_selection(1, 0); dirty = true; update_badge(ui.selected()); break;
        case KEY_UP:
            ui.move_selection(0, -1); dirty = true; update_badge(ui.selected()); break;
        case KEY_DOWN:
            ui.move_selection(0, 1); dirty = true; update_badge(ui.selected()); break;
        case KEY_PAGEUP:
            ui.scroll_by(-(H / 2)); dirty = true;
            badge_armed = false; update_badge(nullptr); break;
        case KEY_PAGEDOWN:
            ui.scroll_by(H / 2); dirty = true;
            badge_armed = false; update_badge(nullptr); break;
        case KEY_HOME:
            ui.scroll_by(-1000000); dirty = true;
            badge_armed = false; update_badge(nullptr); break;
        case KEY_END:
            ui.scroll_by(1000000); dirty = true;
            badge_armed = false; update_badge(nullptr); break;
        case KEY_ENTER:
        case KEY_KPENTER:
        case KEY_SPACE: {
            const UiCard *card = ui.card_at(ui.selection_index());
            if (card && card->kind == UiCard::SHOW) {
                ui.enter_show(card->title);
                dirty = true;
            } else if (card && card->kind == UiCard::SEASON) {
                ui.enter_season(card->season);
                dirty = true;
            } else if (card && card->kind == UiCard::ITEM) {
                play(card->item, false);
            }
            break;
        }
        case KEY_M: ui.set_view(0); dirty = true; break;
        case KEY_T: ui.set_view(1); dirty = true; break;
        case KEY_F: ui.set_view(2); dirty = true; break;
        case KEY_I: ui.toggle_info(); dirty = true; break;
        case KEY_ESC:
        case KEY_BACKSPACE:
            // Inside TV, Back pops one level (episodes -> seasons -> shows).
            if (!ui.back()) {
                ui.select(nullptr);
                ui.layout();
            }
            dirty = true;
            badge_armed = false;
            update_badge(nullptr);
            break;
        default:
            break;
        }
    };

    if (getenv("SPIKE_SETTINGS")) {
        ui.toggle_settings();
        ui.layout();
        ui.paint(surface);
        publisher.set(surface, W, H);
        for (int i = 0; i < 3; i++) {
            Hit h = ui.hit_test(W - 440 + 46, 56 + 16 + 78 * i + 35);
            printf("PROBE tab%d -> kind=%d index=%d\n", i, (int)h.kind,
                   h.index);
        }
        // Drive a real click through the input path on tab 1.
        InputEvent ev;
        ev.type = InputEvent::BUTTON;
        ev.code = 1;
        ev.down = true;
        ev.x = W - 440 + 46;
        ev.y = 56 + 16 + 78 + 35;
        on_input(ev);
        printf("PROBE after click: tab=%d dirty=%d\n", ui.settings_tab(),
               (int)dirty);
        ui.paint(surface);
        publisher.set(surface, W, H);
        printf("PROBE repainted, tab=%d\n", ui.settings_tab());
        fflush(stdout);
    }

    publisher.show_cursor(true);
    if (!first_file.empty()) {
        for (const auto &it : catalog.items())
            if (it.path == first_file) {
                ui.select(&it);
                play(&it, false);
                break;
            }
    }

    auto last_state = std::chrono::steady_clock::now();
    auto last_save = std::chrono::steady_clock::now();
    std::string facts_shown_path;
    Facts facts_shown;

    // ---- SoC telemetry ----------------------------------------------------
    struct SysStats {
        long long prev_total = 0, prev_idle = 0;
        int cpu = 0, gpu = 0, gpu_mhz = 0, ddr = 0;
        int soc_c = 0, gpu_c = 0, npu_c = 0;
        int mhz0 = 0, mhz4 = 0, mhz6 = 0;
        int mem_pct = 0, mem_used_mb = 0;
        double load1 = 0;
    } sys;
    auto rd_int = [](const char *path) -> long long {
        FILE *f = fopen(path, "r");
        if (!f) return -1;
        long long v = -1;
        if (fscanf(f, "%lld", &v) != 1) v = -1;
        fclose(f);
        return v;
    };
    auto sample_sys = [&] {
        // CPU: delta of busy vs total in /proc/stat.
        if (FILE *f = fopen("/proc/stat", "r")) {
            char line[256];
            if (fgets(line, sizeof line, f)) {
                long long v[8] = {0};
                if (sscanf(line, "cpu %lld %lld %lld %lld %lld %lld %lld %lld",
                           &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
                           &v[7]) >= 4) {
                    long long idle = v[3] + v[4];
                    long long total = 0;
                    for (int i = 0; i < 8; i++) total += v[i];
                    if (sys.prev_total > 0 && total > sys.prev_total) {
                        long long dt = total - sys.prev_total;
                        long long di = idle - sys.prev_idle;
                        sys.cpu = (int)((dt - di) * 100 / dt);
                    }
                    sys.prev_total = total;
                    sys.prev_idle = idle;
                }
            }
            fclose(f);
        }
        // GPU / DDR load: "NN@FREQHz" from devfreq.
        auto devfreq = [&](const char *path, int *load, int *mhz) {
            FILE *f = fopen(path, "r");
            if (!f) return;
            int pct = 0;
            long long hz = 0;
            if (fscanf(f, "%d@%lldHz", &pct, &hz) >= 1) {
                if (load) *load = pct;
                if (mhz) *mhz = (int)(hz / 1000000);
            }
            fclose(f);
        };
        devfreq("/sys/class/devfreq/fb000000.gpu/load", &sys.gpu, &sys.gpu_mhz);
        devfreq("/sys/class/devfreq/dmc/load", &sys.ddr, nullptr);
        if (sys.gpu_mhz == 0)
            sys.gpu_mhz = (int)(rd_int(
                              "/sys/class/devfreq/fb000000.gpu/cur_freq") /
                          1000000);
        // Temperatures (millidegrees).
        long long t = rd_int("/sys/class/thermal/thermal_zone0/temp");
        if (t > 0) sys.soc_c = (int)(t / 1000);
        t = rd_int("/sys/class/thermal/thermal_zone5/temp");
        if (t > 0) sys.gpu_c = (int)(t / 1000);
        t = rd_int("/sys/class/thermal/thermal_zone6/temp");
        if (t > 0) sys.npu_c = (int)(t / 1000);
        // CPU cluster frequencies (kHz).
        sys.mhz0 = (int)(rd_int(
                         "/sys/devices/system/cpu/cpufreq/policy0/"
                         "scaling_cur_freq") / 1000);
        sys.mhz4 = (int)(rd_int(
                         "/sys/devices/system/cpu/cpufreq/policy4/"
                         "scaling_cur_freq") / 1000);
        sys.mhz6 = (int)(rd_int(
                         "/sys/devices/system/cpu/cpufreq/policy6/"
                         "scaling_cur_freq") / 1000);
        // Memory.
        long long total = 0, avail = 0;
        if (FILE *f = fopen("/proc/meminfo", "r")) {
            char key[64];
            long long v;
            char unit[8];
            while (fscanf(f, "%63s %lld %7s", key, &v, unit) == 3) {
                if (!strcmp(key, "MemTotal:")) total = v;
                else if (!strcmp(key, "MemAvailable:")) avail = v;
                if (total && avail) break;
            }
            fclose(f);
        }
        if (total > 0) {
            sys.mem_pct = (int)((total - avail) * 100 / total);
            sys.mem_used_mb = (int)((total - avail) / 1024);
        }
        if (FILE *f = fopen("/proc/loadavg", "r")) {
            if (fscanf(f, "%lf", &sys.load1) != 1) sys.load1 = 0;
            fclose(f);
        }
    };

    
    // Enumerate the file's audio/subtitle tracks from mpv and publish them to
    // the Playback rows (AUDIO > Track, SUBTITLES > Track).
    refresh_tracks = [&] {
        audio_names.clear();
        sub_names.clear();
        audio_ids.clear();
        sub_ids.clear();
        audio_sel = 0;
        sub_sel = 0;
        mpv_node node;
        if (mpv_get_property(mpv, "track-list", MPV_FORMAT_NODE, &node) >= 0) {
            if (node.format == MPV_FORMAT_NODE_ARRAY && node.u.list) {
                int aseen = -1, sseen = -1;
                for (int i = 0; i < node.u.list->num; i++) {
                    mpv_node *e = &node.u.list->values[i];
                    if (e->format != MPV_FORMAT_NODE_MAP || !e->u.list) continue;
                    std::string type, title, lang, codec;
                    long long id = 0;
                    int channels = 0;
                    bool selected = false;
                    for (int k = 0; k < e->u.list->num; k++) {
                        std::string key = e->u.list->keys[k];
                        mpv_node &v = e->u.list->values[k];
                        if (key == "type" && v.format == MPV_FORMAT_STRING)
                            type = v.u.string;
                        else if (key == "id" && v.format == MPV_FORMAT_INT64)
                            id = v.u.int64;
                        else if (key == "selected" && v.format == MPV_FORMAT_FLAG)
                            selected = v.u.flag != 0;
                        else if (key == "title" && v.format == MPV_FORMAT_STRING)
                            title = v.u.string;
                        else if (key == "lang" && v.format == MPV_FORMAT_STRING)
                            lang = v.u.string;
                        else if (key == "codec" && v.format == MPV_FORMAT_STRING)
                            codec = v.u.string;
                        else if (key == "demux-channel-count" &&
                                 v.format == MPV_FORMAT_INT64)
                            channels = (int)v.u.int64;
                    }
                    // Friendly names: "English · TrueHD 7.1 · Dolby Atmos".
                    char label[192];
                    static const struct { const char *code, *name; } langs[] = {
                        {"en", "English"},   {"eng", "English"},
                        {"ta", "Tamil"},     {"tam", "Tamil"},
                        {"te", "Telugu"},    {"tel", "Telugu"},
                        {"hi", "Hindi"},     {"hin", "Hindi"},
                        {"kn", "Kannada"},   {"kan", "Kannada"},
                        {"ml", "Malayalam"}, {"mal", "Malayalam"},
                        {"bn", "Bengali"},   {"ben", "Bengali"},
                        {"mr", "Marathi"},   {"mar", "Marathi"},
                        {"gu", "Gujarati"},  {"guj", "Gujarati"},
                        {"pa", "Punjabi"},   {"pan", "Punjabi"},
                        {"ur", "Urdu"},      {"urd", "Urdu"},
                        {"fr", "French"},    {"fre", "French"},
                        {"fra", "French"},
                        {"de", "German"},    {"ger", "German"},
                        {"deu", "German"},
                        {"es", "Spanish"},   {"spa", "Spanish"},
                        {"it", "Italian"},   {"ita", "Italian"},
                        {"pt", "Portuguese"},{"por", "Portuguese"},
                        {"nl", "Dutch"},     {"dut", "Dutch"},
                        {"nld", "Dutch"},
                        {"sv", "Swedish"},   {"swe", "Swedish"},
                        {"no", "Norwegian"}, {"nor", "Norwegian"},
                        {"da", "Danish"},    {"dan", "Danish"},
                        {"fi", "Finnish"},   {"fin", "Finnish"},
                        {"pl", "Polish"},    {"pol", "Polish"},
                        {"cs", "Czech"},     {"cze", "Czech"},
                        {"ces", "Czech"},
                        {"sk", "Slovak"},    {"slo", "Slovak"},
                        {"slk", "Slovak"},
                        {"hu", "Hungarian"}, {"hun", "Hungarian"},
                        {"ro", "Romanian"},  {"rum", "Romanian"},
                        {"ron", "Romanian"},
                        {"el", "Greek"},     {"gre", "Greek"},
                        {"ell", "Greek"},
                        {"tr", "Turkish"},   {"tur", "Turkish"},
                        {"ru", "Russian"},   {"rus", "Russian"},
                        {"uk", "Ukrainian"}, {"ukr", "Ukrainian"},
                        {"ar", "Arabic"},    {"ara", "Arabic"},
                        {"fa", "Persian"},   {"per", "Persian"},
                        {"fas", "Persian"},
                        {"he", "Hebrew"},    {"heb", "Hebrew"},
                        {"ja", "Japanese"},  {"jpn", "Japanese"},
                        {"ko", "Korean"},    {"kor", "Korean"},
                        {"zh", "Chinese"},   {"chi", "Chinese"},
                        {"zho", "Chinese"},
                        {"th", "Thai"},      {"tha", "Thai"},
                        {"vi", "Vietnamese"},{"vie", "Vietnamese"},
                        {"id", "Indonesian"},{"ind", "Indonesian"},
                        {"ms", "Malay"},     {"msa", "Malay"},
                        {"may", "Malay"},
                        {"fil", "Filipino"}, {"tl", "Filipino"},
                        {"sr", "Serbian"},   {"srp", "Serbian"},
                        {"hr", "Croatian"},  {"hrv", "Croatian"},
                        {"bg", "Bulgarian"}, {"bul", "Bulgarian"},
                        {"ca", "Catalan"},   {"cat", "Catalan"},
                        {"is", "Icelandic"}, {"ice", "Icelandic"},
                        {"isl", "Icelandic"},
                    };
                    static const struct { const char *codec, *pretty; } codecs[] = {
                        {"truehd", "TrueHD"}, {"eac3", "E-AC-3"},
                        {"ac3", "AC-3"},      {"dts", "DTS"},
                        {"aac", "AAC"},       {"flac", "FLAC"},
                        {"opus", "Opus"},     {"pcm", "PCM"},
                        {"subrip", "SRT"},    {"ass", "ASS"},
                        {"hdmv_pgs_subtitle", "PGS"},
                        {"dvd_subtitle", "DVD"},
                    };
                    std::string lang_name = lang;
                    for (auto &l : langs)
                        if (lang == l.code) { lang_name = l.name; break; }
                    std::string codec_pretty = codec;
                    for (auto &c : codecs)
                        if (codec == c.codec) { codec_pretty = c.pretty; break; }
                    std::string ch;
                    if (channels >= 8) ch = "7.1";
                    else if (channels == 6) ch = "5.1";
                    else if (channels == 2) ch = "2.0";
                    else if (channels == 1) ch = "1.0";
                    std::string name;
                    if (!lang_name.empty() && lang_name != "und")
                        name = lang_name;
                    if (!codec_pretty.empty() && type == "audio")
                        name += (name.empty() ? "" : " · ") + codec_pretty +
                                (ch.empty() ? "" : " " + ch);
                    if (!title.empty() && title != lang_name)
                        name += (name.empty() ? "" : " · ") + title;
                    if (name.empty()) {
                        // Never fall back to a bare id.
                        name = type == "sub"
                                   ? "Subtitle " +
                                         std::to_string(sub_names.size() + 1)
                                   : "Track " +
                                         std::to_string(audio_names.size() + 1);
                    }
                    // Same-language duplicates need a differentiator.
                    for (auto &existing : (type == "sub" ? sub_names
                                                         : audio_names))
                        if (existing == name) {
                            name += "  " + std::to_string(id);
                            break;
                        }
                    snprintf(label, sizeof label, "%s", name.c_str());
                    if (type == "audio") {
                        if (selected) aseen = (int)audio_names.size();
                        audio_names.push_back(label);
                        audio_ids.push_back(id);
                    } else if (type == "sub") {
                        if (selected) sseen = (int)sub_names.size() + 1;
                        sub_names.push_back(label);
                        sub_ids.push_back(id);
                    }
                }
                if (aseen >= 0) audio_sel = aseen;
                if (sseen >= 0) sub_sel = sseen;
            }
            mpv_free_node_contents(&node);
        }
        std::vector<std::string> subs;
        subs.push_back("Off");
        for (auto &s : sub_names) subs.push_back(s);
        ui.set_tracks(audio_names, audio_sel, subs, sub_sel);
    };
    while (!quit) {
        // PHONE REMOTE: replay queued buttons as the same key events the
        // keyboard produces, so there is exactly one input map.
        {
            std::string act;
            while (remote.pop(&act)) {
                static const struct {
                    const char *name;
                    int key;
                } kMap[] = {
                    {"up", KEY_UP}, {"down", KEY_DOWN}, {"left", KEY_LEFT},
                    {"right", KEY_RIGHT}, {"ok", KEY_ENTER},
                    {"back", KEY_ESC}, {"home", KEY_HOME},
                    {"play_pause", KEY_SPACE}, {"stop", KEY_S},
                    {"seek_back", KEY_LEFT}, {"seek_fwd", KEY_RIGHT},
                    {"chapter_prev", KEY_PAGEUP}, {"chapter_next", KEY_PAGEDOWN},
                    {"vol_up", KEY_EQUAL}, {"vol_down", KEY_MINUS},
                    {"mute", KEY_M}, {"info", KEY_I}, {"snapshot", KEY_P},
                    {"movies", KEY_M}, {"shows", KEY_T}, {"folders", KEY_F},
                };
                int code = 0;
                for (const auto &m : kMap)
                    if (act == m.name) {
                        code = m.key;
                        break;
                    }
                if (!code) continue;
                InputEvent re{};
                re.type = InputEvent::KEY;
                re.code = code;
                re.down = true;
                on_input(re);
            }
        }
        // Status the remote page renders (selection, now playing, position).
        {
            static auto lastPub = std::chrono::steady_clock::now();
            auto tnow = std::chrono::steady_clock::now();
            if (std::chrono::duration<double>(tnow - lastPub).count() >= 0.25) {
                lastPub = tnow;
                RemoteServer::Status st;
                if (const UiCard *c = ui.card_at(ui.selection_index()))
                    st.selected = c->title;
                st.playing = playing;
                st.paused = paused;
                st.view = ui.view();
                st.pos = prop_double(mpv, "time-pos");
                st.dur = prop_double(mpv, "duration");
                if (playing) {
                    // Prefer the catalog title: mpv's media-title for a BDMV
                    // stream is the raw file name (e.g. "00018.m2ts").
                    for (const auto &it : catalog.items())
                        if (it.path == current) {
                            st.title = it.title;
                            break;
                        }
                    if (st.title.empty()) {
                        char *t = mpv_get_property_string(mpv, "media-title");
                        if (t) {
                            st.title = t;
                            mpv_free(t);
                        }
                    }
                } else {
                    st.title = st.selected;
                }
                remote.publish(st);
                // Deferred PNG grab: wait until the seek has completed.
                if (snap_pending) {
                    char *seeking = mpv_get_property_string(mpv, "seeking");
                    const bool busy = seeking && !strcmp(seeking, "yes");
                    mpv_free(seeking);
                    if (!busy) {
                        const char *c[] = {"screenshot-to-file",
                                           "/tmp/remote_snapshot.png",
                                           "video", nullptr};
                        mpv_command(mpv, c);
                        snap_pending = false;
                    }
                }
            }
        }
        // One-second refresh of the transport and the Info panel.
        auto now_t = std::chrono::steady_clock::now();
        if (std::chrono::duration<double>(now_t - last_state).count() >= 0.5) {
            last_state = now_t;
            sample_sys();
            double pos = playing ? prop_double(mpv, "time-pos") : 0;
            double dur = playing ? prop_double(mpv, "duration") : 0;
            ui.set_playback(pos < 0 ? 0 : pos, dur < 0 ? 0 : dur, paused,
                            playing);
            if (playing) refresh_tracks();
            // Stutter attribution: log a snapshot the moment mpv reports a
            // dropped frame, plus a baseline every 5 s.
            if (playing) {
                static long long last_drops = -1, last_dec = -1;
                char *dv = mpv_get_property_string(mpv, "frame-drop-count");
                char *dv2 =
                    mpv_get_property_string(mpv, "decoder-frame-drop-count");
                char *cv = mpv_get_property_string(mpv, "demuxer-cache-duration");
                char *bv = mpv_get_property_string(mpv, "cache-buffering-state");
                long long drops = dv ? atoll(dv) : 0;
                long long dec = dv2 ? atoll(dv2) : 0;
                if ((last_drops >= 0 && drops > last_drops) ||
                    (last_dec >= 0 && dec > last_dec)) {
                    printf("STUTTER drops=%lld(dec %lld) cpu=%d%% gpu=%d%%@%d "
                           "ddr=%d%% soc=%dC mem=%d%% cache=%s buf=%s\n",
                           drops, dec, sys.cpu, sys.gpu, sys.gpu_mhz, sys.ddr,
                           sys.soc_c, sys.mem_pct, cv ? cv : "?",
                           bv ? bv : "?");
                    fflush(stdout);
                }
                last_drops = drops;
                last_dec = dec;
                mpv_free(dv);
                mpv_free(dv2);
                mpv_free(cv);
                mpv_free(bv);
                static auto last_base = std::chrono::steady_clock::now();
                if (std::chrono::duration<double>(now_t - last_base).count() >
                    5.0) {
                    last_base = now_t;
                    char *fps = mpv_get_property_string(mpv,
                                                        "estimated-vf-fps");
                    char *dfps = mpv_get_property_string(mpv, "display-fps");
                    char *cfps = mpv_get_property_string(mpv, "container-fps");
                    printf("stats: cpu=%d%% gpu=%d%%@%dMHz ddr=%d%% soc=%dC "
                           "gpuT=%dC mem=%d%% vf=%s content=%s display=%s "
                           "drops=%lld\n",
                           sys.cpu, sys.gpu, sys.gpu_mhz, sys.ddr, sys.soc_c,
                           sys.gpu_c, sys.mem_pct, fps ? fps : "?",
                           cfps ? cfps : "?", dfps ? dfps : "?", drops);
                    fflush(stdout);
                    mpv_free(fps);
                    mpv_free(dfps);
                    mpv_free(cfps);
                }
            }
            if (playing) {
                static unsigned long last_s = 0, last_r = 0;
                unsigned long s = publisher.cursor_sends();
                unsigned long r = publisher.cursor_replies();
                if (s != last_s || r != last_r) {
                    printf("cursor: sends=%lu replies=%lu (+%lu/+%lu)\n", s, r,
                           s - last_s, r - last_r);
                    fflush(stdout);
                    last_s = s;
                    last_r = r;
                }
            }
            // Persist the position while playing: a crash, a restart or a
            // power cut must not lose the resume point.
            if (playing && dur > 0 && pos > 5 &&
                std::chrono::duration<double>(now_t - last_save).count() >= 30) {
                catalog.save_state(current, pos, dur);
                last_save = now_t;
            }
            if (ui.info_visible()) {
                std::vector<Ui::StatusRow> rows;
                auto sect = [&](const char *s) {
                    Ui::StatusRow r;
                    r.section = true;
                    r.key = s;
                    rows.push_back(r);
                };
                auto add = [&](const char *k, const std::string &v) {
                    Ui::StatusRow r;
                    r.key = k;
                    r.value = v.empty() ? "—" : v;
                    rows.push_back(r);
                };
                auto pstr = [&](const char *name) {
                    char *v = mpv_get_property_string(mpv, name);
                    std::string s = v && *v ? v : "—";
                    mpv_free(v);
                    return s;
                };
                auto pnum = [&](const char *name) {
                    double d = 0;
                    if (mpv_get_property(mpv, name, MPV_FORMAT_DOUBLE, &d) < 0)
                        return std::string("—");
                    char b[64];
                    snprintf(b, sizeof b, "%.0f", d);
                    return std::string(b);
                };
                char b[256];

                // Facts for the playing title (bitrate, HDR metadata).
                if (playing && current != facts_shown_path) {
                    facts_shown_path = current;
                    Facts f;
                    facts_store.load(current, f);
                    facts_shown = f;
                }
                const Facts &f = facts_shown;

                sect("VIDEO SOURCE");
                std::string vw = pnum("width"), vh = pnum("height");
                add("RESOLUTION", vw + " × " + vh);
                std::string dw = pnum("display-width"), dh = pnum("display-height");
                if (dw != "—" && dh != "—") {
                    double a = atof(dw.c_str()), hgt = atof(dh.c_str());
                    snprintf(b, sizeof b, "%s × %s · %.2f:1", dw.c_str(),
                             dh.c_str(), hgt > 0 ? a / hgt : 0);
                    add("DISPLAY", b);
                } else {
                    add("DISPLAY", "—");
                }
                std::string pf = pstr("video-params/pixelformat");
                if (pf == "p010") add("PIXEL FORMAT", "YCbCr 4:2:0 · 10-bit");
                else if (pf == "p210") add("PIXEL FORMAT", "YCbCr 4:2:2 · 10-bit");
                else if (pf == "yuv420p") add("PIXEL FORMAT", "YCbCr 4:2:0 · 8-bit");
                else if (pf == "nv12") add("PIXEL FORMAT", "YCbCr 4:2:0 · 8-bit");
                else if (pf == "yuv444p") add("PIXEL FORMAT", "YCbCr 4:4:4 · 8-bit");
                else add("PIXEL FORMAT", pf == "—" ? "—" : pf);
                std::string prim = pstr("video-params/primaries");
                if (f.dv_profile > 0) add("COLORSPACE", "Dolby Vision");
                else if (prim == "bt.2020") add("COLORSPACE", "BT.2020");
                else if (prim == "bt.709") add("COLORSPACE", "BT.709");
                else if (prim == "bt.601") add("COLORSPACE", "BT.601");
                else add("COLORSPACE", "—");
                std::string trc = pstr("video-params/gamma");
                if (f.dv_profile > 0) add("TRANSFER (EOTF)", "Dolby Vision");
                else if (trc == "pq") add("TRANSFER (EOTF)", "PQ (HDR10)");
                else if (trc == "hlg") add("TRANSFER (EOTF)", "HLG");
                else if (trc == "bt.1886") add("TRANSFER (EOTF)", "BT.1886");
                else if (trc == "srgb") add("TRANSFER (EOTF)", "sRGB");
                else add("TRANSFER (EOTF)", trc == "—" ? "—" : trc);
                std::string cfps = pstr("container-fps");
                if (cfps == "—") cfps = pstr("estimated-vf-fps");
                add("SOURCE FPS", cfps == "—" ? "—" : cfps + " fps");
                if (f.dv_profile > 0) add("HDR FORMAT", "Dolby Vision");
                else if (trc == "hlg") add("HDR FORMAT", "HLG");
                else if (trc == "pq") add("HDR FORMAT", "HDR10 / PQ");
                else add("HDR FORMAT", "SDR");
                if (f.bitrate > 0) {
                    snprintf(b, sizeof b, "≈ %.3f Gbps", f.bitrate / 1e9);
                    add("BITRATE", b);
                } else add("BITRATE", "—");
                snprintf(b, sizeof b, "%d nits", f.cll);
                add("MAXCLL", f.cll > 0 ? b : "—");
                snprintf(b, sizeof b, "%d nits", f.fall);
                add("MAXFALL", f.fall > 0 ? b : "—");
                snprintf(b, sizeof b, "%d nits", f.master_max);
                add("MASTERING MAX", f.master_max > 0 ? b : "—");
                if (f.master_min > 0) {
                    snprintf(b, sizeof b, "%.4f nits",
                             f.master_min / 10000.0);
                    add("MASTERING MIN", b);
                } else add("MASTERING MIN", "—");

                sect("TONE MAPPING");
                add("ALGORITHM", ui.row_value(0, 0));
                add("ZION GRADE", "Not available in this build");
                add("FRAME PEAK", "—");
                add("APL (AVG)", "—");
                add("TARGET PEAK", pnum("target-peak") + " nits");

                if (ui.nls()) {
                    sect("NON-LINEAR STRETCH");
                    add("BARS REMOVED", "—");
                    add("MAX COST (100 %)", "—");
                    add("COST NOW", "—");
                    add("WARP H / V", "—");
                    add("MAX DISTORTION", "—");
                    add("POST-NLS X-CROP", "—");
                    add("POST-NLS Y-CROP", "—");
                    add("FILLING", "—");
                    add("GEOM CROP", "—");
                }

                sect("PERFORMANCE");
                add("DISPLAY FPS", pnum("display-fps") + " fps");
                add("DROPPED FRAMES", pnum("frame-drop-count"));
                add("DELAYED FRAMES", pnum("vo-delayed-frame-count"));
                add("STATE", playing ? (paused ? "PAUSED" : "PLAYING") : "IDLE");

                sect("RENDER CHAIN");
                add("RENDERER RECV", "—");
                add("DELIVERED", "—");
                add("SKIPPED", "—");
                add("GATE DROPPED", "—");
                add("QUEUE DROP", "—");
                add("RENEGOTIATIONS", "—");
                add("PRESENT LAG", "—");
                add("STREAM TIME", playing ? Catalog::clock_text(pos) : "—");

                // SoC telemetry: this is what "is the board keeping up?"
                // actually looks like per step.
                sect("SYSTEM");
                snprintf(b, sizeof b, "%d %%", sys.cpu);
                add("CPU USAGE", b);
                snprintf(b, sizeof b, "%d / %d / %d MHz", sys.mhz0, sys.mhz4,
                         sys.mhz6);
                add("CPU FREQ", b);
                snprintf(b, sizeof b, "%d %% @ %d MHz", sys.gpu, sys.gpu_mhz);
                add("GPU LOAD", b);
                snprintf(b, sizeof b, "%d %%", sys.ddr);
                add("DDR LOAD", b);
                snprintf(b, sizeof b, "%d °C", sys.soc_c);
                add("SOC TEMP", b);
                snprintf(b, sizeof b, "%d °C", sys.gpu_c);
                add("GPU TEMP", b);
                snprintf(b, sizeof b, "%d MB used · %d %%", sys.mem_used_mb,
                         sys.mem_pct);
                add("MEMORY", b);
                snprintf(b, sizeof b, "%.2f", sys.load1);
                add("LOAD AVG", b);

                ui.set_status_rows(rows);
                // While a file plays, the library overlay is hidden: publish
                // the panel on its own so it stays live over the picture.
                if (playing && chrome_visible) publish_status();
                dirty = true;
            } else if (playing && chrome_visible) {
                show_transport(false);   // refresh without resetting the idle timer
            }
        }
        while (true) {
            mpv_event *ev = mpv_wait_event(mpv, 0);
            if (!ev || ev->event_id == MPV_EVENT_NONE) break;
            if (ev->event_id == MPV_EVENT_COMMAND_REPLY &&
                ev->reply_userdata == Publisher::CURSOR_REPLY) {
                publisher.cursor_reply();
            } else if (ev->event_id == MPV_EVENT_END_FILE) {
                mpv_event_end_file *ef = (mpv_event_end_file *)ev->data;
                finish(ef && ef->reason == MPV_END_FILE_REASON_EOF);
            } else if (ev->event_id == MPV_EVENT_SHUTDOWN) {
                publisher.hide();
                mpv_terminate_destroy(mpv);
                return 0;
            }
        }
        input.poll(5, on_input);
        // Cap pointer updates near 70 Hz: faster than the panel needs, and
        // low enough that mpv's core keeps up no matter how fast the mouse
        // reports (the latest position is always the one sent).
        static auto last_cursor = std::chrono::steady_clock::now();
        auto now = std::chrono::steady_clock::now();
        if (pending_x >= 0) {
            // No extra throttle: publisher.cursor() already coalesces to one
            // command in flight, so this sends at whatever rate mpv drains.
            publisher.cursor(pending_x, pending_y, pending_hand);
            pending_x = pending_y = -1;
            last_cursor = now;
        }
        auto tick = std::chrono::steady_clock::now();
        if (badge_armed && tick >= badge_due) {
            badge_armed = false;
            update_badge(badge_pending);
        }
        if (facts_updated.exchange(false)) {
            if (badge_target) update_badge(badge_target);
            // Ratings and video facts feed the cards and the episode rows.
            ui.invalidate_cards();
            dirty = true;
        }
        if (art_updated.exchange(false)) {
            std::vector<std::string> fixed;
            {
                std::lock_guard<std::mutex> lk(art_mu);
                fixed.swap(art_fixed);
            }
            // Drop the decoded copy too, or the card keeps the old image.
            for (auto &p : fixed) artwork.forget(p);
            ui.invalidate_cards();
            dirty = true;
        }
        if (dirty && !playing) repaint();

        // 2.1.0 chrome model: the whole chrome (panels included) hides after
        // 4 s, the pointer after 2.5 s, and a pointer resting on ANY pane
        // holds both open — re-arm, never cancel.
        {
            Hit under = ui.hit_test(input.cursor_x(), input.cursor_y());
            bool over = under.kind >= Hit::TOP_INFO && under.kind <= Hit::PANEL;
            double idle = std::chrono::duration<double>(
                              std::chrono::steady_clock::now() - last_activity)
                              .count();
            if (playing && chrome_visible && idle > 4.0 && !over)
                hide_transport();
            if (playing && idle > 2.5 && !over)
                publisher.show_cursor(false);
        }
    }
}
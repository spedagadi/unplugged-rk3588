// The settings router: the ONLY consumer of setting keys.
//
// Every front-end (TV UI, web page, the remote's short list) posts the same
// `key = value` in the units the row declares; clamping, gating and the mapping
// onto a backend live here. The Windows shell is the oracle for what the keys
// mean; this file is the board's implementation of that meaning.
//
// Coverage is deliberately incremental and REPORTED: a row that is known but
// not yet mapped returns NOT_WIRED, so the sweep test shows progress instead of
// pretending the control works.
#pragma once

#include <atomic>
#include <map>
#include <mutex>
#include <vector>
#include <string>

#include "zion_render.h"

enum RouterResult {
    ROUTER_OK = 0,        // applied and stored
    ROUTER_UNKNOWN = -1,  // no such key in the manifest
    ROUTER_GATED = -2,    // capability table says this board cannot run it
    ROUTER_NOT_WIRED = -3,// real row, no mapping on this board yet
    // The active preset is `Default`, the locked baseline: picture rows are
    // refused (Windows rule, UI-SPEC 5.1). Device rows and Playback/Source are
    // exempt and stay editable.
    ROUTER_LOCKED = -4,
    ROUTER_FAILED = -5    // player could not apply the requested change
};

class Router {
public:
    Router();

    // Bind the renderer that `set` should drive. Null = store only (the sweep
    // test runs headless). Binding pushes the whole state: rows set before the
    // renderer existed (the shell seeds defaults during startup) would otherwise
    // never reach it.
    void bind(struct zion_render *zr) {
        std::lock_guard<std::recursive_mutex> lk(renderMu_);
        zr_ = zr;
        autoApplied_ = -1;
        wiringDirty_ = true;
        push();
    }
    // Called with the renderer's GL context current, never by the HTTP thread.
    void apply_pending() {
        std::lock_guard<std::recursive_mutex> lk(renderMu_);
        push();
    }

    // Apply one key. Values are in the row's own units (see settings_rows.h).
    int set(const char *key, double value);
    // Same, ignoring the Default-is-locked rule: how a preset is applied.
    int set_unlocked(const char *key, double value);
    // Last accepted value for a key; NaN when unknown.
    double get(const char *key) const;
    bool known(const char *key) const;

    // Preset lock (active preset == Default). Where the setting layer lives,
    // not here: the router only knows which rows a preset owns.
    void set_locked(bool on) { locked_.store(on); }
    bool locked() const { return locked_.load(); }

    // POLICY LOCK. A fact about the running content or hardware, not a
    // preference: while a policy owns a key, every set — page, remote, preset
    // apply — is refused with ROUTER_LOCKED and the front-ends render the
    // policy's value plus the reason. With set_policy_lock alone the caller
    // restores its value; set_policy_override retains the requested value.
    void set_policy_lock(const char *key, bool on, const char *reason);
    // Effective post-processing value; the requested preference is retained.
    int set_policy_override(const char *key, double value, const char *reason);
    bool policy_locked(const char *key, const char **reason) const;
    struct PolicyLock {
        std::string key;
        std::string reason;
    };
    std::vector<PolicyLock> policy_locks() const;
    // Does this row travel in a preset? Windows rule: groups 2-5, an editable
    // kind, never ui.*, never a device row.
    static bool in_preset(const char *key);

    // Global preferences (pb.pref*): Playback-page rows that persist in the
    // base INI but never travel in a preset — swapping looks must not change
    // the user's language choices.
    static bool is_global_pref(const char *key);
    static bool is_device_pref(const char *key);

    // True once since the last call if any value changed (autosave trigger).
    bool take_changed() { return changed_.exchange(false); }

    // Store without pushing, without marking the session dirty: how the shell
    // publishes state it READ from a backend (the player's selected track)
    // into the store, so the row shows the truth instead of what was asked.
    void set_silent(const char *key, double value);

    // Playback rows (pb.*, audio.mode) belong to the player child, which the
    // router cannot reach: it reaches it through this hook. Returning false
    // means "there is a player and the command failed"; with no player the
    // value is simply stored for the next file.
    using PlayerHook = bool (*)(void *ctx, const char *key, double value);
    void set_player_hook(PlayerHook fn, void *ctx) {
        std::lock_guard<std::recursive_mutex> lk(renderMu_);
        playerHook_ = fn;
        playerCtx_ = ctx;
    }

    const struct zion_tone &tone() const { return tone_; }
    const struct zion_grade &grade() const { return grade_; }
    struct zion_post post() const {
        std::lock_guard<std::recursive_mutex> lk(renderMu_);
        auto p = post_;
        p.debandOn = get("postfx.deband") != 0;
        p.debandMcOn = get("postfx.mc") != 0;
        p.nlsOn = get("geo.nls") != 0;
        return p;
    }
    // 0 = Off, 1 = Manual (the dials own the curve), 2 = Auto (the models do).
    int toneMode() const { return toneMode_.load(); }

    // UI uses effective values; persistence requests the untouched preferences.
    struct KV {
        const char *key;
        const char *label;
        const char *section;
        const char *kind;
        double value;
    };
    std::vector<KV> snapshot(bool requested = false) const;

    // What is wired so far, for the sweep report.
    static bool is_wired(const char *key);
    // The row's label ("SDR display nits") and kind ("bool", "slider"...), for
    // on-screen acknowledgements that read like English.
    static const char *label(const char *key);
    static const char *kind(const char *key);

private:
    void push();
    void seed_defaults();
    int apply(const char *key, double value, bool unlock);

    struct zion_render *zr_ = nullptr;
    std::atomic<bool> locked_{false};
    std::atomic<bool> changed_{false};
    // The HTTP thread sets values while the render thread reads them.
    mutable std::mutex mu_;
    mutable std::recursive_mutex renderMu_;
    std::mutex audioModeMu_;
    std::map<std::string, double> val_;
    // key -> reason. Guarded by mu_ like val_.
    std::map<std::string, std::string> policyLock_;
    std::map<std::string, double> policyValue_;
    struct zion_tone tone_;
    struct zion_grade grade_;
    struct zion_taste taste_;
    struct zion_post post_;
    int gradeLut_ = 0;               // 0 = exact pointwise chain
    int outGamut_ = 0;               // 0 = BT.709, 1 = 2020, 2 = P3, 3 = follow
    bool toneMap_ = true;
    bool hdrPass_ = false;
    bool gradeBypass_ = false;
    int dither10_ = 1;
    int dvLut_ = 96;
    int debandIterations_ = 1;
    float nlsCropX_ = 0.0f, nlsCropY_ = 0.0f;
    // Set from the HTTP thread, read from the render thread.
    std::atomic<int> toneMode_{2};   // born AUTO, like the Windows shell
    PlayerHook playerHook_ = nullptr;
    void *playerCtx_ = nullptr;
    int autoApplied_ = -1;           // last mode pushed to the AUTO grade
    bool wiringDirty_ = true;
};

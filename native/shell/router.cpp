#include "router.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "capabilities.h"
#include "settings_rows.h"

namespace {

const Row210 *row_for(const char *key) {
    if (!key) return nullptr;
    for (int i = 0; i < kRows210Count; i++)
        if (kRows210[i].key && !strcmp(kRows210[i].key, key)) return &kRows210[i];
    return nullptr;
}

bool is_numeric_kind(const Row210 &r) {
    return !strcmp(r.kind, "slider");
}

// Is v one of the row's declared option values? An INI written by an older
// build can carry a value the current option list does not contain (several
// combos shipped with a 0 default while their values were e.g. 7|10), and the
// page then had no label for it and printed the raw number. Reject those and
// let the row default win.
bool combo_has(const Row210 &r, double v) {
    const char *p = r.optvals;
    if (!p || !*p) return true;          // no option list: accept anything
    while (*p) {
        char *end = nullptr;
        const double x = strtod(p, &end);
        if (end == p) break;
        if (x == v) return true;
        p = (*end == '|') ? end + 1 : end;
    }
    return false;
}

double clamp_value(const Row210 &r, double v) {
    if (!strcmp(r.kind, "combo") && !combo_has(r, v)) return r.def;
    if (!is_numeric_kind(r)) return v;      // bool/combo/action: option values
    if (v < r.mn) v = r.mn;
    if (v > r.mx) v = r.mx;
    return v;
}

// The Windows shell normalises the user trims to a gain before the shader sees
// them (GT7's cbuffer[36] = 2^(trim/3)); do the same in one place.
float trim_gain(double trim) {
    return (float)std::pow(2.0, trim / 3.0);
}

}  // namespace

Router::Router() {
    // Born values from the oracle: the same defaults the Windows shell starts
    // with after a fresh INI.
    tone_ = (struct zion_tone){120.0f, 1.0f, 576.0f, 1.0f, 203.0f};
    grade_ = (struct zion_grade){1.0f, 1.0f, 1.0f, 0.0f, 0.0f,
                                 0.25f, 0.85f, 0.7649f, 0.0f, 0.0f};
    // Windows shipped chroma defaults, tuner enabled; the trims are neutral
    // (exact no-ops) until the user moves them.
    taste_ = (struct zion_taste){1, 1.20f, 1.30f, 0.55f, 0.95f, 0.0f, 0.0f};
    gradeLut_ = 96;   // the baked chain; Exact is the A/B row value 0
    post_ = (struct zion_post){0};
    post_.debandOn = 1;
    post_.debandThreshold = 32.0f;
    post_.debandRange = 12.0f;
    post_.mcOn = 0;
    post_.debandMcOn = 1;
    post_.mcStrength = 0.15f;
    post_.mcZoneLo = 0.15f;
    post_.mcRatioCap = 1.4f;
    post_.nlsOn = 1;
    post_.nlsStrength = 1.0f;
    post_.nlsCenter = 0.45f;
    post_.nlsCurve = 1.2f;
    post_.nlsAxis = 1;
    post_.nlsSplit = 0.5f;
    post_.nlsMaxStretch = 1.4f;
    post_.nlsBarFill = 1.0f;
    seed_defaults();
    wiringDirty_ = true;
}

void Router::seed_defaults() {
    // Start from the oracle's defaults, then apply the ones we can map so the
    // renderer and the store agree before any `set`.
    for (int i = 0; i < kRows210Count; i++) {
        const Row210 &r = kRows210[i];
        if (!r.key || !*r.key) continue;
        val_[r.key] = r.def;
    }
}

bool Router::known(const char *key) const {
    return row_for(key) != nullptr;
}

double Router::get(const char *key) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto forced = key ? policyValue_.find(key) : policyValue_.end();
    if (forced != policyValue_.end()) return forced->second;
    auto it = key ? val_.find(key) : val_.end();
    return it == val_.end() ? std::numeric_limits<double>::quiet_NaN()
                            : it->second;
}

std::vector<Router::KV> Router::snapshot(bool requested) const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<KV> out;
    out.reserve(kRows210Count);
    for (int i = 0; i < kRows210Count; i++) {
        const Row210 &r = kRows210[i];
        if (!r.key || !*r.key) continue;
        auto it = val_.find(r.key);
        if (it == val_.end()) continue;
        auto forced = policyValue_.find(r.key);
        const double value = !requested && forced != policyValue_.end() ?
            forced->second : it->second;
        out.push_back({r.key, r.label, r.section, r.kind, value});
    }
    return out;
}

// What this board can drive today. Everything else is a real row that still
// needs a mapping — reported, never silently ignored.
bool Router::is_wired(const char *key) {
    static const char *kWired[] = {
        // tone
        "hdr.sdrNits", "hdr.titlePeak", "hdr.gamutCap", "hdr.exposureTrim",
        "hdr.convertToSdr", "hdr.shadowLift", "hdr.punch", "hdr.outputGamut",
        "hdr.transfer", "hdr.blackNits",
        "hdr.toneMap", "postfx.mc", "out.dither10", "zion.mmrLut",
        "hdr.toneMapCurve", "postfx.debandIter", "geo.nlsCropX", "geo.nlsCropY",
        // chroma tuner (Windows ps_ml_chroma) + the baked grade chain
        "zion.chromaMode", "zion.chN", "zion.chF", "zion.chromaKnee",
        "zion.skin", "zion.gradeLut",
        // debug comparison modes (Windows passthroughs)
        "hdr.hdrPass", "zion.debugCopyShaders",
        // the tone-curve master switch (Off / Manual / Auto)
        "zion.toneMode",
        // grade
        "zion.enabled", "zion.gamma", "zion.highlight", "zion.shadowToe",
        "zion.knee", "hdr.hiDesat",
        // post
        "postfx.deband", "postfx.debandThresh", "postfx.debandRange",
        "postfx.debandGrain", "out.useDither",
        // The overlay is shell chrome, not renderer state: the shell reads the
        // stored value each frame, so the row needs no mapping here.
        "out.showStats",
        // Present fractional source rates at the integer rate. The shell reads
        // this at rate-match time (match_output_rate), like out.showStats.
        "out.integerRefresh",
        // Playback: the player child owns these (mpv over IPC).
        "pb.audioTrack", "audio.mode", "pb.audioDelay", "pb.subTrack",
        // Playback PREFERENCES: stored by the shell and applied at launch even
        // with no file playing, so they must never render as "not wired".
        "pb.prefAudioLang", "pb.prefSubs", "pb.prefSubLang",
        // TV episode chaining: the shell reads it when an episode ends.
        "pb.prefAutoNextEpisode",
        // Actions the shell implements (reset the grade to its baseline).
        "zion.reset",
        // NLS
        "geo.nls", "geo.nlsAxis", "geo.nlsStrength", "geo.nlsCenter",
        "geo.nlsCurve", "geo.nlsSplit", "geo.nlsMax", "geo.nlsBars",
    };
    if (!key) return false;
    for (const char *k : kWired)
        if (!strcmp(k, key)) return true;
    return false;
}

// The rows a preset owns: groups 2-5 (picture, grade, output, app — not
// Playback/Source), an editable kind, never a ui.* marker, and never a device
// row (those describe THIS panel and travel with the box, not with a look).
bool Router::in_preset(const char *key) {
    if (!key || !*key) return false;
    if (!strncmp(key, "ui.", 3)) return false;
    if (is_device_pref(key)) return false;
    if (!strncmp(key, "hdr.dble", 8)) return false;
    const Row210 *r = row_for(key);
    if (!r) return false;
    if (r->group < 2 || r->group > 5) return false;
    return !strcmp(r->kind, "bool") || !strcmp(r->kind, "slider") ||
           !strcmp(r->kind, "combo");
}

bool Router::is_device_pref(const char *key) {
    if (!key) return false;
    static const char *kDevice[] = {
        "hdr.sdrNits", "hdr.maxNits",   "hdr.blackNits",  "hdr.convertToSdr",
        "hdr.outputGamut", "hdr.transfer",
        // Output timing is this display/sink's business, not a look: a preset
        // change must not silently move the AVR to another refresh rate.
        "out.integerRefresh"};
    for (const char *d : kDevice)
        if (!strcmp(key, d)) return true;
    return false;
}

// Playback preferences persist in the base INI but are NOT part of a preset:
// they are how the user wants files opened, not part of a "look".
bool Router::is_global_pref(const char *key) {
    return key && !strncmp(key, "pb.pref", 7);
}

int Router::set(const char *key, double value) { return apply(key, value, false); }

int Router::set_unlocked(const char *key, double value) {
    return apply(key, value, true);
}

const char *Router::label(const char *key) {
    const Row210 *r = row_for(key);
    return (r && r->label && *r->label) ? r->label : (key ? key : "");
}

const char *Router::kind(const char *key) {
    const Row210 *r = row_for(key);
    return (r && r->kind) ? r->kind : "";
}

void Router::set_policy_lock(const char *key, bool on, const char *reason) {
    if (!key || !*key) return;
    std::lock_guard<std::recursive_mutex> renderLock(renderMu_);
    std::lock_guard<std::mutex> lk(mu_);
    if (on) policyLock_[key] = (reason && *reason) ? reason : "policy";
    else {
        policyLock_.erase(key);
        if (policyValue_.erase(key)) wiringDirty_ = true;
    }
}

int Router::set_policy_override(const char *key, double value, const char *reason) {
    const Row210 *r = row_for(key);
    if (!r || (strcmp(key, "postfx.deband") && strcmp(key, "postfx.mc") &&
               strcmp(key, "geo.nls") && strcmp(key, "postfx.debandIter")))
        return ROUTER_UNKNOWN;
    std::lock_guard<std::recursive_mutex> renderLock(renderMu_);
    std::lock_guard<std::mutex> lk(mu_);
    policyValue_[key] = clamp_value(*r, value);
    policyLock_[key] = reason && *reason ? reason : "policy";
    wiringDirty_ = true;
    return ROUTER_OK;
}

bool Router::policy_locked(const char *key, const char **reason) const {
    if (!key) return false;
    std::lock_guard<std::mutex> lk(mu_);
    auto it = policyLock_.find(key);
    if (it == policyLock_.end()) return false;
    if (reason) *reason = it->second.c_str();
    return true;
}

std::vector<Router::PolicyLock> Router::policy_locks() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<PolicyLock> out;
    out.reserve(policyLock_.size());
    for (const auto &kv : policyLock_) out.push_back({kv.first, kv.second});
    return out;
}

void Router::set_silent(const char *key, double value) {
    const Row210 *r = row_for(key);
    if (!r) return;
    std::lock_guard<std::mutex> lk(mu_);
    val_[key] = clamp_value(*r, value);
}

int Router::apply(const char *key, double value, bool unlock) {
    std::lock_guard<std::recursive_mutex> renderLock(renderMu_);
    const Row210 *r = row_for(key);
    if (!r) return ROUTER_UNKNOWN;
    const char *feat = nullptr, *why = nullptr;
    if (!cap_key_available(key, &feat, &why)) return ROUTER_GATED;
    // A POLICY OWNS THIS ROW while it runs (e.g. deband under a DV P7 title).
    // Checked before the preset lock and before the unlock bypass: no client
    // and no preset can move a row the running content has taken.
    if (policy_locked(key, nullptr)) return ROUTER_LOCKED;
    if (!strcmp(key, "audio.mode")) {
        std::lock_guard<std::mutex> switchLock(audioModeMu_);
        const double cv = clamp_value(*r, value);
        if (playerHook_ && !playerHook_(playerCtx_, key, cv))
            return ROUTER_FAILED;
        {
            std::lock_guard<std::mutex> lk(mu_);
            val_[key] = cv;
        }
        changed_.store(true);
        return ROUTER_OK;
    }
    // Playback rows live in the player child (mpv), not in this process.
    if (!strncmp(key, "pb.", 3)) {
        const double cv = clamp_value(*r, value);
        {
            std::lock_guard<std::mutex> lk(mu_);
            val_[key] = cv;
        }
        changed_.store(true);
        if (!playerHook_) return ROUTER_OK;      // stored for the next file
        return playerHook_(playerCtx_, key, cv) ? ROUTER_OK : ROUTER_NOT_WIRED;
    }
    // Default is the locked baseline: a picture change is refused until the
    // user picks or creates a preset (applying one is what `unlock` is for).
    if (!unlock && locked_.load() && in_preset(key)) return ROUTER_LOCKED;
    // LIVE RENDERER ROWS. While a file plays, the renderer lives in the player
    // child; this process's post_/grade_ struct is not the picture. These keys
    // therefore have to go through the VO's control file (the player hook),
    // exactly like geo.nls. Without this the row moved, the stored value
    // changed, and the picture did not — the surface and the board disagreed.
    if (!is_wired(key)) {
        // Still store it: the row exists and the front-ends must round-trip a
        // value. It just does not reach a backend yet.
        {
            std::lock_guard<std::mutex> lk(mu_);
            val_[key] = clamp_value(*r, value);
        }
        changed_.store(true);
        return ROUTER_NOT_WIRED;
    }
    const double v = clamp_value(*r, value);
    {
        std::lock_guard<std::mutex> lk(mu_);
        val_[key] = v;
    }
    changed_.store(true);

    // ---- tone -------------------------------------------------------------
    if (!strcmp(key, "hdr.sdrNits")) tone_.sdrNits = (float)v;
    else if (!strcmp(key, "hdr.titlePeak")) tone_.ceilNits = (float)v;
    else if (!strcmp(key, "hdr.gamutCap")) tone_.gamutCap = (float)v;
    else if (!strcmp(key, "hdr.outputGamut")) outGamut_ = (int)(v + 0.5);
    else if (!strcmp(key, "hdr.toneMap")) toneMap_ = v != 0;
    else if (!strcmp(key, "hdr.hdrPass")) hdrPass_ = v != 0;
    else if (!strcmp(key, "zion.debugCopyShaders")) gradeBypass_ = v != 0;
    else if (!strcmp(key, "out.dither10")) dither10_ = v != 0;
    else if (!strcmp(key, "zion.mmrLut")) dvLut_ = (int)v;
    else if (!strcmp(key, "hdr.exposureTrim")) tone_.exposure = trim_gain(v);
    // ---- grade ------------------------------------------------------------
    else if (!strcmp(key, "zion.enabled")) grade_.on = v != 0 ? 1.0f : 0.0f;
    else if (!strcmp(key, "zion.gamma")) grade_.g = (float)v;
    else if (!strcmp(key, "zion.highlight")) grade_.R = (float)v;
    else if (!strcmp(key, "zion.shadowToe")) grade_.toe = (float)v;
    else if (!strcmp(key, "zion.knee")) grade_.knee = (float)v;
    // The tone-curve MODE is the master switch the Windows shell uses: Off
    // vetoes the enable flag, Manual hands the curve to the dials, Auto gives it
    // to the models. Without this row the Gamma/Highlight/Shadow dials are dead
    // in Auto (the models overwrite them every scene) and the demo moves a
    // control that does nothing.
    else if (!strcmp(key, "zion.toneMode")) toneMode_ = (int)v;
    else if (!strcmp(key, "hdr.hiDesat")) grade_.hiDesat = (float)v;
    else if (!strcmp(key, "hdr.shadowLift")) taste_.shadow = (float)v / 5.0f;
    else if (!strcmp(key, "hdr.punch")) taste_.punch = (float)v / 5.0f;
    else if (!strcmp(key, "zion.chromaMode"))
        taste_.chromaOn = ((int)(v + 0.5) == 2) ? 0 : 1;
    else if (!strcmp(key, "zion.chN")) taste_.neutral = (float)v;
    else if (!strcmp(key, "zion.chF")) taste_.fire = (float)v;
    else if (!strcmp(key, "zion.chromaKnee")) taste_.knee = (float)v;
    else if (!strcmp(key, "zion.skin")) taste_.skin = (float)v;
    else if (!strcmp(key, "zion.gradeLut")) gradeLut_ = (int)(v + 0.5);
    // ---- post -------------------------------------------------------------
    else if (!strcmp(key, "postfx.deband")) post_.debandOn = v != 0 ? 1 : 0;
    else if (!strcmp(key, "postfx.mc")) post_.debandMcOn = v != 0 ? 1 : 0;
    else if (!strcmp(key, "postfx.debandThresh"))
        post_.debandThreshold = (float)v;
    else if (!strcmp(key, "postfx.debandRange")) post_.debandRange = (float)v;
    else if (!strcmp(key, "postfx.debandGrain")) post_.debandGrain = (float)v;
    else if (!strcmp(key, "postfx.debandIter")) debandIterations_ = (int)v;
    else if (!strcmp(key, "out.useDither")) post_.ditherOn = v != 0 ? 1 : 0;
    // ---- NLS (the rows are in percent/degrees; the shader wants 0..1) ------
    else if (!strcmp(key, "geo.nls")) post_.nlsOn = v != 0 ? 1 : 0;
    else if (!strcmp(key, "geo.nlsAxis")) post_.nlsAxis = (int)v;
    else if (!strcmp(key, "geo.nlsStrength"))
        post_.nlsStrength = (float)(v / 100.0);
    else if (!strcmp(key, "geo.nlsCenter"))
        post_.nlsCenter = (float)(v / 100.0);
    else if (!strcmp(key, "geo.nlsCurve")) post_.nlsCurve = (float)v;
    else if (!strcmp(key, "geo.nlsSplit"))
        post_.nlsSplit = (float)(v / 100.0);
    else if (!strcmp(key, "geo.nlsMax"))
        post_.nlsMaxStretch = (float)(v / 100.0);
    else if (!strcmp(key, "geo.nlsBars"))
        post_.nlsBarFill = (float)(v / 100.0);
    else if (!strcmp(key, "geo.nlsCropX")) nlsCropX_ = (float)(v / 100.0);
    else if (!strcmp(key, "geo.nlsCropY")) nlsCropY_ = (float)(v / 100.0);
    wiringDirty_ = true;
    if (playerHook_)
        return playerHook_(playerCtx_, key, v) ? ROUTER_OK : ROUTER_FAILED;
    return ROUTER_OK;
}

void Router::push() {
    if (!zr_ || !wiringDirty_) return;
    wiringDirty_ = false;
    // Off vetoes the enable flag (Windows: the Mode combo is the master).
    const float gOn = (grade_.on > 0.5f && toneMode_ != 0) ? 1.0f : 0.0f;
    zion_render_params(zr_, tone_.sdrNits, tone_.exposure, tone_.ceilNits,
                       tone_.gamutCap, tone_.refWhite, gOn, grade_.g,
                       grade_.R, grade_.toe, grade_.knee, grade_.guard,
                       grade_.hiKnee, grade_.hiDesat, grade_.blackFloor);
    // The user's own axis, pushed separately so params() cannot wipe it.
    zion_render_set_taste(zr_, &taste_);
    zion_render_set_grade_lut(zr_, gradeLut_);
    zion_render_set_output_gamut(zr_, outGamut_);
    // DISPLAY TARGET (hdr.transfer / hdr.blackNits): the same two keys the
    // player child receives through the VO's control file. Read from the
    // STORE so a value loaded from the INI reaches the renderer at bind time.
    {
        double tr = 5.0, bl = 0.0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto it = val_.find("hdr.transfer");
            if (it != val_.end()) tr = it->second;
            it = val_.find("hdr.blackNits");
            if (it != val_.end()) bl = it->second;
        }
        zion_render_set_display(zr_, (int)(tr + 0.5), (float)bl);
    }
    zion_render_set_passthrough(zr_, hdrPass_ || !toneMap_);
    zion_render_set_grade_bypass(zr_, gradeBypass_);
    zion_render_set_dither10(zr_, dither10_);
    zion_render_set_dv_lut(zr_, dvLut_);
    // Auto feeds the curve from the ML models; any other mode leaves the dials
    // in charge. Toggled only on a real change — each call reloads the models.
    const int autoWanted = toneMode_ == 2 && grade_.on > 0.5f ? 1 : 0;
    if (autoWanted != autoApplied_) {
        autoApplied_ = autoWanted;
        zion_render_auto_grade(zr_, autoWanted, nullptr);
    }
    const auto effectivePost = post();
    zion_render_set_post(zr_, &effectivePost);
    zion_render_set_deband_iterations(zr_, (int)get("postfx.debandIter"));
    zion_render_set_nls_crop(zr_, nlsCropX_, nlsCropY_);
}
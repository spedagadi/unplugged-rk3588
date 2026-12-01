#include "auto_grade.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace uq {
namespace {

// The oracle's clamps, verbatim.
constexpr float kGammaLo = 0.5f, kGammaHi = 1.5f;
constexpr float kRollLo = -0.30f, kRollHi = 0.40f;
constexpr float kShadowLo = 0.0f, kShadowHi = 0.5f;
constexpr float kSnapL1 = 0.15f;   // |l1max - prev| beyond this = a new scene
constexpr float kIirNew = 0.10f;

float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

}  // namespace

const char *AutoGrade::defaultDir() {
    const char *e = getenv("ZION_ML_DIR");
    return (e && e[0]) ? e : "/home/pi/models";
}

void AutoGrade::reset() {
    iirGamma_ = 1.0f;
    iirRolloff_ = 0.0f;
    iirShadow_ = 0.0f;
    prevL1_ = -1.0f;
    primed_ = 0;
    scene_ = SceneState();
}

bool AutoGrade::load(const char *dir) {
    char p[512];
    snprintf(p, sizeof p, "%s/xgb_gamma_model.plxgb", dir);
    gammaLoaded_ = gamma_.load(p);
    snprintf(p, sizeof p, "%s/xgb_highlight_rolloff.plxgb", dir);
    rolloffLoaded_ = rolloff_.load(p);
    snprintf(p, sizeof p, "%s/xgb_shadow_recovery.plxgb", dir);
    shadowLoaded_ = shadow_.load(p);
    fprintf(stderr, "zion: AUTO grade models from %s: gamma=%d rolloff=%d "
            "shadow=%d\n", dir, gammaLoaded_ ? 1 : 0, rolloffLoaded_ ? 1 : 0,
            shadowLoaded_ ? 1 : 0);
    reset();
    return ready();
}

AutoGradeParams AutoGrade::update(const float *features, int nfeat,
                                  float activeFrac, float meanNits,
                                  float peak995) {
    AutoGradeParams out;
    // Scene machine first: its cut verdict is what the smoothing snaps on. The
    // inputs mirror DX11VideoProcessor's (and the VP harness's) exactly — the
    // "new light" gate reads meanNits, so a zero there means no cuts ever.
    {
        SceneInputs sin;
        sin.avgPq = features[1];
        sin.maxPq = peak995 > 0.0f ? peak995 : features[0];
        sin.activeFrac = activeFrac;
        sin.bandRaw[0] = features[3];    // p25
        sin.bandRaw[1] = features[4];    // p50
        sin.bandRaw[2] = features[7];    // p99
        for (int z = 0; z < 25 && 52 + z < nfeat; z++)
            sin.zoneMax[z] = features[52 + z];
        sin.meanNits = meanNits;
        scene_.update(sin);
    }
    const bool cut = scene_.sceneCut;

    // The guard is derived from the same l1max every model reads, so it moves
    // with the scene even if no model loaded.
    const float l1 = clampf(features[0], 0.05f, 0.90f);
    out.guard = (l1 > 0.6f) ? fmaxf(0.50f, 0.85f - (l1 - 0.6f) * 0.75f) : 0.85f;

    // A cut, a cold start, or an l1max jump all snap; otherwise track. The
    // l1max term is the oracle's own fallback for shots the gates miss.
    const bool snap = !primed_ || cut || prevL1_ < 0.0f ||
                      fabsf(l1 - prevL1_) > kSnapL1;
    auto track = [snap](float &held, float now) {
        if (snap) held = now;
        else held = kIirNew * now + (1.0f - kIirNew) * held;
    };

    float g = 1.0f, r = 0.0f, s = 0.0f;
    if (gammaLoaded_ && gamma_.predict(features, nfeat, &g)) {
        out.gammaOk = true;
        g = clampf(g, kGammaLo, kGammaHi);
        track(iirGamma_, g);
        g = iirGamma_;
    }
    if (rolloffLoaded_ && rolloff_.predict(features, nfeat, &r)) {
        out.rolloffOk = true;
        r = clampf(r, kRollLo, kRollHi);
        track(iirRolloff_, r);
        r = iirRolloff_;
    }
    if (shadowLoaded_ && shadow_.predict(features, nfeat, &s)) {
        out.shadowOk = true;
        s = clampf(s, kShadowLo, kShadowHi);
        track(iirShadow_, s);
        s = iirShadow_;
    }
    out.gamma = g;
    out.rolloff = r;
    out.shadow = s;
    if (!out.gammaOk) { out.gamma = iirGamma_; }
    if (!out.rolloffOk) { out.rolloff = iirRolloff_; }
    if (!out.shadowOk) { out.shadow = iirShadow_; }

    prevL1_ = l1;
    primed_++;
    return out;
}

}  // namespace uq
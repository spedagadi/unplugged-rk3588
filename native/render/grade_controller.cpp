#include "grade_controller.h"

#include <cmath>

#include "../ml/grade_solve.h"

namespace uq {
namespace {

float pq_to_nits(float pq) {
    if (pq <= 0.0f) return 0.0f;
    const float p = std::pow(pq, 1.0f / 78.84375f);
    const float num = p - 0.8359375f;
    if (num <= 0.0f) return 0.0f;
    const float den = 18.8515625f - 18.6875f * p;
    if (den <= 0.0f) return 10000.0f;
    return 10000.0f * std::pow(num / den, 1.0f / 0.1593017578125f);
}

float hable_cpu(float x) {
    const float A = 0.15f, B = 0.50f, C = 0.10f, D = 0.20f, E = 0.02f, F = 0.30f;
    return ((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - E / F;
}

}  // namespace

float ToneMirror::delivered(float nits) const {
    const float sdrN = std::fmax(sdrNits, 1.0f);
    const float ceilRel = std::fmax(ceilNits, 1.0f) / sdrN;
    const float m = hable_cpu((nits / sdrN) * exposure) /
                    std::fmax(hable_cpu(ceilRel), 1e-4f);
    return std::fmin(1.0f, std::fmax(0.0f, m));
}

void GradeController::configure(float sdrNits, float exposure, float ceilNits,
                                float kneeShadow, float guard) {
    mirror_.sdrNits = sdrNits;
    mirror_.exposure = exposure;
    mirror_.ceilNits = ceilNits;
    kneeShadow_ = kneeShadow;
    guard_ = guard;
}

void GradeController::reset() {
    for (int i = 0; i < 3; i++) {
        heldWA_[i] = -1.0f;
        heldWT_[i] = -1.0f;
    }
    S_ = 1.0f;
    G_ = 1.0f;
    R_ = 0.0f;
}

GradeOutput GradeController::update(const GradeInput &in) {
    const float peakNits = std::fmax(pq_to_nits(in.peakPq), 1e-3f);
    float wA[3], wT[3];
    for (int i = 0; i < 3; i++) {
        const float nits = pq_to_nits(in.bandPq[i]);
        wA[i] = mirror_.delivered(nits);
        const float r = std::fmin(1.0f, nits / peakNits);
        const float level = 1.0f;   // 203 / m_fCtlWhiteNits (203)
        wT[i] = std::fmax(std::fmin(1.0f, level * std::pow(r, 0.75f)), wA[i]);
    }

    const bool cut = in.cut;
    auto track = [](float &held, float now, bool cut) {
        if (held < 0.0f || cut || std::fabs(now - held) > 0.5f * held + 0.02f)
            held = now;
        else
            held += 0.10f * (now - held);
    };
    for (int i = 0; i < 3; i++) {
        track(heldWA_[i], wA[i], cut);
        track(heldWT_[i], wT[i], cut);
        wA[i] = heldWA_[i];
        wT[i] = heldWT_[i];
    }
    for (int i = 0; i < 3; i++) wT[i] = std::fmax(wT[i], wA[i]);

    const float baseG = in.gammaPrior;
    const float baseR = in.rolloffPrior;
    float S = S_, G = G_, R = R_, kneeHi = 0.75f;
    for (int pass = 0; pass < 2; pass++) {
        kneeHi = std::fmax(0.65f, std::fmin(
            0.85f, 0.90f - (1.0f / std::fmax(baseG + G - 1.0f, 0.5f)) * 0.20f));
        SolveGrade(wA, wT, kneeShadow_, guard_, kneeHi, mirror_.sdrNits, baseG,
                   baseR, S, G, R);
    }
    auto settle = [](float &held, float now, float jump, bool cut) {
        if (cut || std::fabs(now - held) > jump) held = now;
        else held += 0.10f * (now - held);
    };
    settle(S_, S, 0.25f, cut);
    settle(G_, G, 0.50f, cut);
    settle(R_, R, 0.25f, cut);

    GradeOutput out;
    out.S = S_;
    out.G = G_;
    out.R = R_;
    out.kneeHi = kneeHi;
    return out;
}

}  // namespace uq
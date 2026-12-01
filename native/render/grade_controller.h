// Auto grade controller — shared by every backend.
//
// Scene-locked bands -> house targets -> the joint (S,G,R) solve, with the
// Windows controller's tracking and settle. GL-free: the caller uploads the
// result. The CPU tone mirror must stay in step with the shader's selection-7
// pre-curve (sdrNits/exposure/ceiling).
#pragma once

namespace uq {

struct ToneMirror {
    float sdrNits = 120.0f;
    // expTrimGain = 2^(trim/3) with trim = the USER's exposure preference
    // (Windows default 0 -> 1.0). Must match whatever the shader applies.
    float exposure = 1.0f;
    float ceilNits = 576.0f;
    float delivered(float nits) const;   // 0..1, the shader's pre-curve
};

struct GradeInput {
    float bandPq[3] = {0, 0, 0};   // scene-locked p25/p50/p99 (PQ)
    float peakPq = 0.0f;
    bool cut = false;
    float gammaPrior = 1.0f;       // model outputs
    float rolloffPrior = 0.0f;
};

struct GradeOutput {
    float S = 1.0f, G = 1.0f, R = 0.0f;
    float kneeHi = 0.75f;
};

class GradeController {
public:
    void configure(float sdrNits, float exposure, float ceilNits,
                   float kneeShadow = 0.25f, float guard = 0.85f);
    GradeOutput update(const GradeInput &in);
    void reset();
    const ToneMirror &mirror() const { return mirror_; }

private:
    ToneMirror mirror_;
    float kneeShadow_ = 0.25f, guard_ = 0.85f;
    float heldWA_[3] = {-1.0f, -1.0f, -1.0f};
    float heldWT_[3] = {-1.0f, -1.0f, -1.0f};
    float S_ = 1.0f, G_ = 1.0f, R_ = 0.0f;
};

}  // namespace uq
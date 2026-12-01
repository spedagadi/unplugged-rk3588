// The player's AUTO grade: the three .plxgb models predict gamma, highlight
// rolloff and shadow recovery PER FRAME from the scene features, then the same
// smoothing the Windows renderer applies.
//
// Why this exists: the board shipped the grade as frozen constants (gamma 1.4809
// / rolloff 0.2535 / toe 0.0894). Those are a READING of what the models produce
// on that material, not a policy — on Windows the grade tracks the scene, and a
// frozen grade is wrong on anything the constants were not measured on.
//
// Windows reference (DX11VideoProcessor.cpp):
//   gamma   = xgb_gamma_model.Predict(features)          clamp [0.5, 1.5]
//   rolloff = xgb_highlight_rolloff.Predict(features)    clamp [-0.30, 0.40]
//   shadow  = xgb_shadow_recovery.Predict(features)      clamp [0, 0.5]
//   smooth:  IIR 0.10 new / 0.90 old, SNAP on a scene cut or when l1max moves
//            more than 0.15
//   guard  = 0.85 below l1max 0.6, else max(0.50, 0.85 - (l1max-0.6)*0.75)
// The band controller is NOT here: it is gated to GT7/GT7 Adapt, which the
// board does not ship.
#pragma once

#include "../ml/plxgb.h"
#include "../ml/scene_state.h"

namespace uq {

struct AutoGradeParams {
    float gamma = 1.0f;      // -> FusedGrade::g
    float rolloff = 0.0f;    // -> FusedGrade::R
    float shadow = 0.0f;     // -> FusedGrade::toe
    float guard = 0.85f;     // -> FusedGrade::guard
    bool gammaOk = false, rolloffOk = false, shadowOk = false;
};

class AutoGrade {
public:
    // dir holds xgb_gamma_model.plxgb, xgb_highlight_rolloff.plxgb and
    // xgb_shadow_recovery.plxgb.
    bool load(const char *dir);
    bool ready() const { return gammaLoaded_ || rolloffLoaded_ || shadowLoaded_; }
    void reset();

    // One scene reading. `features` is the ML vector; activeFrac / meanNits /
    // peak995 are the extractor's side outputs and are NOT optional: the scene
    // machine's "new light" gate reads meanNits, and leaving it at zero blocks
    // every cut (measured: only the cold start fired in 800 frames).
    AutoGradeParams update(const float *features, int nfeat, float activeFrac,
                           float meanNits, float peak995);

    // The last scene verdict, for instrumentation.
    bool cutLast() const { return scene_.sceneCut; }
    const SceneState &scene() const { return scene_; }

    // Environment override for the model directory (ZION_ML_DIR); falls back to
    // /home/pi/models, which is where the board keeps them.
    static const char *defaultDir();

private:
    MlpModel gamma_, rolloff_, shadow_;
    bool gammaLoaded_ = false, rolloffLoaded_ = false, shadowLoaded_ = false;
    // IIR state, one per actuator (the oracle smooths each independently).
    float iirGamma_ = 1.0f, iirRolloff_ = 0.0f, iirShadow_ = 0.0f;
    float prevL1_ = -1.0f;
    int primed_ = 0;
    SceneState scene_;
};

}  // namespace uq
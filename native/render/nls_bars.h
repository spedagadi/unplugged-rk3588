// Active-picture rect from the detected bars — the Windows policy, ported.
//
// Source of truth: CDX11VideoProcessor::UpdateMLBarsFromDetected (the ML crop).
// The rules, in the order they matter:
//   - a UNION over a 90-frame window (min top / max bottom, per axis), so a
//     transient — a fade, a cut, a graphic in the bars — cannot move the
//     geometry; only the outermost reading in the window can;
//   - kArmRows: a bar must be at least 2 feature rows before it counts at all,
//     so a one-row misdetection cannot shrink the picture;
//   - inclusive outward: the rect includes contentBottom+1 / contentRight+1, so
//     an error keeps picture rather than cropping it;
//   - bottom-up UV on the way out, which is what the NLS shader expects.
//
// This is the SAME detector that feeds the ML anchor crop, so there is one
// answer to "where is the picture" per frame.
#pragma once

#include <cstdint>

#include "../ml/ml_features.h"

namespace uq {

struct NlsBarGate {
    static const int kWindow = 90;   // ~3.75 s at 24 fps (Windows kCropWindow)
    static const int kArmRows = 2;   // Windows kArmRows

    int cropTop = 0, cropBot = ML_DOWNSAMPLE_H - 1;
    int cropLeft = 0, cropRight = ML_DOWNSAMPLE_W - 1;
    int age = 0;
    bool armed = false;

    void reset() { *this = NlsBarGate(); }

    // Feed one frame's bounds. `out` receives {left, bottom, right, top} in
    // source UV, bottom-up (NlsDrawParams::active). Returns `armed`.
    bool update(const MLBarBounds &b, float out[4]);

    // A frame whose reading must not be learned from — a caption was sitting in
    // a bar, where the strict "any lit pixel" rule counts it as picture and
    // would walk the rect down into the bar. Ages the union window without
    // touching the rect, so a long stretch of such frames cannot freeze the
    // policy and the next clean frame is read as usual.
    void ageWindow() { if (++age >= kWindow) age = 0; }
};

}  // namespace uq
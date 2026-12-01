// NLS geometry (port of MpcPlayer::NlsSplitFactors / NlsPartialFill).
//
// Pure host-side math shared by every backend: the output rect, the per-axis
// map ratios, and the split/cap/residue budget. The shaders consume the results;
// nothing here touches GL.
#pragma once

namespace uq {

struct NlsSettings {
    int enabled = 1;
    int axis = 1;            // 1 = horizontal, 2 = vertical, 3 = split
    float split = 0.5f;      // shareX for axis 3
    float strength = 1.0f;   // shader lerp (not geometry)
    float center = 0.45f;
    float curve = 1.2f;
    float maxStretch = 1.4f; // Max distortion budget
    float barFill = 1.0f;    // Bars removed, 0..1
    float cropX = 0.0f, cropY = 0.0f; // post-NLS crop (shader)
};

// ratioAR = clientAR / activeAR. Axis 1 puts the whole correction on X, 2 on
// Y, 3 splits it (shareX = split). The cap is the Max distortion budget
// (cap == 1.0 is a REAL budget, not "no cap"). cx/cy are the per-axis geometry
// zooms that cover whatever the cap refused — the residue, which is what keeps
// the aspect honest when the split is clamped.
void NlsSplitFactors(double ratioAR, int axis, float split, float cap,
                     bool applyCap, double *sx, double *sy,
                     double *cx = nullptr, double *cy = nullptr);

// Output rect of the ACTIVE picture in panel UV (may exceed 0..1 when the
// picture overfills, e.g. bars fully removed on a narrower panel) and the
// per-axis map ratio the shader applies inside that rect.
//
// The rect is the destination in the sense NlsPartialFill means it: at
// barFill = 1 the frame is drawn as large as the panel needs, and the ACTIVE
// part of that drawing lands on the panel. On a 3440x1440 panel with a 2.39:1
// active area that is exactly 3440x1440 — no bars, no crop.
void ComputeNlsGeometry(const NlsSettings &s, float outRect[4], float ratio[2],
                        const float active[4], int panelW, int panelH,
                        int srcW, int srcH);

}  // namespace uq
// Post-field: the two SMOOTH fields the deband and the cheap micro-contrast
// need, computed at HALF the source resolution because neither field carries
// content near the source's Nyquist:
//
//   proxy   source Y -> SDR luma (the same 1-D tone map the fused pass applies
//           to a neutral pixel), R16F at half res. MC's ratio cancels a systematic
//           curve error (numerator and denominator go through the same map), so
//           an approximate map is safe; a luma-only one is all the fields need.
//   fields  R = local average minus centre luma, G = MC lift (already capped by
//           MCRatioCap). RG16F at half res.
//
// The full-res consumer is the fused pass itself (uField): the threshold
// decision, the multiply and the grain all happen there, per pixel, for the
// cost of two bilinear fetches. At 4K that replaces a full-resolution pass with
// ~10 fetches per pixel and its 33 MB read + 33 MB write.
//
// Known and accepted differences from the full-res deband pass:
//   * the local correction is added to the picture's own luma and applied as
//     a ratio, preserving chroma. Absolute proxy/picture differences do not
//     prevent smoothing or pull the picture toward an approximate tone map;
//   * MC's blur is 1.18 PROXY texels = 2.36 source texels: at 4K that is the
//     same "micro" scale in viewing terms, and below half res it stops being
//     micro-contrast at all, which is why the proxy is not quarter-res;
//   * grain stays full-res (a hash in the fused pass), because upsampled noise
//     reads as soft blotches.
#pragma once

#include <GLES3/gl3.h>

namespace uq {

struct PostFieldCfg {
    float threshold = 32.0f;   // deband threshold, 1/16384 units (unchanged)
    float range = 12.0f;       // deband radius in SOURCE texels
    float taps = 4.0f;         // 2 or 4 stochastic taps
    float clock = 0.0f;        // grain/pattern seed
    int mcOn = 0;
    // 0 = MC only: the deband local average is not computed (its field slot is
    // unused when the fused pass has no deband threshold). The proxy stays
    // exact, so the MC lift is unchanged.
    int debandOn = 1;
    float mcStrength = 0.15f, mcZoneLo = 0.15f, mcRatioCap = 1.4f;
    // The 1-D tone map the proxy reproduces (see the header comment).
    int curveOn = 1;
    float sdrNits = 120.0f, exposure = 1.5874f, hableInv = 1.0f;
    int sdrIn = 0;             // SDR source: the proxy is the code value itself
    // The grade's scalar gain (ML curve on I), so the fields live in the same
    // domain as the graded picture.
    int mlOn = 0;
    float mlG = 1.0f, mlS = 1.0f, mlR = 0.0f, mlToe = 0.0f, mlKnee = 0.25f;
    float mlGuard = 0.85f, mlHiKnee = 0.75f, mlBlackFloor = 0.15f;
};

class PostField {
public:
    // uintPlanes: integer P010 planes (same family flag as FusedPass).
    bool init(bool uintPlanes, bool curveLut = false);
    void shutdown();
    bool ready() const { return progProxy_ && progField_ && tex_ && fbo_; }

    // Build both fields for this frame. yTex is the texture the fused pass will
    // draw from (plane Y, or the RGB source when rgbInput); the proxy samples
    // it with the same flip the fused pass will use, so the field is indexed by
    // the fused pass's own source coordinate.
    void build(GLuint yTex, GLuint rgbTex, int srcW, int srcH, int flipY,
               const PostFieldCfg &c);
    void beginFrame() {}   // reserved: nothing to reap (no async readback)

    GLuint tex() const { return tex_; }
    int width() const { return w_; }
    int height() const { return h_; }

private:
    GLuint progProxy_ = 0, progField_ = 0;
    GLuint progLut_ = 0, texLut_ = 0, fboLut_ = 0;
    bool curveLut_ = true;
    GLuint texL_ = 0, fboL_ = 0;      // R16F half-res luma proxy
    GLuint tex_ = 0, fbo_ = 0;        // RG16F half-res fields
    GLuint vbo_ = 0;
    int w_ = 0, h_ = 0;
    bool uint_ = false;
    GLint pY_ = -1, pSrc_ = -1, pFlip_ = -1, pSdrIn_ = -1, pCurve_ = -1;
    GLint pSdrNits_ = -1, pExposure_ = -1, pHable_ = -1, pOut_ = -1;
    GLint pMlOn_ = -1, pMlG_ = -1, pMlS_ = -1, pMlR_ = -1, pMlToe_ = -1;
    GLint pMlKnee_ = -1, pMlGuard_ = -1, pMlHi_ = -1, pMlFloor_ = -1;
    GLint pRgbOn_ = -1, pRgb_ = -1;
    GLint fL_ = -1, fOut_ = -1, fClock_ = -1, fRange_ = -1, fTaps_ = -1;
    GLint fMcOn_ = -1, fMcS_ = -1, fMcZ_ = -1, fMcR_ = -1;
    GLint fDeb_ = -1;
};

}  // namespace uq
// Fused colour pass: selection-7 pre-curve -> 2020->709 -> grade -> headroom
// -> gamut, in one program, reading either the VP planar planes or an RGB F16
// source-domain texture (player). GL state and uniforms live here; the caller
// supplies the framebuffer, viewport and quad and calls draw().
#pragma once

#include <GLES3/gl3.h>

namespace uq {

struct FusedTone {
    float sdrNits = 120.0f;
    float exposure = 1.5874f;
    float ceilNits = 576.0f;
    float gamutCap = 0.5f;
    float refWhite = 203.0f;
    float sharpen = 0.0f;
    float peak = 10.0f;            // instrument only
    int curveOn = 1, gamutOn = 1, headroomOn = 1, passthrough = 0;
    // Output primaries (Windows hdr.outputGamut): 0 = BT.709, 1 = BT.2020,
    // 2 = DCI-P3 (D65). Follow-source is resolved by the caller.
    int outGamut = 0;
    // DISPLAY TARGET (Windows hdr.transfer / hdr.blackNits). transfer:
    // 0 = 2.2, 1 = 2.4, 2 = BT.1886, 3 = sRGB, 4 = 2.0, 5 = follow source.
    // black is the panel black normalised to the SDR white. Both no-ops at
    // the defaults (5 / 0).
    int dispTransfer = 5;
    float dispBlack = 0.0f;
};

struct FusedGrade {
    float on = 0.0f;
    float S = 1.0f, g = 1.0f, R = 0.0f;
    float toe = 0.0f, knee = 0.25f, guard = 0.85f;
    float hiKnee = 0.75f;
    float hiDesat = 0.39f;
    float blackFloor = 0.15f;
    float peakPq = 0.0f;
    // CHROMA TUNER (Windows ps_ml_chroma.hlsl). Defaults are the Windows
    // shipped values; chromaOn = 0 is the master gate and leaves the pass
    // bit-identical to before it existed.
    float chromaOn = 0.0f;
    // Fire is 1.35 in the Windows config but its own clamp is 1.3, so the
    // effective shipped value — and the one that matters — is 1.30.
    float chromaNeutral = 1.20f, chromaFire = 1.30f;
    float chromaKnee = 0.55f, chromaSkin = 0.95f;
    // TASTE (Windows ps_ml_taste.hlsl), normalised -1..1. Both zero = exact
    // no-op; the dials are the user's and run AFTER the automatic grade.
    float tasteShadow = 0.0f, tastePunch = 0.0f;
};

// Per-frame Dolby Vision metadata (RPU mapping + FEL NLQ), already in the
// units the shader wants. Matrices are ROW-major: m[row*3+col].
struct FusedDv {
    float on = 0.0f, nlq = 0.0f;
    float codeScale = 1023.0f / 1024.0f;   // (2^BL_bits - 1) / 2^BL_bits
    float yccOff[3] = {0.0f, 0.0f, 0.0f};
    float ycc[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float lms[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float pivLo[3] = {0, 0, 0}, pivHi[3] = {1, 1, 1};
    int pivN[3] = {0, 0, 0};
    float piv[3][9] = {};
    float poly[3][8][3] = {};
    float nlqOff[3] = {}, nlqSlope[3] = {}, nlqThr[3] = {}, nlqMax[3] = {};
    // MMR segments (mapping_idc 1). Too many coefficients for uniforms, so they
    // go to a 7 x 24 RGBA32F texture: rows c*8+segment.
    int hasMmr = 0;
    int mmrOrder[3][8] = {};
    float mmrConst[3][8] = {};
    float mmrCoef[3][8][3][7] = {};
};

class FusedPass {
public:
    // fragSrc is the fused fragment shader (FS_PLANAR); the vertex shader is
    // internal. Builds the PQ LUT textures and a full-screen quad.
    bool init(const char *fragSrc, bool capture = false);
    void shutdown();

    void setTone(const FusedTone &t);
    void setGrade(const FusedGrade &g);
    // Update ONLY the chroma/taste fields. A live taste move must not re-push
    // the grade dials: with AUTO on, those were replaced per scene by the model
    // and re-pushing the params copy would revert the picture until the next
    // scene cut.
    void setTaste(const FusedGrade &g);
    // Output primaries: 0 = BT.709, 1 = BT.2020, 2 = DCI-P3 (D65). Selects the
    // converter matrix and whether the 709 capacity constraint runs.
    void setOutputGamut(int mode);
    // Dolby Vision mapping for the next frames (on = 0 disables the branch).
    void setDv(const FusedDv &d);
    // Live MMR reshape grid: 0 = exact per-pixel, 64/96/128 = 3-D LUT. The
    // atlas is recreated on change; called from the render thread (GL current).
    void setDvLutN(int n);
    int dvLutN() const { return wantLutN_; }
    // Grade LUT: bake the whole pointwise chain (grade -> chroma -> gamut ->
    // taste) into an N^3 atlas. 0 = exact per-pixel. The builder calls the
    // same zionChain() the exact path runs, so only interpolation differs.
    void setGradeLutN(int n);
    bool prepareGradeLut();
    int gradeLutN() const { return wantGradeLutN_; }
    // The builder's PQ implementation must match the main shader's (analytic
    // vs the LUT textures); set before the first LUT build.
    void setAnalyticPq(bool on) { analyticPq_ = on; }
    // Output-quantiser dither (TPDF 1 LSB at 10 bits). On by default.
    void setDither(bool on) { ditherOn_ = on; }
    bool dither10() const { return ditherOn_; }
    // Enhancement-layer geometry, for scaling BL coords into the EL texture.
    void setDvElSize(int w, int h) { elW_ = w; elH_ = h; }
    void setSourceSize(int w, int h);
    void setRgbInput(bool on, bool sdrEncoded);
    // 4:2:0 sources (P010 / NV15) carry half-height chroma; 4:2:2 (VP ingest)
    // indexes chroma by the luma row.
    void setChroma420(bool on) { chroma420_ = on ? 1 : 0; }
    // 4:4:4: chroma is full width, so it is indexed by the luma column.
    void setChroma444(bool on) { chroma444_ = on ? 1 : 0; }
    // SDR (gamma-encoded) source: bypass the PQ tone map entirely.
    void setSdrSource(bool on) { sdrOn_ = on; }
    void setInputBt709(bool on) { inputBt709_ = on; }
    // Whether the source is stored bottom-up relative to the framebuffer.
    void setFlipY(bool on) { flipY_ = on ? 1 : 0; }
    // EL planes arrive as unpacked float textures (zero-copy path) rather than
    // integer codes (upload path).
    void setElFloat(bool on) { elFloat_ = on ? 1 : 0; }

    // FUSED NLS: this pass becomes the warp, drawing once into the panel instead
    // of a source-resolution intermediate plus a separate warp pass. Geometry
    // identical to NlsDrawParams; on = 0 restores a plain full-frame draw.
    struct NlsMap {
        int on = 0;
        float active[4] = {0, 0, 1, 1};   // source UV, bottom-up
        float out[4] = {0, 0, 1, 1};      // panel UV of the image rect
        float ratio[2] = {1, 1};
        float crop[2] = {0, 0};
        float strength = 1.0f, center = 0.45f, curve = 1.2f;
    };
    void setNlsMap(const NlsMap &n) { nls_ = n; nlsSet_ = true; }
    void clearNlsMap() { nls_.on = 0; nlsSet_ = true; }

    // POST-FIELD (post_field.h): the deband local average (R) and the cheap
    // micro-contrast lift (G) at half resolution, applied at full res at the
    // end of this shader. fieldTex = 0 disables the correction; grain and its
    // clock apply with or without it.
    void setPost(GLuint fieldTex, float threshold, float grain, float clock);
    // The 1/hable(ceilRel) this instance is using, so post_field's 1-D proxy
    // maps with the same divisor (the fields live in the output's domain).
    float hableInv() const { return hableInv_; }

    // Draws into the current framebuffer: YUV planes (units 0/1) + LUTs
    // (2/3), or an RGB F16 texture bound by the caller (unit 4). elY/elUV are
    // the DV enhancement layer (units 5/6), sampled only when uDvNlq is set.
    void draw(GLuint yTex, GLuint uvTex, GLuint elY = 0, GLuint elUV = 0);
    GLuint program() const { return prog_; }
    // Instrument: print what this instance holds and what its PROGRAM actually
    // has bound (state vs GL can diverge when uniforms are set on the wrong
    // instance, which is invisible from C++ alone).
    void probe(const char *tag);
    float dvOn() const { return dv_.on; }
    // PQ LUT textures (EOTF, sqrt-indexed OETF), for other passes (MC).
    GLuint lutEotf() const { return texEotf_; }
    GLuint lutEnc() const { return texEnc_; }

private:
    GLuint prog_ = 0, texEotf_ = 0, texEnc_ = 0, vbo_ = 0;
    GLuint texMmr_ = 0;
    // MMR 3-D LUT prototype (ZION_DV_LUT=N). Rebuilt when the per-frame RPU
    // mapping changes; off = the exact per-pixel reshape.
    GLuint lutProg_ = 0, lutTex_ = 0, lutFbo_ = 0;
    int lutN_ = 0, lutG_ = 0, lutSize_ = 0;
    GLenum lutFormat_ = 0;
    // Grade LUT atlas (see setGradeLutN). Separate program and texture from the
    // DV one: they bake different functions and must be able to coexist.
    GLuint gradeLutProg_ = 0, gradeLutTex_ = 0, gradeLutFbo_ = 0;
    int gradeLutN_ = 0, gradeLutG_ = 0, gradeLutSize_ = 0;
    GLenum gradeLutFormat_ = 0;
    int wantGradeLutN_ = 0;
    bool gradeLutDirty_ = true;
    // Quantised chain-parameter key: the atlas is rebuilt only when this moves,
    // not on every AUTO re-prediction (see chain_key in fused_pass.cpp).
    unsigned long long chainKey_ = 0;
    bool chainKeySet_ = false;
    bool analyticPq_ = false;
    bool capture_ = false;
    float gradeLutProbe_ = 0.0f;
    // Trained P(skin) 96x96 R8 LUT, embedded in skin_lut_data.h. With the
    // texture absent the shader samples black: the boost runs unguarded, which
    // is exactly Windows' disabled-LUT behaviour scaled to zero protection.
    GLuint skinLut_ = 0;
    float skinUV_[4] = {-0.2009204f, 0.3294945f, -0.249405f, 0.1967453f};
    // Requested grid (the setting). The atlas is allocated lazily on the first
    // draw that actually uses it: a fused-pass instance that never draws DVs
    // (the player owns fpZc; fp is the upload path) must not hold 15 MB.
    int wantLutN_ = 0;
    bool lutOn_ = false;
    unsigned long long lutHash_ = 0;
    GLint lLutOn_ = -1, lLut_ = -1, lLutN_ = -1, lLutG_ = -1;
    GLint lLutLo_ = -1, lLutHi_ = -1;
    GLint lLutProbe_ = -1;
    float lutProbe_ = 0.0f;
    GLint lDitherOn_ = -1, lDitherClock_ = -1;
    GLint lChromaOn_ = -1, lChromaNeutral_ = -1, lChromaFire_ = -1;
    GLint lChromaKnee_ = -1, lChromaSkin_ = -1;
    GLint lSkinLut_ = -1, lSkinUV_ = -1;
    GLint lTasteOn_ = -1, lTasteShadow_ = -1, lTastePunch_ = -1;
    GLint lGradeLutOn_ = -1, lGradeLut_ = -1, lGradeLutN_ = -1, lGradeLutG_ = -1;
    GLint lGradeLutProbe_ = -1;
    GLint lGradeLutLinear_ = -1;
    GLint lOutGamut_ = -1, lGamutMap709_ = -1;
    GLint lDispTransfer_ = -1, lDispBlack_ = -1;
    bool ditherOn_ = true;
    unsigned ditherFrame_ = 0;
    bool createDvLutProgram();
    bool createDvLutN(int n);
    void destroyDvLutN();
    void buildDvLut();
    bool ensureGradeLutProgram();
    bool createGradeLutN(int n);
    void destroyGradeLutN();
    void buildGradeLut();
    void createSkinLut();
    GLint lY_ = -1, lUV_ = -1, lPq_ = -1, lEnc_ = -1, lRgb_ = -1;
    GLint lSrcRgb_ = -1, lSdrIn_ = -1, lInputBt709_ = -1, lSrc_ = -1;
    bool inputBt709_ = false;
    GLint lSdrNits_ = -1, lExposure_ = -1, lPeak_ = -1, lSharpen_ = -1;
    GLint lMlOn_ = -1, lMlG_ = -1, lMlS_ = -1, lMlR_ = -1, lMlToe_ = -1;
    GLint lMlKnee_ = -1, lMlGuard_ = -1, lMlHiKnee_ = -1, lMlPeakPq_ = -1;
    GLint lCeil_ = -1, lGamutCap_ = -1, lRefWhite_ = -1, lHiDesat_ = -1;
    GLint lBlackFloor_ = -1;
    GLint lCurveOn_ = -1, lGamutOn_ = -1, lHeadroomOn_ = -1, lPassthrough_ = -1;
    GLint lChroma420_ = -1;
    int chroma420_ = 0;
    GLint lChroma444_ = -1;
    int chroma444_ = 0;
    GLint lFlipY_ = -1;
    int flipY_ = 1;
    GLint lDvOn_ = -1, lDvNlq_ = -1, lDvCodeScale_ = -1;
    GLint lDvYccOff_ = -1, lDvYcc_ = -1, lDvLms_ = -1;
    GLint lDvPivLo_ = -1, lDvPivHi_ = -1;
    GLint lDvN_[3] = {-1, -1, -1};
    GLint lDvPiv_[3] = {-1, -1, -1};
    GLint lDvC_[3] = {-1, -1, -1};
    GLint lDvNlqOff_ = -1, lDvNlqSlope_ = -1, lDvNlqThr_ = -1, lDvNlqMax_ = -1;
    GLint lElY_ = -1, lElUV_ = -1, lElScale_ = -1;
    GLint lElFloat_ = -1, lElYf_ = -1, lElUVf_ = -1;
    int elFloat_ = 0;
    GLint lResProbe_ = -1;
    float resProbe_ = 0.0f;
    GLuint fieldTex_ = 0;
    float fieldThr_ = 0.0f, grain_ = 0.0f, clock_ = 0.0f;
    GLint lField_ = -1, lFieldOn_ = -1, lFieldThr_ = -1, lFieldGrain_ = -1;
    GLint lFieldClock_ = -1;
    GLint lDvMmrOn_ = -1, lDvMmr_ = -1;
    FusedDv dv_;
    NlsMap nls_;
    bool nlsSet_ = false;
    GLint lHableInv_ = -1;
    float hableInv_ = 1.0f;
    GLuint toneLut_ = 0;
    GLint lToneLut_ = -1, lToneLutOn_ = -1;
    bool toneLutDirty_ = true;
    void buildToneLut();
    GLint lNlsMap_ = -1, lNlsActive_ = -1, lNlsOut_ = -1, lNlsRatio_ = -1;
    GLint lNlsCrop_ = -1, lNlsStrength_ = -1, lNlsCenter_ = -1, lNlsCurve_ = -1;
    int elW_ = 0, elH_ = 0;
    int w_ = 0, h_ = 0;
    bool rgbOn_ = false, sdrOn_ = false;
    FusedTone tone_;
    FusedGrade grade_;
};

}  // namespace uq

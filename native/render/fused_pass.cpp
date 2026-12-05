#include "fused_pass.h"

#include <algorithm>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "pq_lut.h"
#include "fused_shader.h"   // FS_DV_LUT / FS_GRADE_LUT / VS_LUT
#include "skin_lut_data.h"  // trained P(skin) 96x96 R8 asset, embedded

namespace uq {
namespace {

const char *kVs =
    "#version 300 es\n"
    "in vec2 pos; in vec2 uv; out vec2 v_uv;\n"
    "void main(){ v_uv = uv; gl_Position = vec4(pos,0.0,1.0); }\n";

GLuint compile(GLenum type, const char *src) {
    GLuint id = glCreateShader(type);
    glShaderSource(id, 1, &src, nullptr);
    glCompileShader(id);
    GLint ok = 0;
    glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(id, sizeof log, nullptr, log);
        fprintf(stderr, "fused_pass shader: %s\n", log);
    }
    return id;
}

// Same Hable expression as the shader, for its frame-constant divisor.
static float hable_cpu(float x) {
    const float A = 0.15f, B = 0.50f, C = 0.10f, D = 0.20f, E = 0.02f, F = 0.30f;
    return ((x * (A * x + C * B) + D * E) / (x * (A * x + B) + D * F)) - E / F;
}

// The grade LUT is a function of these parameters. Rebuild only when the
// QUANTISED set changes: AUTO re-predicts every frame and its values jitter in
// the third decimal (measured g 1.4506 -> 1.4495, R 0.1928 -> 0.1911), which
// set a dirty flag every frame and rebuilt the whole atlas for a change no one
// can see. 1/256 is below the LUT's own interpolation error.
static unsigned long long chain_key(const FusedGrade &g, const FusedTone &t) {
    auto q = [](float v) { return (long long)std::llround((double)v * 256.0); };
    unsigned long long h = 1469598103934665603ull;
    auto mix = [&h](long long v) {
        h ^= (unsigned long long)v;
        h *= 1099511628211ull;
    };
    mix(q(g.on)); mix(q(g.S)); mix(q(g.g)); mix(q(g.R));
    mix(q(g.toe)); mix(q(g.knee)); mix(q(g.guard)); mix(q(g.hiKnee));
    mix(q(g.hiDesat)); mix(q(g.blackFloor));
    mix(q(g.chromaOn)); mix(q(g.chromaNeutral)); mix(q(g.chromaFire));
    mix(q(g.chromaKnee)); mix(q(g.chromaSkin));
    mix(q(g.tasteShadow)); mix(q(g.tastePunch));
    mix(q((float)t.gamutOn)); mix(q(t.gamutCap));
    // Output primaries change the constrain gate, which is inside the chain.
    mix(q((float)t.outGamut));
    return h;
}

}  // namespace

bool FusedPass::init(const char *fragSrc, bool capture) {
    capture_ = capture;
    prog_ = glCreateProgram();
    glAttachShader(prog_, compile(GL_VERTEX_SHADER, kVs));
    glAttachShader(prog_, compile(GL_FRAGMENT_SHADER, fragSrc));
    glLinkProgram(prog_);
    GLint ok = 0;
    glGetProgramiv(prog_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(prog_, sizeof log, nullptr, log);
        fprintf(stderr, "fused_pass link: %s\n", log);
        return false;
    }

    lY_ = glGetUniformLocation(prog_, "uY");
    lUV_ = glGetUniformLocation(prog_, "uUV");
    lPq_ = glGetUniformLocation(prog_, "uPQLut");
    lEnc_ = glGetUniformLocation(prog_, "uPQEncT");
    lRgb_ = glGetUniformLocation(prog_, "uRgb");
    lSrcRgb_ = glGetUniformLocation(prog_, "uSrcRgb");
    lSdrIn_ = glGetUniformLocation(prog_, "uSdrIn");
    lInputBt709_ = glGetUniformLocation(prog_, "uInputBt709");
    lSrc_ = glGetUniformLocation(prog_, "src");
    lSdrNits_ = glGetUniformLocation(prog_, "uSdrNits");
    lExposure_ = glGetUniformLocation(prog_, "uExposure");
    lPeak_ = glGetUniformLocation(prog_, "uPeak");
    lSharpen_ = glGetUniformLocation(prog_, "uSharpen");
    lMlOn_ = glGetUniformLocation(prog_, "uMLOn");
    lMlG_ = glGetUniformLocation(prog_, "uMLg");
    lMlS_ = glGetUniformLocation(prog_, "uMLS");
    lMlR_ = glGetUniformLocation(prog_, "uMLR");
    lMlToe_ = glGetUniformLocation(prog_, "uMLToe");
    lMlKnee_ = glGetUniformLocation(prog_, "uMLKnee");
    lMlGuard_ = glGetUniformLocation(prog_, "uMLGuard");
    lMlHiKnee_ = glGetUniformLocation(prog_, "uMLHiKnee");
    lMlPeakPq_ = glGetUniformLocation(prog_, "uMLPeakPq");
    lCeil_ = glGetUniformLocation(prog_, "uCeilNits");
    lGamutCap_ = glGetUniformLocation(prog_, "uGamutCap");
    lRefWhite_ = glGetUniformLocation(prog_, "uRefWhite");
    lHiDesat_ = glGetUniformLocation(prog_, "uMLHiDesat");
    lBlackFloor_ = glGetUniformLocation(prog_, "uMLBlackFloor");
    lCurveOn_ = glGetUniformLocation(prog_, "uCurveOn");
    lGamutOn_ = glGetUniformLocation(prog_, "uGamutOn");
    lHeadroomOn_ = glGetUniformLocation(prog_, "uHeadroomOn");
    lPassthrough_ = glGetUniformLocation(prog_, "uPassthrough");
    lChroma420_ = glGetUniformLocation(prog_, "uChroma420");
    lChroma444_ = glGetUniformLocation(prog_, "uChroma444");
    lFlipY_ = glGetUniformLocation(prog_, "uFlipY");
    lNlsMap_ = glGetUniformLocation(prog_, "uNlsMap");
    lHableInv_ = glGetUniformLocation(prog_, "uHableInv");
    lToneLut_ = glGetUniformLocation(prog_, "uToneLut");
    lToneLutOn_ = glGetUniformLocation(prog_, "uToneLutOn");
    lNlsActive_ = glGetUniformLocation(prog_, "uNlsActive");
    lNlsOut_ = glGetUniformLocation(prog_, "uNlsOut");
    lNlsRatio_ = glGetUniformLocation(prog_, "uNlsRatio");
    lNlsCrop_ = glGetUniformLocation(prog_, "uNlsCrop");
    lNlsStrength_ = glGetUniformLocation(prog_, "uNlsStrength");
    lNlsCenter_ = glGetUniformLocation(prog_, "uNlsCenter");
    lNlsCurve_ = glGetUniformLocation(prog_, "uNlsCurve");
    lDvOn_ = glGetUniformLocation(prog_, "uDvOn");
    lDvNlq_ = glGetUniformLocation(prog_, "uDvNlq");
    lDvCodeScale_ = glGetUniformLocation(prog_, "uDvCodeScale");
    lDvYccOff_ = glGetUniformLocation(prog_, "uDvYccOff");
    lDvYcc_ = glGetUniformLocation(prog_, "uDvYcc");
    lDvLms_ = glGetUniformLocation(prog_, "uDvLms");
    lDvPivLo_ = glGetUniformLocation(prog_, "uDvPivLo");
    lDvPivHi_ = glGetUniformLocation(prog_, "uDvPivHi");
    const char *pivN[3] = {"uDvN0", "uDvN1", "uDvN2"};
    const char *pivA[3] = {"uDvPiv0", "uDvPiv1", "uDvPiv2"};
    const char *coefA[3] = {"uDvC0", "uDvC1", "uDvC2"};
    for (int c = 0; c < 3; c++) {
        lDvN_[c] = glGetUniformLocation(prog_, pivN[c]);
        lDvPiv_[c] = glGetUniformLocation(prog_, pivA[c]);
        lDvC_[c] = glGetUniformLocation(prog_, coefA[c]);
    }
    lDvNlqOff_ = glGetUniformLocation(prog_, "uDvNlqOff");
    lDvNlqSlope_ = glGetUniformLocation(prog_, "uDvNlqSlope");
    lDvNlqThr_ = glGetUniformLocation(prog_, "uDvNlqThr");
    lDvNlqMax_ = glGetUniformLocation(prog_, "uDvNlqMax");
    lElY_ = glGetUniformLocation(prog_, "uElY");
    lElUV_ = glGetUniformLocation(prog_, "uElUV");
    lElScale_ = glGetUniformLocation(prog_, "uElScale");
    lElFloat_ = glGetUniformLocation(prog_, "uElFloat");
    lElYf_ = glGetUniformLocation(prog_, "uElYf");
    lElUVf_ = glGetUniformLocation(prog_, "uElUVf");
    lDvMmrOn_ = glGetUniformLocation(prog_, "uDvMmrOn");
    lDvMmr_ = glGetUniformLocation(prog_, "uDvMmr");
    lLutOn_ = glGetUniformLocation(prog_, "uDvLutOn");
    lLut_ = glGetUniformLocation(prog_, "uDvLut");
    lLutN_ = glGetUniformLocation(prog_, "uDvLutN");
    lLutG_ = glGetUniformLocation(prog_, "uDvLutG");
    lLutLo_ = glGetUniformLocation(prog_, "uDvLutLo");
    lLutHi_ = glGetUniformLocation(prog_, "uDvLutHi");
    lLutProbe_ = glGetUniformLocation(prog_, "uDvLutProbe");
    lDitherOn_ = glGetUniformLocation(prog_, "uDitherOn");
    lDitherClock_ = glGetUniformLocation(prog_, "uDitherClock");
    lChromaOn_ = glGetUniformLocation(prog_, "uChromaOn");
    lChromaNeutral_ = glGetUniformLocation(prog_, "uChromaNeutral");
    lChromaFire_ = glGetUniformLocation(prog_, "uChromaFire");
    lChromaKnee_ = glGetUniformLocation(prog_, "uChromaKnee");
    lChromaSkin_ = glGetUniformLocation(prog_, "uChromaSkin");
    lSkinLut_ = glGetUniformLocation(prog_, "uSkinLut");
    lSkinUV_ = glGetUniformLocation(prog_, "uSkinUV");
    lTasteOn_ = glGetUniformLocation(prog_, "uTasteOn");
    lTasteShadow_ = glGetUniformLocation(prog_, "uTasteShadow");
    lTastePunch_ = glGetUniformLocation(prog_, "uTastePunch");
    lGradeLutOn_ = glGetUniformLocation(prog_, "uGradeLutOn");
    lGradeLut_ = glGetUniformLocation(prog_, "uGradeLut");
    lGradeLutN_ = glGetUniformLocation(prog_, "uGradeLutN");
    lGradeLutG_ = glGetUniformLocation(prog_, "uGradeLutG");
    lGradeLutProbe_ = glGetUniformLocation(prog_, "uGradeLutProbe");
    lGradeLutLinear_ = glGetUniformLocation(prog_, "uGradeLutLinear");
    lOutGamut_ = glGetUniformLocation(prog_, "uOutGamut");
    lGamutMap709_ = glGetUniformLocation(prog_, "uGamutMap709");
    lDispTransfer_ = glGetUniformLocation(prog_, "uDispTransfer");
    lDispBlack_ = glGetUniformLocation(prog_, "uDispBlack");
    lResProbe_ = glGetUniformLocation(prog_, "uResProbe");
    lField_ = glGetUniformLocation(prog_, "uField");
    lFieldOn_ = glGetUniformLocation(prog_, "uFieldOn");
    lFieldThr_ = glGetUniformLocation(prog_, "uFieldThr");
    lFieldGrain_ = glGetUniformLocation(prog_, "uFieldGrain");
    lFieldClock_ = glGetUniformLocation(prog_, "uFieldClock");

    // PQ LUTs (normalised EOTF, sqrt-indexed OETF).
    PqLuts luts;
    buildPqLuts(&luts);
    fprintf(stderr, "PQ LUT: eotf max code err %.5f, oetf max code err %.5f\n",
            luts.maxEotfErr, luts.maxOetfErr);
    glGenTextures(1, &texEotf_);
    glBindTexture(GL_TEXTURE_2D, texEotf_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, PqLuts::kEotfSize, 1, 0, GL_RED,
                 GL_FLOAT, luts.eotf);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenTextures(1, &texEnc_);
    glBindTexture(GL_TEXTURE_2D, texEnc_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, PqLuts::kOetfSize, 1, 0, GL_RED,
                 GL_FLOAT, luts.oetf);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    const bool floatLinear = std::strstr(
        (const char *)glGetString(GL_EXTENSIONS), "GL_OES_texture_float_linear") != nullptr;
    if (capture_ && !floatLinear)
        fprintf(stderr, "fused_pass: float32 filtering unavailable; capture uses exact tone\n");
    if (capture_ && floatLinear) {
        glGenTextures(1, &toneLut_);
        glBindTexture(GL_TEXTURE_2D, toneLut_);
        glTexImage2D(GL_TEXTURE_2D,0,GL_R32F,8192,1,0,GL_RED,GL_FLOAT,nullptr);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glBindTexture(GL_TEXTURE_2D,0);
        toneLutDirty_ = true;
    }

    glUseProgram(prog_);
    glUniform1i(lY_, 0);
    glUniform1i(lUV_, 1);
    glUniform1i(lPq_, 2);
    glUniform1i(lEnc_, 3);
    glUniform1i(lRgb_, 4);
    glUniform1i(lElY_, 5);
    glUniform1i(lElUV_, 6);
    // The float EL samplers share the units: only one family is sampled per
    // frame, selected by uElFloat.
    glUniform1i(lElYf_, 5);
    glUniform1i(lElUVf_, 6);
    // Grade LUT atlas (unit 10) and the trained skin LUT (unit 11). Both are
    // textures, not per-frame state; their uniforms are set here once.
    glUniform1i(lGradeLut_, 10);
    glUniform1i(lSkinLut_, 11);
    glUniform1i(lToneLut_, 12);
    // BT.709 output (Windows default) and the capacity pull enabled. Set here
    // so a pass that draws before the first setTone() is not left with a zero
    // matrix / disabled constrain.
    glUniform1f(lOutGamut_, 0.0f);
    glUniform1f(lGamutMap709_, 1.0f);
    glUniform1i(lDvMmr_, 7);
    glUniform1i(lField_, 8);
    glUniform1i(lLut_, 9);
    glUniform1f(lLutOn_, 0.0f);
    {
        const char *e = getenv("ZION_DV_LUT_PROBE");
        lutProbe_ = e ? (float)atof(e) : 0.0f;
    }
    glUniform1f(lLutProbe_, lutProbe_);
    {
        // Approved default: output TPDF dither, on for every profile.
        const char *e = getenv("ZION_DITHER10");
        ditherOn_ = !(e && e[0] == '0');
    }
    glUniform1f(lDitherOn_, ditherOn_ ? 1.0f : 0.0f);
    glUniform1f(lDitherClock_, 0.0f);

    // MMR coefficient table: 7 texels per (component, segment) row.
    glGenTextures(1, &texMmr_);
    glBindTexture(GL_TEXTURE_2D, texMmr_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, 7, 24, 0, GL_RGBA, GL_FLOAT,
                 nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    // MMR 3-D LUT: default 96^3 (quality-validated), overridable at startup
    // with ZION_DV_LUT and at runtime through setDvLutN / the UI row. The atlas
    // is allocated on the first draw that uses it, not at init.
    createDvLutProgram();
    {
        const char *e = getenv("ZION_DV_LUT");
        const int n = e ? atoi(e) : 96;
        wantLutN_ = (n >= 16 && n <= 128) ? n : 0;
        if (wantLutN_)
            fprintf(stderr, "fused_pass: DV LUT %d^3 (lazy)\n", wantLutN_);
    }
    // The skin asset is small, always needed for the chroma tuner, and its
    // absence changes the picture (no skin protection) — create it up front.
    createSkinLut();
    {
        // Off by default until the quality probe has cleared on this content;
        // the UI row / env make it live, and the exact path stays the reference.
        const char *e = getenv("ZION_GRADE_LUT");
        const int n = e ? atoi(e) : 0;
        wantGradeLutN_ = (n >= 16 && n <= 128) ? n : 0;
        if (wantGradeLutN_)
            fprintf(stderr, "fused_pass: grade LUT %d^3 (lazy)\n",
                    wantGradeLutN_);
        const char *p = getenv("ZION_GRADE_PROBE");
        gradeLutProbe_ = p ? (float)atoi(p) : 0.0f;
    }

    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    const float quad[] = {-1, -1, 0, 1, 1, -1, 1, 1, 1, 1, 1, 0,
                          -1, -1, 0, 1, 1, 1,  1, 0, -1, 1, 0, 0};
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    return true;
}

void FusedPass::shutdown() {
    if (prog_) glDeleteProgram(prog_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (texEotf_) glDeleteTextures(1, &texEotf_);
    if (texEnc_) glDeleteTextures(1, &texEnc_);
    if (texMmr_) glDeleteTextures(1, &texMmr_);
    if (toneLut_) glDeleteTextures(1,&toneLut_);
    toneLut_ = 0;
    destroyDvLutN();
    destroyGradeLutN();
    if (lutProg_) glDeleteProgram(lutProg_);
    if (gradeLutProg_) glDeleteProgram(gradeLutProg_);
    if (skinLut_) glDeleteTextures(1, &skinLut_);
    lutProg_ = 0;
    gradeLutProg_ = 0;
    skinLut_ = 0;
    prog_ = vbo_ = texEotf_ = texEnc_ = texMmr_ = 0;
}

void FusedPass::setTone(const FusedTone &t) {
    if (t.sdrNits != tone_.sdrNits || t.exposure != tone_.exposure ||
        t.ceilNits != tone_.ceilNits || t.dispBlack != tone_.dispBlack)
        toneLutDirty_ = true;
    tone_ = t;
    glUseProgram(prog_);
    glUniform1f(lSdrNits_, t.sdrNits);
    glUniform1f(lExposure_, t.exposure);
    glUniform1f(lCeil_, t.ceilNits);
    glUniform1f(lGamutCap_, t.gamutCap);
    glUniform1f(lRefWhite_, t.refWhite);
    glUniform1f(lPeak_, t.peak);
    glUniform1f(lSharpen_, t.sharpen);
    // 1/hable(ceilRel): constant per frame, so it is computed here rather than
    // per pixel (see the Hable block in the shader).
    {
        const float ceilRel =
            std::max(t.ceilNits, 1.0f) / std::max(t.sdrNits, 1.0f);
        glUniform1f(lHableInv_, 1.0f / std::max(hable_cpu(ceilRel), 1e-4f));
        hableInv_ = 1.0f / std::max(hable_cpu(ceilRel), 1e-4f);
    }
    glUniform1f(lCurveOn_, (float)t.curveOn);
    glUniform1f(lGamutOn_, (float)t.gamutOn);
    glUniform1f(lHeadroomOn_, (float)t.headroomOn);
    glUniform1f(lPassthrough_, (float)t.passthrough);
    glUniform1f(lOutGamut_, (float)t.outGamut);
    glUniform1f(lGamutMap709_, t.outGamut == 0 ? 1.0f : 0.0f);
    // DISPLAY TARGET: the final re-encode and the tone map's black floor.
    glUniform1f(lDispTransfer_, (float)t.dispTransfer);
    glUniform1f(lDispBlack_, t.dispBlack);
    // gamutCap is a chain input; invalidate only when the quantised set moved.
    const unsigned long long k = chain_key(grade_, tone_);
    if (!chainKeySet_ || k != chainKey_) {
        chainKey_ = k;
        chainKeySet_ = true;
        gradeLutDirty_ = true;
    }
}

void FusedPass::setOutputGamut(int mode) {
    if (mode < 0 || mode > 2) mode = 0;
    tone_.outGamut = mode;
    glUseProgram(prog_);
    glUniform1f(lOutGamut_, (float)mode);
    glUniform1f(lGamutMap709_, mode == 0 ? 1.0f : 0.0f);
    // The constrain gate is part of the baked chain: 709 applies the capacity
    // pull, 2020/P3 do not (Windows MLGamutMap709).
    const unsigned long long k = chain_key(grade_, tone_);
    if (!chainKeySet_ || k != chainKey_) {
        chainKey_ = k;
        chainKeySet_ = true;
        gradeLutDirty_ = true;
    }
}

void FusedPass::setGrade(const FusedGrade &g) {
    grade_ = g;
    glUseProgram(prog_);
    glUniform1f(lMlOn_, g.on);
    glUniform1f(lMlS_, g.S);
    glUniform1f(lMlG_, g.g);
    glUniform1f(lMlR_, g.R);
    glUniform1f(lMlToe_, g.toe);
    glUniform1f(lMlKnee_, g.knee);
    glUniform1f(lMlGuard_, g.guard);
    glUniform1f(lMlHiKnee_, g.hiKnee);
    glUniform1f(lMlPeakPq_, g.peakPq);
    glUniform1f(lHiDesat_, g.hiDesat);
    glUniform1f(lBlackFloor_, g.blackFloor);
    setTaste(g);
}

void FusedPass::setTaste(const FusedGrade &g) {
    grade_.chromaOn = g.chromaOn;
    grade_.chromaNeutral = g.chromaNeutral;
    grade_.chromaFire = g.chromaFire;
    grade_.chromaKnee = g.chromaKnee;
    grade_.chromaSkin = g.chromaSkin;
    grade_.tasteShadow = g.tasteShadow;
    grade_.tastePunch = g.tastePunch;
    glUseProgram(prog_);
    glUniform1f(lChromaOn_, g.chromaOn);
    glUniform1f(lChromaNeutral_, g.chromaNeutral);
    glUniform1f(lChromaFire_, g.chromaFire);
    glUniform1f(lChromaKnee_, g.chromaKnee);
    glUniform1f(lChromaSkin_, g.chromaSkin);
    glUniform4fv(lSkinUV_, 1, skinUV_);
    glUniform1f(lTasteShadow_, g.tasteShadow);
    glUniform1f(lTastePunch_, g.tastePunch);
    // Windows: the taste stage draws only when a SHAPE dial is non-zero. The
    // caller has already restricted this to the tone-mapped SDR path (the
    // shader's main() never reaches the chain on passthrough/SDR input), so
    // "either dial non-zero" is the whole gate.
    const bool taste = (g.tasteShadow != 0.0f) || (g.tastePunch != 0.0f);
    glUniform1f(lTasteOn_, taste ? 1.0f : 0.0f);
    const unsigned long long k = chain_key(grade_, tone_);
    if (!chainKeySet_ || k != chainKey_) {
        chainKey_ = k;
        chainKeySet_ = true;
        gradeLutDirty_ = true;
    }
}

void FusedPass::setDv(const FusedDv &d) {
    dv_ = d;
    lutHash_ = 0;   // the mapping may have changed: rebuild the LUT on next draw
    glUseProgram(prog_);
    glUniform1f(lDvOn_, d.on);
    glUniform1f(lDvNlq_, d.nlq);
    glUniform1f(lDvCodeScale_, d.codeScale);
    glUniform3fv(lDvYccOff_, 1, d.yccOff);
    glUniformMatrix3fv(lDvYcc_, 1, GL_TRUE, d.ycc);
    glUniformMatrix3fv(lDvLms_, 1, GL_TRUE, d.lms);
    glUniform3fv(lDvPivLo_, 1, d.pivLo);
    glUniform3fv(lDvPivHi_, 1, d.pivHi);
    for (int c = 0; c < 3; c++) {
        if (lDvN_[c] < 0)
            continue;
        glUniform1i(lDvN_[c], d.pivN[c]);
        glUniform1fv(lDvPiv_[c], 9, d.piv[c]);
        glUniform3fv(lDvC_[c], 8, &d.poly[c][0][0]);
    }
    glUniform3fv(lDvNlqOff_, 1, d.nlqOff);
    glUniform3fv(lDvNlqSlope_, 1, d.nlqSlope);
    glUniform3fv(lDvNlqThr_, 1, d.nlqThr);
    glUniform3fv(lDvNlqMax_, 1, d.nlqMax);
    glUniform1i(lDvMmrOn_, d.hasMmr);

    // MMR table, 7 texels per row: row = component * 8 + segment.
    // texel0 = (constant, order, -, -); texels 1..6 = per order, xyz then the
    // four cross terms, exactly libplacebo's packing.
    float tbl[24][7][4] = {};
    for (int c = 0; c < 3; c++) {
        for (int i = 0; i < 8; i++) {
            int row = c * 8 + i;
            tbl[row][0][0] = d.mmrConst[c][i];
            tbl[row][0][1] = (float)d.mmrOrder[c][i];
            for (int j = 0; j < 3; j++) {
                for (int k = 0; k < 3; k++)
                    tbl[row][1 + j * 2][k] = d.mmrCoef[c][i][j][k];
                for (int k = 3; k < 7; k++)
                    tbl[row][2 + j * 2][k - 3] = d.mmrCoef[c][i][j][k];
            }
        }
    }
    glBindTexture(GL_TEXTURE_2D, texMmr_);
    // GL errors are LATCHED and this context is shared with every other stage.
    // The check below used to report a stale 0x501 from the previous frame as
    // this upload's failure — seen as "fused: mmr upload err=0x501" during an
    // HDMI source renegotiation, where it claimed the DV MMR table had not been
    // uploaded when it had. Drain first so the report can only be this call's.
    while (glGetError() != GL_NO_ERROR) {}
    GLint prevAlign = 4, prevRowLen = 0;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &prevAlign);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &prevRowLen);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 7, 24, GL_RGBA, GL_FLOAT, tbl);
    {
        static int warn = 0;
        GLenum e = glGetError();
        if (e && warn++ < 3)
            fprintf(stderr, "fused: mmr table upload err=0x%x\n", e);
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, prevRowLen);
    glPixelStorei(GL_UNPACK_ALIGNMENT, prevAlign);
}

void FusedPass::probe(const char *tag) {
    if (prog_) glUseProgram(prog_);
    auto u1 = [&](GLint loc) {
        float v = -999.0f;
        if (loc >= 0) glGetUniformfv(prog_, loc, &v);
        return v;
    };
    float sc[2] = {-999.0f, -999.0f};
    if (lElScale_ >= 0) glGetUniformfv(prog_, lElScale_, sc);
    fprintf(stderr,
            "zion[%s]: prog=%u state{dvOn=%.1f chroma420=%d flipY=%d elW=%d "
            "elH=%d} gl{uDvOn=%.1f uDvNlq=%.1f uElFloat=%.1f uElScale=%.1fx%.1f "
            "uChroma420=%.1f uFlipY=%.1f uSdrNits=%.2f} locs{dvOn=%d elFloat=%d "
            "elYf=%d elY=%d}\n",
            tag, prog_, dv_.on, chroma420_, flipY_, elW_, elH_,
            u1(lDvOn_), u1(lDvNlq_), u1(lElFloat_), sc[0], sc[1],
            u1(lChroma420_), u1(lFlipY_), u1(lSdrNits_),
            lDvOn_, lElFloat_, lElYf_, lElY_);
}

void FusedPass::setSourceSize(int w, int h) {
    w_ = w;
    h_ = h;
}

void FusedPass::setRgbInput(bool on, bool sdrEncoded) {
    rgbOn_ = on;
    sdrOn_ = sdrEncoded;
}

void FusedPass::setPost(GLuint fieldTex, float threshold, float grain,
                        float clock) {
    fieldTex_ = fieldTex;
    fieldThr_ = threshold;
    grain_ = grain;
    clock_ = clock;
}

bool FusedPass::createDvLutProgram() {
    if (lutProg_) return true;
    lutProg_ = glCreateProgram();
    glAttachShader(lutProg_, compile(GL_VERTEX_SHADER, VS_LUT));
    glAttachShader(lutProg_, compile(GL_FRAGMENT_SHADER, FS_DV_LUT));
    glLinkProgram(lutProg_);
    GLint ok = 0;
    glGetProgramiv(lutProg_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(lutProg_, sizeof log, nullptr, log);
        fprintf(stderr, "fused_pass: DV LUT link: %s\n", log);
        glDeleteProgram(lutProg_);
        lutProg_ = 0;
    }
    return lutProg_ != 0;
}

void FusedPass::destroyDvLutN() {
    if (lutTex_) glDeleteTextures(1, &lutTex_);
    if (lutFbo_) glDeleteFramebuffers(1, &lutFbo_);
    lutTex_ = lutFbo_ = 0;
    lutOn_ = false;
    lutHash_ = 0;
}

bool FusedPass::createDvLutN(int n) {
    destroyDvLutN();
    if (!lutProg_ || n < 16 || n > 128) return false;
    lutN_ = n;
    lutG_ = (int)std::ceil(std::sqrt((double)n));
    lutSize_ = lutG_ * n;
    // Half-float first: half the memory of RGBA32F, and 10 mantissa bits add
    // at most ~0.25 code to the mapping (the probe measures it). Fall back to
    // 32F if the driver cannot render to 16F.
    for (int attempt = 0; attempt < 2; attempt++) {
        const GLenum fmt = attempt == 0 ? GL_RGBA16F : GL_RGBA32F;
        glGenTextures(1, &lutTex_);
        glBindTexture(GL_TEXTURE_2D, lutTex_);
        glTexImage2D(GL_TEXTURE_2D, 0, fmt, lutSize_, lutSize_, 0, GL_RGBA,
                     attempt == 0 ? GL_HALF_FLOAT : GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &lutFbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, lutFbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, lutTex_, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
            GL_FRAMEBUFFER_COMPLETE) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glBindTexture(GL_TEXTURE_2D, 0);
            lutFormat_ = fmt;
            break;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
        if (lutFbo_) glDeleteFramebuffers(1, &lutFbo_);
        if (lutTex_) glDeleteTextures(1, &lutTex_);
        lutFbo_ = lutTex_ = 0;
    }
    if (!lutTex_) {
        destroyDvLutN();
        return false;
    }
    lutOn_ = true;
    lutHash_ = 0;
    fprintf(stderr, "fused_pass: DV LUT %d^3 (atlas %dx%d, %s)\n", lutN_,
            lutSize_, lutSize_,
            lutFormat_ == GL_RGBA16F ? "RGBA16F" : "RGBA32F");
    return true;
}

void FusedPass::setDvLutN(int n) {
    if (!createDvLutProgram()) return;
    wantLutN_ = (n >= 16 && n <= 128) ? n : 0;
    if (wantLutN_ == 0) {
        destroyDvLutN();
        fprintf(stderr, "fused_pass: DV LUT off (exact reshape)\n");
        return;
    }
    // Recreate on the next draw that needs it (lazy), so a pass that does not
    // draw DVs never allocates the atlas.
    if (lutOn_ && lutN_ != wantLutN_) destroyDvLutN();
    fprintf(stderr, "fused_pass: DV MMR reshape set to %d^3\n", wantLutN_);
}

// Rebuild the MMR LUT for the current RPU mapping. One fragment per cell; the
// caller's framebuffer and viewport are restored (a pass that assumes the
// target is costly — the PostField black-screen lesson).
void FusedPass::buildDvLut() {
    GLint fbo = 0;
    GLint vp[4] = {0, 0, 1, 1};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_VIEWPORT, vp);
    glBindFramebuffer(GL_FRAMEBUFFER, lutFbo_);
    glViewport(0, 0, lutSize_, lutSize_);
    glUseProgram(lutProg_);
    auto u1 = [&](const char *n, float v) {
        GLint l = glGetUniformLocation(lutProg_, n);
        if (l >= 0) glUniform1f(l, v);
    };
    auto ui = [&](const char *n, int v) {
        GLint l = glGetUniformLocation(lutProg_, n);
        if (l >= 0) glUniform1i(l, v);
    };
    auto u3 = [&](const char *n, const float *v) {
        GLint l = glGetUniformLocation(lutProg_, n);
        if (l >= 0) glUniform3fv(l, 1, v);
    };
    auto uv = [&](const char *n, int count, const float *v) {
        GLint l = glGetUniformLocation(lutProg_, n);
        if (l >= 0) glUniform1fv(l, count, v);
    };
    auto u3v = [&](const char *n, int count, const float *v) {
        GLint l = glGetUniformLocation(lutProg_, n);
        if (l >= 0) glUniform3fv(l, count, v);
    };
    u3("uDvPivLo", dv_.pivLo);
    u3("uDvPivHi", dv_.pivHi);
    ui("uDvN0", dv_.pivN[0]);
    ui("uDvN1", dv_.pivN[1]);
    ui("uDvN2", dv_.pivN[2]);
    uv("uDvPiv0", 9, dv_.piv[0]);
    uv("uDvPiv1", 9, dv_.piv[1]);
    uv("uDvPiv2", 9, dv_.piv[2]);
    u3v("uDvC0", 8, &dv_.poly[0][0][0]);
    u3v("uDvC1", 8, &dv_.poly[1][0][0]);
    u3v("uDvC2", 8, &dv_.poly[2][0][0]);
    ui("uDvMmrOn", dv_.hasMmr ? 1 : 0);
    u1("uDvLutN", (float)lutN_);
    u1("uDvLutG", (float)lutG_);
    u3("uDvLutLo", dv_.pivLo);
    u3("uDvLutHi", dv_.pivHi);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texMmr_);
    ui("uDvMmr", 0);
    glDisable(GL_BLEND);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
}

// Trained P(skin) LUT: 4 floats (Cr/Cb ranges) + 2 u16 (N,N) + N*N u8 weights.
// Same asset and header the Windows renderer embeds (IDF_SKIN_LUT, 9236 B).
void FusedPass::createSkinLut() {
    if (skinLut_) return;
    if (kSkinLutBinSize < 20) {
        fprintf(stderr, "fused_pass: skin LUT asset empty\n");
        return;
    }
    float hdr[4];
    std::memcpy(hdr, kSkinLutBin, sizeof hdr);
    uint16_t n0 = 0, n1 = 0;
    std::memcpy(&n0, kSkinLutBin + 16, sizeof n0);
    std::memcpy(&n1, kSkinLutBin + 18, sizeof n1);
    if (n0 == 0 || n0 != n1 || kSkinLutBinSize < 20 + (int)n0 * (int)n0) {
        fprintf(stderr, "fused_pass: skin LUT header invalid (N=%u/%u, %d B)\n",
                (unsigned)n0, (unsigned)n1, kSkinLutBinSize);
        return;
    }
    for (int i = 0; i < 4; i++) skinUV_[i] = hdr[i];
    glGenTextures(1, &skinLut_);
    glBindTexture(GL_TEXTURE_2D, skinLut_);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, n0, n0, 0, GL_RED, GL_UNSIGNED_BYTE,
                 kSkinLutBin + 20);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    fprintf(stderr,
            "fused_pass: skin LUT %ux%u cr[%.4f,%.4f] cb[%.4f,%.4f]\n",
            (unsigned)n0, (unsigned)n0, skinUV_[0], skinUV_[1], skinUV_[2],
            skinUV_[3]);
}

bool FusedPass::ensureGradeLutProgram() {
    if (gradeLutProg_) return true;
    std::string src = FS_GRADE_LUT;
    if (analyticPq_) {
        const size_t nl = src.find('\n');   // keep #version first
        src.insert(nl + 1, "#define ANALYTIC_PQ 1\n");
    }
    gradeLutProg_ = glCreateProgram();
    glAttachShader(gradeLutProg_, compile(GL_VERTEX_SHADER, VS_LUT));
    glAttachShader(gradeLutProg_, compile(GL_FRAGMENT_SHADER, src.c_str()));
    glLinkProgram(gradeLutProg_);
    GLint ok = 0;
    glGetProgramiv(gradeLutProg_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(gradeLutProg_, sizeof log, nullptr, log);
        fprintf(stderr, "fused_pass: grade LUT link: %s\n", log);
        glDeleteProgram(gradeLutProg_);
        gradeLutProg_ = 0;
        return false;
    }
    glUseProgram(gradeLutProg_);
    glUniform1i(glGetUniformLocation(gradeLutProg_, "uSkinLut"), 11);
    glUniform1i(glGetUniformLocation(gradeLutProg_, "uPQLut"), 2);
    glUniform1i(glGetUniformLocation(gradeLutProg_, "uPQEncT"), 3);
    return true;
}

void FusedPass::destroyGradeLutN() {
    if (gradeLutTex_) glDeleteTextures(1, &gradeLutTex_);
    if (gradeLutFbo_) glDeleteFramebuffers(1, &gradeLutFbo_);
    gradeLutTex_ = gradeLutFbo_ = 0;
    gradeLutN_ = gradeLutG_ = gradeLutSize_ = 0;
    gradeLutDirty_ = true;
}

bool FusedPass::createGradeLutN(int n) {
    destroyGradeLutN();
    if (n < 16 || n > 128) return false;
    GLint savedFbo = 0, savedTex = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &savedFbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &savedTex);
    gradeLutN_ = n;
    gradeLutG_ = (int)std::ceil(std::sqrt((double)n));
    gradeLutSize_ = gradeLutG_ * n;
    for (int attempt = 0; attempt < 2; attempt++) {
        const GLenum fmt = attempt == 0 ? GL_RGBA16F : GL_RGBA32F;
        glGenTextures(1, &gradeLutTex_);
        glBindTexture(GL_TEXTURE_2D, gradeLutTex_);
        glTexImage2D(GL_TEXTURE_2D, 0, fmt, gradeLutSize_, gradeLutSize_, 0,
                     GL_RGBA, attempt == 0 ? GL_HALF_FLOAT : GL_FLOAT, nullptr);
        const GLint filter = fmt == GL_RGBA16F ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &gradeLutFbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, gradeLutFbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, gradeLutTex_, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
            GL_FRAMEBUFFER_COMPLETE) {
            glBindFramebuffer(GL_FRAMEBUFFER, savedFbo);
            glBindTexture(GL_TEXTURE_2D, savedTex);
            gradeLutFormat_ = fmt;
            gradeLutDirty_ = true;
            fprintf(stderr, "fused_pass: grade LUT %d^3 (atlas %dx%d, %s)\n",
                    gradeLutN_, gradeLutSize_, gradeLutSize_,
                    fmt == GL_RGBA16F ? "RGBA16F" : "RGBA32F");
            return true;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, savedFbo);
        glBindTexture(GL_TEXTURE_2D, savedTex);
        if (gradeLutFbo_) glDeleteFramebuffers(1, &gradeLutFbo_);
        if (gradeLutTex_) glDeleteTextures(1, &gradeLutTex_);
        gradeLutFbo_ = gradeLutTex_ = 0;
    }
    destroyGradeLutN();
    return false;
}

void FusedPass::setGradeLutN(int n) {
    wantGradeLutN_ = (n >= 16 && n <= 128) ? n : 0;
    if (wantGradeLutN_ == 0) {
        destroyGradeLutN();
        fprintf(stderr, "fused_pass: grade LUT off (exact chain)\n");
        return;
    }
    if (gradeLutTex_ && gradeLutN_ != wantGradeLutN_) destroyGradeLutN();
    gradeLutDirty_ = true;
    fprintf(stderr, "fused_pass: grade LUT set to %d^3\n", wantGradeLutN_);
}

bool FusedPass::prepareGradeLut() {
    if (wantGradeLutN_ <= 0) return true;
    if ((!gradeLutTex_ || gradeLutN_ != wantGradeLutN_) &&
        !createGradeLutN(wantGradeLutN_)) return false;
    if (!ensureGradeLutProgram()) return false;
    if (gradeLutDirty_) {
        buildGradeLut();
        gradeLutDirty_ = false;
    }
    return true;
}

// Rebuild the grade LUT for the current chain parameters. Same discipline as
// buildDvLut: one fragment per cell, caller's framebuffer and viewport restored.
void FusedPass::buildGradeLut() {
    if (!gradeLutTex_ || !ensureGradeLutProgram()) return;
    GLint fbo = 0;
    GLint vp[4] = {0, 0, 1, 1};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_VIEWPORT, vp);
    glBindFramebuffer(GL_FRAMEBUFFER, gradeLutFbo_);
    glViewport(0, 0, gradeLutSize_, gradeLutSize_);
    glUseProgram(gradeLutProg_);
    auto u1 = [&](const char *n, float v) {
        GLint l = glGetUniformLocation(gradeLutProg_, n);
        if (l >= 0) glUniform1f(l, v);
    };
    u1("uMLOn", grade_.on);
    u1("uMLS", grade_.S);
    u1("uMLg", grade_.g);
    u1("uMLR", grade_.R);
    u1("uMLToe", grade_.toe);
    u1("uMLKnee", grade_.knee);
    u1("uMLGuard", grade_.guard);
    u1("uMLHiKnee", grade_.hiKnee);
    u1("uMLHiDesat", grade_.hiDesat);
    u1("uMLBlackFloor", grade_.blackFloor);
    u1("uGamutOn", (float)tone_.gamutOn);
    u1("uGamutCap", tone_.gamutCap);
    u1("uGamutMap709", tone_.outGamut == 0 ? 1.0f : 0.0f);
    u1("uChromaOn", grade_.chromaOn);
    u1("uChromaNeutral", grade_.chromaNeutral);
    u1("uChromaFire", grade_.chromaFire);
    u1("uChromaKnee", grade_.chromaKnee);
    u1("uChromaSkin", grade_.chromaSkin);
    u1("uTasteOn", (grade_.tasteShadow != 0.0f || grade_.tastePunch != 0.0f)
                           ? 1.0f : 0.0f);
    u1("uTasteShadow", grade_.tasteShadow);
    u1("uTastePunch", grade_.tastePunch);
    {
        GLint l = glGetUniformLocation(gradeLutProg_, "uSkinUV");
        if (l >= 0) glUniform4fv(l, 1, skinUV_);
    }
    u1("uGradeLutN", (float)gradeLutN_);
    u1("uGradeLutG", (float)gradeLutG_);
    glActiveTexture(GL_TEXTURE11);
    glBindTexture(GL_TEXTURE_2D, skinLut_);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, texEotf_);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, texEnc_);
    glDisable(GL_BLEND);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(vp[0], vp[1], vp[2], vp[3]);
}

void FusedPass::buildToneLut() {
    float table[8192];
    for (int i=0;i<8192;++i) {
        float m = pqToNits(float(i)/8191.0f)/tone_.sdrNits;
        m = hable_cpu(m*tone_.exposure)*hableInv_;
        if (tone_.dispBlack>0.0005f)
            m = std::clamp((m-tone_.dispBlack)/
                          std::max(1.0f-tone_.dispBlack,1e-4f),0.0f,1.0f);
        table[i]=m;
    }
    glActiveTexture(GL_TEXTURE12);
    glBindTexture(GL_TEXTURE_2D,toneLut_);
    glTexSubImage2D(GL_TEXTURE_2D,0,0,0,8192,1,GL_RED,GL_FLOAT,table);
    toneLutDirty_=false;
}

void FusedPass::draw(GLuint yTex, GLuint uvTex, GLuint elY, GLuint elUV) {
    // The LUT is only used when the RPU carries MMR segments; the exact path
    // stays for everything else. Allocate lazily (only the pass that draws a
    // DV frame pays for the atlas), then rebuild when the mapping changed.
    if (wantLutN_ > 0 && dv_.on > 0.5f && dv_.hasMmr &&
        (!lutOn_ || lutN_ != wantLutN_))
        createDvLutN(wantLutN_);
    bool useLut = lutOn_ && dv_.on > 0.5f && dv_.hasMmr;
    if (useLut) {
        unsigned long long h = 1469598103934665603ull;
        const unsigned char *pb = (const unsigned char *)&dv_;
        for (size_t i = 0; i < sizeof(FusedDv); i++) {
            h ^= pb[i];
            h *= 1099511628211ull;
        }
        if (h != lutHash_) {
            buildDvLut();
            lutHash_ = h;
        }
    }
    glUseProgram(prog_);
    if (useLut) {
        glActiveTexture(GL_TEXTURE9);
        glBindTexture(GL_TEXTURE_2D, lutTex_);
        glUniform1f(lLutOn_, 1.0f);
        glUniform1i(lLut_, 9);
        glUniform1f(lLutN_, (float)lutN_);
        glUniform1f(lLutG_, (float)lutG_);
        glUniform3fv(lLutLo_, 1, dv_.pivLo);
        glUniform3fv(lLutHi_, 1, dv_.pivHi);
        glUniform1f(lLutProbe_, lutProbe_);
    } else {
        glUniform1f(lLutOn_, 0.0f);
    }
    // GRADE LUT. Allocated on the first draw that asks for it (a pass that
    // never draws must not hold the atlas), rebuilt when any chain input
    // changed (a scene's AUTO reading, a dial, the gamut cap). The exact path
    // remains the reference and the probe's other operand.
    const bool gradeLutReady = prepareGradeLut();
    if (!gradeLutReady)
        fprintf(stderr, "fused_pass: grade LUT unavailable; using exact chain\n");
    const bool useGradeLut = gradeLutReady && gradeLutTex_ != 0;
    glUseProgram(prog_);
    if (useGradeLut) {
        glActiveTexture(GL_TEXTURE10);
        glBindTexture(GL_TEXTURE_2D, gradeLutTex_);
        glUniform1f(lGradeLutOn_, 1.0f);
        glUniform1f(lGradeLutN_, (float)gradeLutN_);
        glUniform1f(lGradeLutG_, (float)gradeLutG_);
        glUniform1f(lGradeLutProbe_, gradeLutProbe_);
        glUniform1f(lGradeLutLinear_, capture_ && gradeLutFormat_ == GL_RGBA16F ? 1.0f : 0.0f);
    } else {
        glUniform1f(lGradeLutOn_, 0.0f);
    }
    // Skin LUT for the chroma tuner (unit 11). Bound every draw: the texture
    // is program-independent state and the LUT builder may have rebound units.
    glActiveTexture(GL_TEXTURE11);
    glBindTexture(GL_TEXTURE_2D, skinLut_);
    if (toneLut_) {
        if (toneLutDirty_) buildToneLut();
        glActiveTexture(GL_TEXTURE12);
        glBindTexture(GL_TEXTURE_2D,toneLut_);
    }
    glUniform1f(lToneLutOn_,toneLut_ ? 1.0f : 0.0f);
    glUniform1f(lDitherOn_, ditherOn_ ? 1.0f : 0.0f);
    glUniform1f(lDitherClock_, (float)(++ditherFrame_ & 0xffffu));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, yTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, uvTex);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, texEotf_);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, texEnc_);
    glUniform2f(lSrc_, (float)w_, (float)h_);
    glUniform1f(lSrcRgb_, rgbOn_ ? 1.0f : 0.0f);
    glUniform1f(lSdrIn_, sdrOn_ ? 1.0f : 0.0f);
    glUniform1f(lInputBt709_, inputBt709_ ? 1.0f : 0.0f);
    glUniform1i(lChroma420_, chroma420_);
    glUniform1i(lChroma444_, chroma444_);
    glUniform1i(lFlipY_, flipY_);
    // Fused NLS: this instance is the warp. Uploading here (not in a setter)
    // keeps one source of truth with the other draw-time state.
    glUniform1i(lNlsMap_, nls_.on ? 1 : 0);
    if (nls_.on) {
        glUniform4f(lNlsActive_, nls_.active[0], nls_.active[1], nls_.active[2],
                    nls_.active[3]);
        glUniform4f(lNlsOut_, nls_.out[0], nls_.out[1], nls_.out[2],
                    nls_.out[3]);
        glUniform2f(lNlsRatio_, nls_.ratio[0], nls_.ratio[1]);
        glUniform2f(lNlsCrop_, nls_.crop[0], nls_.crop[1]);
        glUniform1f(lNlsStrength_, nls_.strength);
        glUniform1f(lNlsCenter_, nls_.center);
        glUniform1f(lNlsCurve_, nls_.curve);
    }
    if (dv_.on > 0.5f) {
        glActiveTexture(GL_TEXTURE5);
        glBindTexture(GL_TEXTURE_2D, elY);
        glActiveTexture(GL_TEXTURE6);
        glBindTexture(GL_TEXTURE_2D, elUV);
        glActiveTexture(GL_TEXTURE7);
        glBindTexture(GL_TEXTURE_2D, texMmr_);
        glUniform2f(lElScale_, w_ > 0 ? (float)elW_ / w_ : 1.0f,
                    h_ > 0 ? (float)elH_ / h_ : 1.0f);
        glUniform1i(lElFloat_, elFloat_);
        if (resProbe_ <= 0.0f && lResProbe_ >= 0) {
            const char *e = getenv("ZION_RESPROBE");
            resProbe_ = (e && e[0] != '0') ? (float)atoi(e) : -1.0f;
        }
        if (resProbe_ > 0.0f && lResProbe_ >= 0)
            glUniform1f(lResProbe_, resProbe_);
    }
    // Post-field: the half-res deband average + MC lift (unit 8), applied at
    // the end of the shader. Uploaded at draw time like the rest of the
    // per-frame state; grain is independent of the texture.
    if (lFieldOn_ >= 0) {
        glUniform1f(lFieldOn_, fieldTex_ ? 1.0f : 0.0f);
        glUniform1f(lFieldThr_, fieldThr_);
        glUniform1f(lFieldGrain_, grain_);
        glUniform1f(lFieldClock_, clock_);
        if (fieldTex_) {
            glActiveTexture(GL_TEXTURE8);
            glBindTexture(GL_TEXTURE_2D, fieldTex_);
        }
    }

    const GLint p = glGetAttribLocation(prog_, "pos");
    const GLint u = glGetAttribLocation(prog_, "uv");
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glEnableVertexAttribArray(p);
    glEnableVertexAttribArray(u);
    glVertexAttribPointer(p, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
    glVertexAttribPointer(u, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

}  // namespace uq
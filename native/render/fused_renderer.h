// FusedRenderer — the shared renderer used by BOTH backends.
//
// Ownership boundary: the backend/shell owns the DRM/EGL/SDL context (one
// process, one DRM fd); the renderer owns GL programs, textures and the
// passes. It is fed either
//   - YUV planes from V4L2 capture (VP), unpacked per InputDesc, or
//   - an RGB F16 texture in the SOURCE domain (player: libmpv render-API
//     output with a source-domain target — verified PQ passthrough), or
//   - an 8-bit SDR frame, which bypasses the tone map.
// and produces the final panel picture through: fused colour chain
// (selection-7 pre-curve -> 2020->709 -> grade -> headroom -> gamut),
// deband + micro-contrast, NLS, present.
//
// Implementation staging (each step verified on the board before commit):
//   1. input stage: plane textures + unpack program (YuvInput)
//   2. fused pass: shader + PQ LUTs + tone uniforms
//   3. post chain: deband / cheap MC / full MC, NLS pass
//   4. present + stats
#pragma once

#include <GLES3/gl3.h>

#include "grade_controller.h"
#include "nls_geometry.h"
#include "render_types.h"

namespace uq {

struct ToneSettings {
    float sdrNits = 120.0f;
    float exposure = 1.5874f;
    float ceilNits = 576.0f;     // 4.8 x sdrNits when the source sends no CLL
    float gamutCap = 0.5f;
    float hiDesat = 0.39f;
    float blackFloor = 0.15f;    // I_norm shadow-slope gate
    float refWhite = 203.0f;
    int curveOn = 1, gamutOn = 1, headroomOn = 1;
    int passthrough = 0;         // measurement stage
};

struct PostSettings {
    int debandOn = 1;
    float debandThreshold = 32.0f, debandRange = 12.0f, debandGrain = 0.0f;
    int debandStatic = 1;
    int mcOn = 1, mcCheap = 1;
    float mcStrength = 0.15f, mcZoneLo = 0.15f, mcRatioCap = 1.4f;
    int sourceHz = 50;           // selects the 50 Hz vs 24 Hz profile
};

struct RenderStats {
    long long frames = 0, gaps = 0;
    double fps = 0.0, gpuMs = 0.0;
    int gpuPct = 0;
    float S = 1.0f, G = 1.0f, R = 0.0f;      // controller output
    InputDesc input;
    float active[4] = {0, 0, 1, 1};
    float outRect[4] = {0, 0, 1, 1};
    float ratio[2] = {1, 1};
};

class FusedRenderer {
public:
    // The GL context must be current. panelW/H is the DRM output size.
    bool init(int panelW, int panelH, const InputDesc &input,
              const ToneSettings &tone, const PostSettings &post,
              const NlsSettings &nls);
    void shutdown();

    // Frame submission (one per presented frame).
    void submitYuv(GLuint captureR8, int stride);      // VP ingest
    void submitRgbF16(GLuint rgbTex, bool sdrEncoded); // player frame

    // Draw into the current framebuffer; the caller swaps/presents and owns
    // the pipeline timing. Updates stats each call.
    void render(double nowMs);

    void setTone(const ToneSettings &t);
    void setPost(const PostSettings &p);
    void setNls(const NlsSettings &n);
    void setInput(const InputDesc &in);
    void setActiveRect(const float active[4]);   // bar detector output
    void setSceneCut(bool cut);

    RenderStats &stats() { return stats_; }
    GradeController &grade() { return grade_; }

private:
    int panelW_ = 0, panelH_ = 0;
    int sdrW_ = 0, sdrH_ = 0;
    InputDesc input_;
    ToneSettings tone_;
    PostSettings post_;
    NlsSettings nls_;
    RenderStats stats_;
    GradeController grade_;
    bool rgbInput_ = false;
    bool sdrEncoded_ = false;
    GLuint rgbTex_ = 0;
};

}  // namespace uq
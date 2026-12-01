// Deband pass (MPC-BE Debanding.hlsl, "mild": Threshold 32, Range 12,
// Iterations 1, Grain 16), with the cheap micro-contrast optionally fused in.
// Operates on the ENCODED SDR offscreen, which is where Windows runs it.
#pragma once

#include <GLES3/gl3.h>

namespace uq {

struct DebandParams {
    float clock = 0.0f;       // 0 = static seed (50 Hz profile)
    float threshold = 32.0f;
    float range = 12.0f;
    float grain = 0.0f;
    int iterations = 1;
    // Local-average taps. The MPC-BE reference uses 4; at 4K that is 5 texture
    // fetches per output pixel and costs ~5 ms. 2 keeps the same estimator with
    // half the fetches (ZION_DEBAND_TAPS=2) — measure the pixel delta before
    // changing the default.
    float taps = 4.0f;
    float mcOn = 0.0f;        // cheap MC fused into this pass
    float mcStrength = 0.15f, mcZoneLo = 0.15f, mcRatioCap = 1.4f;
};

class DebandPass {
public:
    bool init(const char *fragSrc = nullptr);
    void shutdown();
    // sdrTex is the image-area encoded SDR; srcW/H set the texel step.
    // externalQuad: present through the caller's quad (e.g. the letterbox quad
    // when drawing straight to the screen); 0 = the internal full-screen quad.
    void draw(GLuint sdrTex, int srcW, int srcH, const DebandParams &p,
              GLuint externalQuad = 0);
    bool ready() const { return prog_ != 0; }

private:
    GLuint prog_ = 0, vbo_ = 0;
    GLint t_ = -1, texel_ = -1, clock_ = -1, thr_ = -1, range_ = -1;
    GLint grain_ = -1, iterations_ = -1, taps_ = -1, mcOn_ = -1, mcS_ = -1, mcZ_ = -1;
    GLint mcR_ = -1;
};

}  // namespace uq
// Full micro-contrast pass (ps_ml_shadow.hlsl SDR port) for the 24 Hz movie
// profile: 9-tap Gaussian luma blur, ICtCp round trip, ratio-form lift.
#pragma once

#include <GLES3/gl3.h>

namespace uq {

struct McParams {
    float strength = 0.15f;
    float zoneLo = 0.15f;
    float ratioCap = 1.4f;
};

class McPass {
public:
    bool init(const char *fragSrc = nullptr);
    void shutdown();
    // lutEotf/lutEnc are the PQ LUT textures (units 2/3).
    void draw(GLuint sdrTex, GLuint lutEotf, GLuint lutEnc, int w, int h,
              const McParams &p);
    bool ready() const { return prog_ != 0; }

private:
    GLuint prog_ = 0, vbo_ = 0;
    GLint t_ = -1, pq_ = -1, enc_ = -1, texel_ = -1;
    GLint strength_ = -1, zone_ = -1, ratio_ = -1;
};

}  // namespace uq
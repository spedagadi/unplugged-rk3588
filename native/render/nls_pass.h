// NLS post pass: maps the source active rect onto the panel output rect with
// the Windows warp (protected centre + quintic Hermite rim), one hardware
// bilinear sample. GL state lives here; the caller owns the target FBO,
// viewport and the frame timing.
#pragma once

#include <GLES3/gl3.h>

namespace uq {

struct NlsDrawParams {
    float active[4] = {0, 0, 1, 1};   // source active rect, bottom-up UV
    float out[4] = {0, 0, 1, 1};      // output rect, panel UV
    float ratio[2] = {1, 1};          // per-axis map ratio
    float strength = 1.0f;
    float center = 0.45f, curve = 1.2f;
    float crop[2] = {0, 0};
    // Edge inset so the deband's random taps do not drag the encoded bars
    // into the picture (computed by the caller from its SDR size).
    float insetX = 0.0f, insetY = 0.0f;
};

class NlsPass {
public:
    bool init(const char *fragSrc);
    void shutdown();
    void draw(GLuint srcTex, const NlsDrawParams &p);
    bool ready() const { return prog_ != 0; }

private:
    GLuint prog_ = 0, vbo_ = 0;
    GLint t_ = -1, active_ = -1, out_ = -1, ratio_ = -1, crop_ = -1;
    GLint strength_ = -1, center_ = -1, curve_ = -1;
};

}  // namespace uq
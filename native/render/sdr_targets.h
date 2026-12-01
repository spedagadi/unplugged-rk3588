// Image-area SDR offscreens used by the post chain:
//   A = fused output (and MC input), B = full-MC output, C = deband output.
// RGBA8 at the aspect-fit image size; the caller owns the viewports and the
// pass order. Recreated only when the size changes.
#pragma once

#include <GLES3/gl3.h>

namespace uq {

class SdrTargets {
public:
    void ensure(int w, int h);
    void shutdown();

    GLuint texA() const { return tex_[0]; }
    GLuint fboA() const { return fbo_[0]; }
    GLuint texB() const { return tex_[1]; }
    GLuint fboB() const { return fbo_[1]; }
    GLuint texC() const { return tex_[2]; }
    GLuint fboC() const { return fbo_[2]; }
    int width() const { return w_; }
    int height() const { return h_; }
    bool ready() const { return tex_[0] != 0; }

private:
    GLuint tex_[3] = {0, 0, 0};
    GLuint fbo_[3] = {0, 0, 0};
    int w_ = 0, h_ = 0;
};

}  // namespace uq
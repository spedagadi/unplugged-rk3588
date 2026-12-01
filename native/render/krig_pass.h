#pragma once

#include <GLES3/gl3.h>

namespace uq {

// Experimental float-plane 4:2:0 -> 4:4:4 reconstruction.
class KrigPass {
public:
    bool init(int width, int height, float chromaX = 0.0f, float chromaY = 0.5f);
    void shutdown();
    void draw(GLuint luma, GLuint chroma);
    GLuint texture() const { return tex_[2]; }

private:
    int w_ = 0, h_ = 0;
    GLuint prog_[3] = {}, tex_[3] = {}, fbo_[3] = {};
};

} // namespace uq

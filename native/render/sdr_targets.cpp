#include "sdr_targets.h"

#include <cstdio>

namespace uq {

void SdrTargets::ensure(int w, int h) {
    if (w < 16 || h < 16) return;
    if (w_ == w && h_ == h && tex_[0]) return;
    shutdown();
    w_ = w;
    h_ = h;
    for (int i = 0; i < 3; i++) {
        glGenTextures(1, &tex_[i]);
        glBindTexture(GL_TEXTURE_2D, tex_[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &fbo_[i]);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, tex_[i], 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            fprintf(stderr, "sdr_targets: FBO %d incomplete\n", i);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void SdrTargets::shutdown() {
    for (int i = 0; i < 3; i++) {
        if (fbo_[i]) glDeleteFramebuffers(1, &fbo_[i]);
        if (tex_[i]) glDeleteTextures(1, &tex_[i]);
        fbo_[i] = tex_[i] = 0;
    }
    w_ = h_ = 0;
}

}  // namespace uq
#include "krig_pass.h"
#include "krig_shader.h"

#include <cstdio>

namespace uq {
namespace {

GLuint program(const char *fragment) {
    const char *vertex =
        "#version 300 es\n"
        "void main(){ vec2 p=vec2(float((gl_VertexID<<1)&2),"
        "float(gl_VertexID&2)); gl_Position=vec4(p*2.0-1.0,0,1); }\n";
    GLuint shaders[2] = {};
    for (int i = 0; i < 2; ++i) {
        shaders[i] = glCreateShader(i == 0 ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);
        const char *parts[] = {"#version 300 es\n", fragment};
        if (i == 0) glShaderSource(shaders[i], 1, &vertex, nullptr);
        else glShaderSource(shaders[i], 2, parts, nullptr);
        glCompileShader(shaders[i]);
        GLint ok = 0;
        glGetShaderiv(shaders[i], GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[4096];
            glGetShaderInfoLog(shaders[i], sizeof log, nullptr, log);
            fprintf(stderr, "krig: shader compilation failed: %s\n", log);
            for (auto shader : shaders) if (shader) glDeleteShader(shader);
            return 0;
        }
    }
    GLuint p = glCreateProgram();
    for (auto shader : shaders) glAttachShader(p, shader);
    glLinkProgram(p);
    for (auto shader : shaders) glDeleteShader(shader);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetProgramInfoLog(p, sizeof log, nullptr, log);
        fprintf(stderr, "krig: program link failed: %s\n", log);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

void bind(GLuint prog, const char *name, int unit, GLuint texture) {
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, texture);
    glUniform1i(glGetUniformLocation(prog, name), unit);
}

} // namespace

bool KrigPass::init(int width, int height, float chromaX, float chromaY) {
    shutdown();
    if (width <= 0 || height <= 0 || (width & 1) || (height & 1) ||
        (chromaX != 0.0f && chromaX != 0.5f) ||
        (chromaY != 0.0f && chromaY != 0.5f && chromaY != 1.0f)) {
        fprintf(stderr, "krig: requires even 4:2:0 dimensions and supported chroma siting\n");
        return false;
    }
    w_ = width;
    h_ = height;
    const std::string reconstruct = krigReconstructSource();
    for (int i = 0; i < 3; ++i) {
        prog_[i] = program(i == 2 ? reconstruct.c_str() : kKrigGuide);
        if (!prog_[i]) { shutdown(); return false; }
        glUseProgram(prog_[i]);
        glUniform1f(glGetUniformLocation(prog_[i], "uChromaX"), chromaX);
        glUniform1f(glGetUniformLocation(prog_[i], "uChromaY"), chromaY);
        if (i < 2) glUniform1i(glGetUniformLocation(prog_[i], "uAxis"), 1-i);
        glGenTextures(1, &tex_[i]);
        glBindTexture(GL_TEXTURE_2D, tex_[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, i == 2 ? GL_RG16F : GL_RG32F,
                     i == 1 ? w_/2 : w_, i == 2 ? h_ : h_/2,
                     0, GL_RG, GL_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &fbo_[i]);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, tex_[i], 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            fprintf(stderr, "krig: incomplete framebuffer at pass %d\n", i);
            shutdown();
            return false;
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return true;
}

void KrigPass::draw(GLuint luma, GLuint chroma) {
    GLint fbo = 0, viewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
    glGetIntegerv(GL_VIEWPORT, viewport);
    const bool blend = glIsEnabled(GL_BLEND);
    glDisable(GL_BLEND);
    for (int i = 0; i < 3; ++i) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_[i]);
        glViewport(0, 0, i == 1 ? w_/2 : w_, i == 2 ? h_ : h_/2);
        glUseProgram(prog_[i]);
        if (i < 2) bind(prog_[i], "uInput", 0, i == 0 ? luma : tex_[0]);
        else {
            bind(prog_[i], "uY", 0, luma);
            bind(prog_[i], "uUV", 1, chroma);
            bind(prog_[i], "uGuide", 2, tex_[1]);
        }
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    if (blend) glEnable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
}

void KrigPass::shutdown() {
    for (int i = 0; i < 3; ++i) {
        if (prog_[i]) glDeleteProgram(prog_[i]);
        if (tex_[i]) glDeleteTextures(1, &tex_[i]);
        if (fbo_[i]) glDeleteFramebuffers(1, &fbo_[i]);
        prog_[i] = tex_[i] = fbo_[i] = 0;
    }
    w_ = h_ = 0;
}

} // namespace uq

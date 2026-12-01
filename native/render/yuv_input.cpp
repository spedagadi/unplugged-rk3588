#include "yuv_input.h"

#include <cstdio>

namespace uq {
namespace {

const char *kVs =
    "#version 300 es\n"
    "in vec2 pos; in vec2 uv; out vec2 v_uv;\n"
    "void main(){ v_uv = uv; gl_Position = vec4(pos,0.0,1.0); }\n";

// Packed 10-bit (NV20/NV15) -> planar, in 0..1 == 0..1023 code space.
const char *kUnpackFs =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform sampler2D uT; uniform int mode; uniform vec2 src;\n"
    "uniform float planeH; uniform int planeY;\n"
    "in vec2 v_uv; out vec4 frag;\n"
    "uint byteAt(sampler2D t, int x, int y){\n"
    "  return uint(round(texelFetch(t, ivec2(x,y), 0).x * 255.0));\n"
    "}\n"
    // One 10-bit sample from the ONLY two bytes it spans. A packed group of 4
    // samples occupies 5 bytes; sample r starts at byte r and needs bytes r and
    // r+1. The previous version fetched all 5 and built all 4 samples, then
    // selected one â€” 2.5x the fetches and 4x the bit work, for every pixel.
    // Bit-identical: same bytes, same shifts, expressed once.
    "uint sample10(sampler2D t, int idx, int y){\n"
    "  int g = idx >> 2; uint r = uint(idx & 3); int b = g * 5 + int(r);\n"
    "  uint lo = byteAt(t, b, y); uint hi = byteAt(t, b + 1, y);\n"
    "  uint sh = 2u * r;\n"
    "  return (lo >> sh) | ((hi & ((1u << (sh + 2u)) - 1u)) << (8u - sh));\n"
    "}\n"
    "void main(){\n"
    "  int x = int(v_uv.x * src.x);\n"
    "  int y = int(v_uv.y * src.y);\n"
    "  if (mode == 0) {\n"
    "    float Y = float(sample10(uT, x, y + planeY));\n"
    "    frag = vec4(Y / 1023.0, 0.0, 0.0, 1.0);\n"
    "  } else {\n"
    // One output row per CHROMA row: the caller sets the viewport (and src.y)
    // to the plane's real height, so the packed row is simply y + planeH.
    "    int c = x << 1;\n"
    "    int py = y + int(planeH);\n"
    "    float U = float(sample10(uT, c,   py));\n"
    "    float V = float(sample10(uT, c+1, py));\n"
    "    frag = vec4(U / 1023.0, V / 1023.0, 0.0, 1.0);\n"
    "  }\n"
    "}\n";

// 8-bit planes (NV16/NV12/NV24): one byte per sample, 0..1 already in code
// space. NV24's chroma plane is TWO bytes per pixel (full width, 4:4:4) and
// starts after the luma plane, so its row y lives at image row planeH + 2y.
const char *kUnpackFs8 =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform sampler2D uT; uniform int mode; uniform vec2 src;\n"
    "uniform float planeH; uniform int planeY; uniform int chroma444; uniform int capW;\n"
    "in vec2 v_uv; out vec4 frag;\n"
    "float at(int x, int y){\n"
    "  return texelFetch(uT, ivec2(x, y), 0).x;\n"
    "}\n"
    "void main(){\n"
    "  int x = int(v_uv.x * src.x);\n"
    "  int y = int(v_uv.y * src.y);\n"
    "  if (mode == 0) {\n"
    "    frag = vec4(at(x, y + planeY), 0.0, 0.0, 1.0);\n"
    "  } else if (chroma444 != 0) {\n"
    // 4:4:4 chroma is TWO bytes per pixel, so a chroma row is twice the image
    // width (the R8 image is imported at the luma pitch). A row therefore spans
    // TWO image rows: sample k lives at row (planeH + 2y + k/capW), column
    // k%capW. Reading it as one row ran off the right edge â€” the green half.
    "    int k = x * 2;\n"
    "    int r0 = int(planeH) + y * 2;\n"
    "    int ku = k % capW, ru = r0 + k / capW;\n"
    "    int kv = (k + 1) % capW, rv = r0 + (k + 1) / capW;\n"
    "    frag = vec4(at(ku, ru), at(kv, rv), 0.0, 1.0);\n"
    "  } else {\n"
    // Interleaved U,V: 4:2:2/4:2:0 have one pair per two pixels, one image row per
    // chroma row (py = planeH + y). 4:4:4 is handled above.
    "    int py = int(planeH) + y;\n"
    "    frag = vec4(at(x * 2, py), at(x * 2 + 1, py), 0.0, 1.0);\n"
    "  }\n"
    "}\n";

GLuint compile(GLenum type, const char *src) {
    GLuint id = glCreateShader(type);
    glShaderSource(id, 1, &src, nullptr);
    glCompileShader(id);
    GLint ok = 0;
    glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(id, sizeof log, nullptr, log);
        fprintf(stderr, "yuv_input shader: %s\n", log);
    }
    return id;
}

void make_plane(GLuint *tex, GLuint *fbo, GLenum ifmt, GLenum fmt, int w,
                int h) {
    glGenTextures(1, tex);
    glBindTexture(GL_TEXTURE_2D, *tex);
    glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, fmt, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           *tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        fprintf(stderr, "yuv_input: plane FBO incomplete\n");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

}  // namespace

bool YuvInput::init(int width, int height) {
    w_ = width;
    h_ = height;
    const int ch = chroma420_ ? h_ / 2 : h_;   // chroma rows, as stored
    const int cw = chroma444_ ? w_ : w_ / 2;   // chroma columns (4:4:4 is full)
    make_plane(&texY_, &fboY_, GL_R16F, GL_RED, w_, h_);
    make_plane(&texUV_, &fboUV_, GL_RG16F, GL_RG, cw, ch);

    prog_ = glCreateProgram();
    glAttachShader(prog_, compile(GL_VERTEX_SHADER, kVs));
    glAttachShader(prog_, compile(GL_FRAGMENT_SHADER,
                                  eightBit_ ? kUnpackFs8 : kUnpackFs));
    glLinkProgram(prog_);
    GLint ok = 0;
    glGetProgramiv(prog_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(prog_, sizeof log, nullptr, log);
        fprintf(stderr, "yuv_input link: %s\n", log);
        return false;
    }
    locMode_ = glGetUniformLocation(prog_, "mode");
    locTex_ = glGetUniformLocation(prog_, "uT");
    locSrc_ = glGetUniformLocation(prog_, "src");
    locPlaneH_ = glGetUniformLocation(prog_, "planeH");
    locPlaneY_ = glGetUniformLocation(prog_, "planeY");

    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    const float quad[] = {-1, -1, 0, 1, 1, -1, 1, 1, 1, 1, 1, 0,
                          -1, -1, 0, 1, 1, 1,  1, 0, -1, 1, 0, 0};
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);

    glUseProgram(prog_);
    glUniform1f(locPlaneH_, (float)h_);
    glUniform1i(glGetUniformLocation(prog_, "capW"), w_);
    return true;
}

void YuvInput::unpack(GLuint captureR8, int captureW,
                      int chromaRow, int lumaRow) {
    if (captureW <= 0) captureW = w_;
    glUseProgram(prog_);
    glUniform1f(locPlaneH_, (float)(chromaRow < 0 ? h_ : chromaRow));
    glUniform1i(locPlaneY_, lumaRow);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, captureR8);
    glUniform1i(locTex_, 0);

    const GLint p = glGetAttribLocation(prog_, "pos");
    const GLint u = glGetAttribLocation(prog_, "uv");
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glEnableVertexAttribArray(p);
    glEnableVertexAttribArray(u);
    glVertexAttribPointer(p, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
    glVertexAttribPointer(u, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);

    glBindFramebuffer(GL_FRAMEBUFFER, fboY_);
    glViewport(0, 0, w_, h_);
    glUniform1i(locMode_, 0);
    glUniform2f(locSrc_, (float)w_, (float)h_);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    glBindFramebuffer(GL_FRAMEBUFFER, fboUV_);
    {
        const int ch = chroma420_ ? h_ / 2 : h_;
        const int cw = chroma444_ ? w_ : w_ / 2;
        glViewport(0, 0, cw, ch);
        glUniform1i(locMode_, 1);
        glUniform2f(locSrc_, (float)cw, (float)ch);
        glUniform1i(glGetUniformLocation(prog_, "chroma444"), chroma444_ ? 1 : 0);
        glUniform1i(glGetUniformLocation(prog_, "capW"), captureW);
    }
    glDrawArrays(GL_TRIANGLES, 0, 6);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void YuvInput::shutdown() {
    if (prog_) glDeleteProgram(prog_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (fboY_) glDeleteFramebuffers(1, &fboY_);
    if (fboUV_) glDeleteFramebuffers(1, &fboUV_);
    if (texY_) glDeleteTextures(1, &texY_);
    if (texUV_) glDeleteTextures(1, &texUV_);
    prog_ = texY_ = fboY_ = texUV_ = fboUV_ = vbo_ = 0;
}

}  // namespace uq

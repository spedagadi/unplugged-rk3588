#include "sub_lift.h"

#include <cstdio>

namespace uq {
namespace {

const char *kVs =
    "#version 300 es\n"
    "in vec2 pos; in vec2 uv; out vec2 v_uv;\n"
    "void main(){ v_uv = uv; gl_Position = vec4(pos,0.0,1.0); }\n";

// One pass: the quad covers the patch on the panel, and each fragment samples
// the bar band of the source. Alpha is the pixel's own brightness, so the
// black bar keys out and any subtitle colour (white, yellow, cyan, PGS
// bitmaps) comes through with its anti-aliasing intact.
const char *kFs =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D uTex;\n"
    "uniform vec4 uBand;\n"       // u0, v0, u1, v1 (bottom-up UV) of the band
    "uniform float uLo, uHi;\n"
    "in vec2 v_uv; out vec4 frag;\n"
    "void main(){\n"
    "  vec2 uv = mix(uBand.xy, uBand.zw, v_uv);\n"
    "  vec3 c = texture(uTex, uv).rgb;\n"
    "  float a = smoothstep(uLo, uHi, max(max(c.r, c.g), c.b));\n"
    "  frag = vec4(c * a, a);\n"    // premultiplied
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
        fprintf(stderr, "sub_lift shader: %s\n", log);
    }
    return id;
}

}  // namespace

bool SubLift::init() {
    if (prog_) return true;
    prog_ = glCreateProgram();
    glAttachShader(prog_, compile(GL_VERTEX_SHADER, kVs));
    glAttachShader(prog_, compile(GL_FRAGMENT_SHADER, kFs));
    glLinkProgram(prog_);
    GLint ok = 0;
    glGetProgramiv(prog_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(prog_, sizeof log, nullptr, log);
        fprintf(stderr, "sub_lift link: %s\n", log);
        glDeleteProgram(prog_);
        prog_ = 0;
        return false;
    }
    locTex_ = glGetUniformLocation(prog_, "uTex");
    locBand_ = glGetUniformLocation(prog_, "uBand");
    locLo_ = glGetUniformLocation(prog_, "uLo");
    locHi_ = glGetUniformLocation(prog_, "uHi");
    glGenBuffers(1, &vbo_);
    return true;
}

void SubLift::draw(GLuint srcTex, float bandTopV, int srcW, int srcH, int outW,
                   int outH, float lo, float hi, float margin,
                   bool bandAtTop) {
    if (!prog_ || !srcTex || srcW <= 0 || srcH <= 0 || outW <= 0 || outH <= 0)
        return;
    if (bandTopV <= 0.0f) return;

    // Patch size: the bar band is as wide as the source frame, and keeping the
    // SAME horizontal scale as the source means the glyphs come out the size
    // they had before NLS stretched anything.
    const float scale = (float)outW / (float)srcW;
    const float patchH = bandTopV * (float)srcH * scale;
    if (patchH < 2.0f) return;

    const float halfW = (float)outW * 0.5f;
    const float x0 = -halfW * 2.0f / (float)outW;     // -1
    const float x1 = +halfW * 2.0f / (float)outW;     // +1
    const float yBottom = -1.0f + 2.0f * (margin * (float)outH) / (float)outH;
    const float yTop = yBottom + 2.0f * patchH / (float)outH;
    const float q[] = {x0, yBottom, 0, 0, x1, yBottom, 1, 0, x1, yTop, 1, 1,
                       x0, yBottom, 0, 0, x1, yTop, 1, 1, x0, yTop, 0, 1};

    glUseProgram(prog_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, srcTex);
    glUniform1i(locTex_, 0);
    // The band: full width, the bar at the bottom of the picture. Which end of
    // the texture that is depends on how the frame was stored — a top-down
    // texture keeps the bottom bar at v in [1-bandTopV, 1].
    if (bandAtTop)
        glUniform4f(locBand_, 0.0f, 1.0f - bandTopV, 1.0f, 1.0f);
    else
        glUniform4f(locBand_, 0.0f, 0.0f, 1.0f, bandTopV);
    glUniform1f(locLo_, lo);
    glUniform1f(locHi_, hi);

    const GLint p = glGetAttribLocation(prog_, "pos");
    const GLint u = glGetAttribLocation(prog_, "uv");
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof q, q, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(p);
    glEnableVertexAttribArray(u);
    glVertexAttribPointer(p, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
    glVertexAttribPointer(u, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDisable(GL_BLEND);
}

void SubLift::shutdown() {
    if (prog_) glDeleteProgram(prog_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    prog_ = 0;
    vbo_ = 0;
}

}  // namespace uq
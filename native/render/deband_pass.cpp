#include "deband_pass.h"

#include <cstdio>
#include <algorithm>

namespace uq {
namespace {

const char *kVs =
    "#version 300 es\n"
    "in vec2 pos; in vec2 uv; out vec2 v_uv;\n"
    "void main(){ v_uv = uv; gl_Position = vec4(pos,0.0,1.0); }\n";

// MPC-BE Debanding.hlsl (GPL-3.0), mild tuning. The offscreen FBO is
// bottom-up, so v is flipped.
const char *kFs =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D uSdr; uniform vec2 uTexel;\n"
    "uniform float uClock, uThreshold, uRange, uGrain, uTaps;\n"
    "uniform int uIterations;\n"
    "uniform float MCOn, MCStrength, MCZoneLo, MCRatioCap;\n"
    "in vec2 v_uv; out vec4 frag;\n"
    "const vec3 luma_w = vec3(0.2126, 0.7152, 0.0722);\n"
    "float gluma(vec2 uv){ return dot(texture(uSdr, uv).rgb, luma_w); }\n"
    "float permute(float x){ return mod((34.0*x+1.0)*x, 289.0); }\n"
    "float rnd(float x){ return fract(x*0.024390243); }\n"
    "vec3 average(vec2 pos, float range, inout float h){\n"
    "  float dist = rnd(h)*range; h = permute(h);\n"
    "  float dir = rnd(h)*6.2831853; h = permute(h);\n"
    "  vec2 pt = dist*uTexel;\n"
    "  vec2 o = vec2(cos(dir), sin(dir));\n"
    "  vec3 r0 = texture(uSdr, pos + pt*vec2( o.x,  o.y)).rgb;\n"
    "  vec3 r1 = texture(uSdr, pos + pt*vec2(-o.y,  o.x)).rgb;\n"
    "  if (uTaps < 3.0) return (r0 + r1) * 0.5;\n"
    "  vec3 r2 = texture(uSdr, pos + pt*vec2(-o.x, -o.y)).rgb;\n"
    "  vec3 r3 = texture(uSdr, pos + pt*vec2( o.y, -o.x)).rgb;\n"
    "  return (r0+r1+r2+r3)*0.25;\n"
    "}\n"
    "void main(){\n"
    "  vec2 uv = vec2(v_uv.x, 1.0 - v_uv.y);\n"
    "  vec3 m = vec3(uv, uClock*0.0002) + 1.0;\n"
    "  float h = permute(permute(permute(m.x)+m.y)+m.z);\n"
    "  vec3 col = texture(uSdr, uv).rgb;\n"
    "  if (MCOn > 0.5) {\n"
    "    float lm = dot(col, luma_w);\n"
    "    vec2 dx = vec2(uTexel.x, 0.0)*1.18261, dy = vec2(0.0, uTexel.y)*1.18261;\n"
    "    float bl = 0.252*gluma(uv)\n"
    "            + 0.187*(gluma(uv + dx) + gluma(uv - dx)\n"
    "                   + gluma(uv + dy) + gluma(uv - dy));\n"
    "    float logr = clamp(log(lm/max(bl, 1e-5)), -1.0, 1.0);\n"
    "    float zone = smoothstep(MCZoneLo, MCZoneLo + 0.15, lm);\n"
    "    float lift = min(exp(MCStrength*zone*logr), 1.0 + MCRatioCap*MCStrength);\n"
    "    col = clamp(col*lift, 0.0, 1.0);\n"
    "  }\n"
    "  for (int i = 1; i <= 4; ++i) {\n"
    "    if (i > uIterations) break;\n"
    "    vec3 avg = average(uv, uRange*float(i), h);\n"
    "    vec3 diff = abs(col - avg);\n"
    "    col = mix(avg, col, step(vec3(uThreshold*0.00006103515625/float(i)), diff));\n"
    "  }\n"
    "  if (uGrain > 0.0) {\n"
    "    vec3 n;\n"
    "    n.x = rnd(h); h = permute(h);\n"
    "    n.y = rnd(h); h = permute(h);\n"
    "    n.z = rnd(h); h = permute(h);\n"
    "    col += (uGrain*0.000122070313)*(n-0.5);\n"
    "  }\n"
    "  frag = vec4(col, 1.0);\n"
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
        fprintf(stderr, "deband_pass shader: %s\n", log);
    }
    return id;
}

}  // namespace

bool DebandPass::init(const char *fragSrc) {
    prog_ = glCreateProgram();
    glAttachShader(prog_, compile(GL_VERTEX_SHADER, kVs));
    glAttachShader(prog_, compile(GL_FRAGMENT_SHADER, fragSrc ? fragSrc : kFs));
    glLinkProgram(prog_);
    GLint ok = 0;
    glGetProgramiv(prog_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(prog_, sizeof log, nullptr, log);
        fprintf(stderr, "deband_pass link: %s\n", log);
        return false;
    }
    t_ = glGetUniformLocation(prog_, "uSdr");
    texel_ = glGetUniformLocation(prog_, "uTexel");
    clock_ = glGetUniformLocation(prog_, "uClock");
    thr_ = glGetUniformLocation(prog_, "uThreshold");
    range_ = glGetUniformLocation(prog_, "uRange");
    grain_ = glGetUniformLocation(prog_, "uGrain");
    iterations_ = glGetUniformLocation(prog_, "uIterations");
    taps_ = glGetUniformLocation(prog_, "uTaps");
    mcOn_ = glGetUniformLocation(prog_, "MCOn");
    mcS_ = glGetUniformLocation(prog_, "MCStrength");
    mcZ_ = glGetUniformLocation(prog_, "MCZoneLo");
    mcR_ = glGetUniformLocation(prog_, "MCRatioCap");
    glUseProgram(prog_);
    glUniform1i(t_, 0);
    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    const float quad[] = {-1, -1, 0, 1, 1, -1, 1, 1, 1, 1, 1, 0,
                          -1, -1, 0, 1, 1, 1,  1, 0, -1, 1, 0, 0};
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    return true;
}

void DebandPass::shutdown() {
    if (prog_) glDeleteProgram(prog_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    prog_ = vbo_ = 0;
}

void DebandPass::draw(GLuint sdrTex, int srcW, int srcH,
                      const DebandParams &p, GLuint externalQuad) {
    glUseProgram(prog_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sdrTex);
    glUniform2f(texel_, 1.0f / (float)srcW, 1.0f / (float)srcH);
    glUniform1f(clock_, p.clock);
    glUniform1f(thr_, p.threshold);
    glUniform1f(range_, p.range);
    glUniform1f(grain_, p.grain);
    glUniform1i(iterations_, std::clamp(p.iterations, 1, 4));
    glUniform1f(taps_, p.taps);
    glUniform1f(mcOn_, p.mcOn);
    glUniform1f(mcS_, p.mcStrength);
    glUniform1f(mcZ_, p.mcZoneLo);
    glUniform1f(mcR_, p.mcRatioCap);
    const GLint dp = glGetAttribLocation(prog_, "pos");
    const GLint du = glGetAttribLocation(prog_, "uv");
    glBindBuffer(GL_ARRAY_BUFFER, externalQuad ? externalQuad : vbo_);
    glEnableVertexAttribArray(dp);
    glEnableVertexAttribArray(du);
    glVertexAttribPointer(dp, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
    glVertexAttribPointer(du, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

}  // namespace uq
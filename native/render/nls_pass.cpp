#include "nls_pass.h"

#include <cstdio>

namespace uq {
namespace {

const char *kVs =
    "#version 300 es\n"
    "in vec2 pos; in vec2 uv; out vec2 v_uv;\n"
    "void main(){ v_uv = uv; gl_Position = vec4(pos,0.0,1.0); }\n";

// Windows NlsShader.h map_radius, verbatim: identity inside the protected
// centre, then a quintic Hermite rim back to 1 at the edge.
const char *kFs =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D uT;\n"
    "uniform vec4 uNlsActive, uNlsOut;\n"
    "uniform vec2 uNlsRatio, uNlsCrop;\n"
    "uniform float uNlsStrength, uNlsCenter, uNlsCurve;\n"
    "in vec2 v_uv; out vec4 frag;\n"
    "float nlsRadius(float r, float ratio0){\n"
    "  float ratio = mix(1.0, ratio0, clamp(uNlsStrength, 0.0, 1.0));\n"
    "  if (abs(ratio-1.0) <= 0.001) return r;\n"
    "  if (uNlsCenter <= 0.0001) {\n"
    "    float cv = (ratio > 1.0) ? min(uNlsCurve, ratio/max(ratio-1.0,0.001)) : uNlsCurve;\n"
    "    return ratio*r - (ratio-1.0)*pow(r, cv);\n"
    "  }\n"
    "  float cmax = (ratio > 1.0) ? max(0.0, min(0.94, 2.0/ratio - 1.0)) : 0.94;\n"
    "  float c = min(max(uNlsCenter, 0.0), cmax);\n"
    "  if (r <= c) return r*ratio;\n"
    "  float span = max(1.0-c, 0.02);\n"
    "  float t = clamp((r-c)/span, 0.0, 1.0);\n"
    "  float t2=t*t, t3=t2*t, t4=t3*t, t5=t4*t;\n"
    "  float h00=1.0-10.0*t3+15.0*t4-6.0*t5;\n"
    "  float h10=t-6.0*t3+8.0*t4-3.0*t5;\n"
    "  float h01=10.0*t3-15.0*t4+6.0*t5;\n"
    "  float h11=-4.0*t3+7.0*t4-3.0*t5;\n"
    "  float startPosition=c*ratio, startSlope=ratio;\n"
    "  float edgeSlope=max(0.30, 1.0-(ratio-1.0)*uNlsCurve);\n"
    "  if (c > 0.45 || ratio > 1.5)\n"
    "    edgeSlope=min(edgeSlope, 2.0*((1.0-startPosition)/span));\n"
    "  return h00*startPosition + h10*span*startSlope + h01 + h11*span*edgeSlope;\n"
    "}\n"
    "float nlsAxis(float t, float ratio){\n"
    "  float c = t*2.0-1.0;\n"
    "  float m = nlsRadius(abs(c), ratio);\n"
    "  return (c<0.0 ? -m : m)*0.5 + 0.5;\n"
    "}\n"
    "void main(){\n"
    "  vec2 c = vec2(v_uv.x, 1.0 - v_uv.y);\n"
    "  c = vec2(0.5 + (c.x-0.5)*(1.0-clamp(uNlsCrop.x,0.0,1.0)),\n"
    "            0.5 + (c.y-0.5)*(1.0-clamp(uNlsCrop.y,0.0,1.0)));\n"
    "  if (c.x < uNlsOut.x || c.x > uNlsOut.z ||\n"
    "      c.y < uNlsOut.y || c.y > uNlsOut.w) {\n"
    "    frag = vec4(0.0, 0.0, 0.0, 1.0); return;\n"
    "  }\n"
    "  float tx = (c.x-uNlsOut.x)/max(uNlsOut.z-uNlsOut.x, 1e-4);\n"
    "  float ty = (c.y-uNlsOut.y)/max(uNlsOut.w-uNlsOut.y, 1e-4);\n"
    "  vec2 s = vec2(uNlsActive.x + (uNlsActive.z-uNlsActive.x)*nlsAxis(tx, uNlsRatio.x),\n"
    "                uNlsActive.y + (uNlsActive.w-uNlsActive.y)*nlsAxis(ty, uNlsRatio.y));\n"
    "  frag = vec4(texture(uT, s).rgb, 1.0);\n"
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
        fprintf(stderr, "nls_pass shader: %s\n", log);
    }
    return id;
}

}  // namespace

bool NlsPass::init(const char *fragSrc) {
    prog_ = glCreateProgram();
    glAttachShader(prog_, compile(GL_VERTEX_SHADER, kVs));
    glAttachShader(prog_, compile(GL_FRAGMENT_SHADER,
                                  fragSrc ? fragSrc : kFs));
    glLinkProgram(prog_);
    GLint ok = 0;
    glGetProgramiv(prog_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(prog_, sizeof log, nullptr, log);
        fprintf(stderr, "nls_pass link: %s\n", log);
        return false;
    }
    t_ = glGetUniformLocation(prog_, "uT");
    active_ = glGetUniformLocation(prog_, "uNlsActive");
    out_ = glGetUniformLocation(prog_, "uNlsOut");
    ratio_ = glGetUniformLocation(prog_, "uNlsRatio");
    crop_ = glGetUniformLocation(prog_, "uNlsCrop");
    strength_ = glGetUniformLocation(prog_, "uNlsStrength");
    center_ = glGetUniformLocation(prog_, "uNlsCenter");
    curve_ = glGetUniformLocation(prog_, "uNlsCurve");

    glUseProgram(prog_);
    glUniform1i(t_, 0);

    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    const float quad[] = {-1, -1, 0, 1, 1, -1, 1, 1, 1, 1, 1, 0,
                          -1, -1, 0, 1, 1, 1,  1, 0, -1, 1, 0, 0};
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    return true;
}

void NlsPass::shutdown() {
    if (prog_) glDeleteProgram(prog_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    prog_ = vbo_ = 0;
}

void NlsPass::draw(GLuint srcTex, const NlsDrawParams &p) {
    glUseProgram(prog_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, srcTex);

    float aL = p.active[0], aR = p.active[2];
    float aB = p.active[1], aT = p.active[3];
    if (aL > 0.001f) aL += p.insetX;
    if (aR < 0.999f) aR -= p.insetX;
    if (aB > 0.001f) aB += p.insetY;
    if (aT < 0.999f) aT -= p.insetY;
    if (aR - aL < 0.05f) { aL = p.active[0]; aR = p.active[2]; }
    if (aT - aB < 0.05f) { aB = p.active[1]; aT = p.active[3]; }

    glUniform4f(active_, aL, aB, aR, aT);
    glUniform4f(out_, p.out[0], p.out[1], p.out[2], p.out[3]);
    glUniform2f(ratio_, p.ratio[0], p.ratio[1]);
    glUniform2f(crop_, p.crop[0], p.crop[1]);
    glUniform1f(strength_, p.strength);
    glUniform1f(center_, p.center);
    glUniform1f(curve_, p.curve);

    const GLint sp = glGetAttribLocation(prog_, "pos");
    const GLint su = glGetAttribLocation(prog_, "uv");
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glEnableVertexAttribArray(sp);
    glEnableVertexAttribArray(su);
    glVertexAttribPointer(sp, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
    glVertexAttribPointer(su, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

}  // namespace uq
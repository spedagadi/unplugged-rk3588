#include "mc_pass.h"

#include <cstdio>

namespace uq {
namespace {

const char *kVs =
    "#version 300 es\n"
    "in vec2 pos; in vec2 uv; out vec2 v_uv;\n"
    "void main(){ v_uv = uv; gl_Position = vec4(pos,0.0,1.0); }\n";

const char *kFs =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D uSdr, uPQLut, uPQEncT;\n"
    "uniform vec2 uTexel;\n"
    "uniform float MCStrength, MCZoneLo, MCRatioCap;\n"
    "in vec2 v_uv; out vec4 frag;\n"
    "const mat3 RGB2LMS = mat3(1688.0/4096.0, 683.0/4096.0, 99.0/4096.0,\n"
    "                          2146.0/4096.0, 2951.0/4096.0, 309.0/4096.0,\n"
    "                          262.0/4096.0, 462.0/4096.0, 3688.0/4096.0);\n"
    "const mat3 LMS2RGB = mat3(3.43661, -0.79133, -0.02595,\n"
    "                          -2.50645, 1.98360, -0.09891,\n"
    "                          0.06984, -0.19227, 1.12486);\n"
    "const mat3 PQLMS2ICTCP = mat3(2048.0/4096.0, 6610.0/4096.0, 17933.0/4096.0,\n"
    "                              2048.0/4096.0, -13613.0/4096.0, -17390.0/4096.0,\n"
    "                              0.0, 7003.0/4096.0, -543.0/4096.0);\n"
    "const mat3 ICTCP2PQLMS = mat3(1.0, 1.0, 1.0,\n"
    "                              0.008609037, -0.008609037, 0.560031336,\n"
    "                              0.111029625, -0.111029625, -0.320627175);\n"
    "float pq_enc(float nits){\n"
    "  float x = sqrt(clamp(nits/10000.0, 0.0, 1.0))*4095.0;\n"
    "  int i0 = int(floor(x)); int i1 = min(i0+1, 4095); float f = x - float(i0);\n"
    "  return mix(texelFetch(uPQEncT, ivec2(i0,0), 0).r,\n"
    "             texelFetch(uPQEncT, ivec2(i1,0), 0).r, f);\n"
    "}\n"
    "float pq_eotf(float n){\n"
    "  float x = clamp(n, 0.0, 1.0)*1023.0;\n"
    "  int i0 = int(floor(x)); int i1 = min(i0+1, 1023); float f = x - float(i0);\n"
    "  return mix(texelFetch(uPQLut, ivec2(i0,0), 0).r,\n"
    "             texelFetch(uPQLut, ivec2(i1,0), 0).r, f);\n"
    "}\n"
    "vec3 lin_to_ictcp(vec3 lin){\n"
    "  vec3 lms = RGB2LMS * lin;\n"
    "  return PQLMS2ICTCP * vec3(pq_enc(lms.r), pq_enc(lms.g), pq_enc(lms.b));\n"
    "}\n"
    "vec3 ictcp_to_lin(vec3 v){\n"
    "  vec3 q = ICTCP2PQLMS * v;\n"
    "  vec3 lms = vec3(pq_eotf(q.r)*10000.0, pq_eotf(q.g)*10000.0, pq_eotf(q.b)*10000.0);\n"
    "  return max(LMS2RGB * max(lms, 0.0), 0.0);\n"
    "}\n"
    "const vec3 luma_w = vec3(0.2126, 0.7152, 0.0722);\n"
    "float gluma(vec2 uv){ return dot(texture(uSdr, uv).rgb, luma_w); }\n"
    "float blur1(vec2 uv){\n"
    "  const float w0 = 0.40264, w1 = 0.29868, o1 = 1.18261;\n"
    "  vec2 dx = vec2(uTexel.x, 0.0), dy = vec2(0.0, uTexel.y);\n"
    "  return w0*w0*gluma(uv)\n"
    "    + w0*w1*(gluma(uv + o1*dy) + gluma(uv - o1*dy))\n"
    "    + w1*w0*(gluma(uv + o1*dx) + gluma(uv - o1*dx))\n"
    "    + w1*w1*(gluma(uv + o1*dx + o1*dy) + gluma(uv + o1*dx - o1*dy)\n"
    "            + gluma(uv - o1*dx + o1*dy) + gluma(uv - o1*dx - o1*dy));\n"
    "}\n"
    "void main(){\n"
    "  vec2 uv = vec2(v_uv.x, 1.0 - v_uv.y);\n"
    "  vec3 color = texture(uSdr, uv).rgb;\n"
    "  vec3 lin = pow(max(color, 0.0), vec3(2.2))*203.0;\n"
    "  vec3 ictcp = lin_to_ictcp(lin);\n"
    "  const float Ip = 0.5893;\n"
    "  float In = ictcp.x / Ip;\n"
    "  float lm = gluma(uv);\n"
    "  float b = blur1(uv);\n"
    "  float logr = clamp(log(lm/max(b, 1e-5)), -1.0, 1.0);\n"
    "  float zone = smoothstep(MCZoneLo, MCZoneLo + 0.15, In);\n"
    "  float lift = exp(MCStrength * zone * logr);\n"
    "  float Iout = min(In*lift, In*(1.0 + MCRatioCap*MCStrength));\n"
    "  float nOld = pq_eotf(In*Ip), nNew = pq_eotf(Iout*Ip);\n"
    "  float gLift = nNew / max(nOld, 1e-6);\n"
    "  vec3 rgb = ictcp_to_lin(ictcp) * gLift;\n"
    "  frag = vec4(pow(clamp(rgb/203.0, 0.0, 1.0), vec3(1.0/2.2)), 1.0);\n"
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
        fprintf(stderr, "mc_pass shader: %s\n", log);
    }
    return id;
}

}  // namespace

bool McPass::init(const char *fragSrc) {
    prog_ = glCreateProgram();
    glAttachShader(prog_, compile(GL_VERTEX_SHADER, kVs));
    glAttachShader(prog_, compile(GL_FRAGMENT_SHADER, fragSrc ? fragSrc : kFs));
    glLinkProgram(prog_);
    GLint ok = 0;
    glGetProgramiv(prog_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(prog_, sizeof log, nullptr, log);
        fprintf(stderr, "mc_pass link: %s\n", log);
        return false;
    }
    t_ = glGetUniformLocation(prog_, "uSdr");
    pq_ = glGetUniformLocation(prog_, "uPQLut");
    enc_ = glGetUniformLocation(prog_, "uPQEncT");
    texel_ = glGetUniformLocation(prog_, "uTexel");
    strength_ = glGetUniformLocation(prog_, "MCStrength");
    zone_ = glGetUniformLocation(prog_, "MCZoneLo");
    ratio_ = glGetUniformLocation(prog_, "MCRatioCap");
    glUseProgram(prog_);
    glUniform1i(t_, 0);
    glUniform1i(pq_, 2);
    glUniform1i(enc_, 3);
    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    const float quad[] = {-1, -1, 0, 1, 1, -1, 1, 1, 1, 1, 1, 0,
                          -1, -1, 0, 1, 1, 1,  1, 0, -1, 1, 0, 0};
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    return true;
}

void McPass::shutdown() {
    if (prog_) glDeleteProgram(prog_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    prog_ = vbo_ = 0;
}

void McPass::draw(GLuint sdrTex, GLuint lutEotf, GLuint lutEnc, int w, int h,
                  const McParams &p) {
    glUseProgram(prog_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, sdrTex);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, lutEotf);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, lutEnc);
    glUniform2f(texel_, 1.0f / (float)w, 1.0f / (float)h);
    glUniform1f(strength_, p.strength);
    glUniform1f(zone_, p.zoneLo);
    glUniform1f(ratio_, p.ratioCap);
    const GLint mp = glGetAttribLocation(prog_, "pos");
    const GLint mu = glGetAttribLocation(prog_, "uv");
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glEnableVertexAttribArray(mp);
    glEnableVertexAttribArray(mu);
    glVertexAttribPointer(mp, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
    glVertexAttribPointer(mu, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

}  // namespace uq
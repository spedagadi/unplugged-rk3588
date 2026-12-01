#include "post_field.h"

#include <algorithm>
#include <cstdio>
#include <string>

namespace uq {
namespace {

const char *kVs =
    "#version 300 es\n"
    "in vec2 pos; in vec2 uv; out vec2 v_uv;\n"
    "void main(){ v_uv = uv; gl_Position = vec4(pos,0.0,1.0); }\n";

// Uniforms first: the helpers below use them, and GLSL wants declarations
// before use.
const char *kProxyHead =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n";

const char *kProxyHeadUint = "uniform highp usampler2D uY;\n";
const char *kProxyHeadFloat = "uniform sampler2D uY;\n";

const char *kProxyUniforms =
    "uniform sampler2D uRgb; uniform int uRgbOn;\n"
    "uniform vec2 src;\n"
    "uniform int uFlipY, uSdrIn, uCurveOn, uMlOn;\n"
    "uniform float uSdrNits, uExposure, uHableInv, uMlG, uMlS, uMlR, uMlToe;\n"
    "uniform float uMlKnee, uMlGuard, uMlHi, uMlFloor;\n";

const char *kProxyCurve =
    "float proxyMap(float l){\n"
    "  if (uSdrIn != 0) return l;\n"
    "  float m = pq_eotf(l) * 10000.0 / max(uSdrNits,1.0);\n"
    "  if (uCurveOn != 0) m = hable(m*uExposure)*uHableInv;\n"
    "  m = clamp(m,0.0,1.0);\n"
    "  if (uMlOn != 0) {\n"
    "    const float Ip=0.5893;\n"
    "    float I=pq_enc(m*203.0);\n"
    "    float In=applyGradeCurve(I/Ip,uMlG);\n"
    "    float nOld=pq_eotf(I)*10000.0;\n"
    "    float nNew=pq_eotf(In*Ip)*10000.0;\n"
    "    m *= nNew/max(nOld,1e-6);\n"
    "  }\n"
    "  return pow(clamp(m,0.0,1.0),1.0/2.2);\n"
    "}\n";

// The 1-D tone map. These helpers are COPIES of the fused shader's
// (fused_shader.h) and must stay identical in behaviour: the proxy's luma has
// to live in the same domain as the fused pass's output luma, or the deband
// threshold and the MC zone mean something else. Verified against the real
// output by comparing the proxy's luma with the fused pass's luma on a frame.
const char *kProxyHelpers =
    "float pq_enc(float nits){\n"
    "  const float m1 = 0.1593017578125, m2 = 78.84375;\n"
    "  const float c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;\n"
    "  float y = clamp(nits / 10000.0, 0.0, 1.0);\n"
    "  float p = pow(y, m1);\n"
    "  return pow((c1 + c2 * p) / (1.0 + c3 * p), m2);\n"
    "}\n"
    "float pq_eotf(float n){\n"
    "  const float m1 = 0.1593017578125, m2 = 78.84375;\n"
    "  const float c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;\n"
    "  float p = pow(clamp(n, 0.0, 1.0), 1.0 / m2);\n"
    "  float num = max(p - c1, 0.0);\n"
    "  float den = max(c2 - c3 * p, 1e-6);\n"
    "  return pow(num / den, 1.0 / m1);\n"
    "}\n"
    "float smooths(float e0,float e1,float x){\n"
    "  float t = clamp((x-e0)/max(e1-e0,1e-6),0.0,1.0); return t*t*(3.0-2.0*t);\n"
    "}\n"
    "float hable(float x){\n"
    "  const float A=0.15,B=0.50,C=0.10,D=0.20,E=0.02,F=0.30;\n"
    "  return ((x*(A*x+C*B)+D*E)/(x*(A*x+B)+D*F))-E/F;\n"
    "}\n"
    // Verbatim from fused_shader.h applyGradeCurve (same uniforms, same order).
    "float applyGradeCurve(float x, float g){\n"
    "  if (uMlS < 0.999 && x > 0.0 && x < uMlKnee) {\n"
    "    float xs = uMlKnee * pow(x / uMlKnee, uMlS);\n"
    "    float w = (uMlFloor > 0.0) ? smoothstep(0.0, uMlFloor, x) : 1.0;\n"
    "    x = mix(x, xs, w);\n"
    "  }\n"
    "  if (uMlToe > 0.005 && x < uMlKnee && x > 0.0) {\n"
    "    float t = 1.0 - x / max(uMlKnee, 0.01);\n"
    "    x = clamp(x + uMlToe * x * t * t, 0.0, 1.0);\n"
    "  }\n"
    "  if (g != 1.0 && x > 0.001 && x < 0.999) {\n"
    "    float fade = smooths(0.08, 0.45, x);\n"
    "    float hi_g = smooths(uMlGuard, 0.98, x);\n"
    "    x = mix(x, pow(x, 1.0/g), fade * (1.0 - hi_g));\n"
    "  }\n"
    "  if (abs(uMlR) > 0.005 && x > uMlHi && x < 0.995) {\n"
    "    float span = max(1.0 - uMlHi, 0.01);\n"
    "    float t = (x - uMlHi) / span;\n"
    "    x = clamp(x + uMlR * t * t * (1.0 - x), 0.0, 1.0);\n"
    "  }\n"
    "  return x;\n"
    "}\n";

const char *kProxyMainHead =
    "in vec2 v_uv; out vec4 frag;\n"
    "void main(){\n"
    "  vec2 uv = vec2(v_uv.x, (uFlipY != 0) ? 1.0 - v_uv.y : v_uv.y);\n"
    "  float l;\n"
    "  if (uRgbOn != 0) {\n"
    // The RGB ingress carries source-domain values (PQ codes, or SDR codes).
    // Coded luma is what the fields want: it is the same quantity the fused
    // pass turns into nits, and MC's ratio cancels the map on either side.
    "    vec3 c3 = texture(uRgb, uv).rgb;\n"
    "    l = clamp(dot(c3, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);\n"
    "  } else {\n"
    "    ivec2 p = ivec2(clamp(uv * src, vec2(0.0), src - vec2(1.0)));\n";

const char *kProxyReadUint =
    "    float Y = float(texelFetch(uY, p, 0).r >> 6) / 1023.0;\n";

const char *kProxyReadFloat = "    float Y = texelFetch(uY, p, 0).r;\n";

const char *kProxyMainTail =
    "    l = clamp((Y * 1023.0 - 64.0) / 876.0, 0.0, 1.0);\n"
    "  }\n"
    "  if (uSdrIn != 0) { frag = vec4(l, 0.0, 0.0, 1.0); return; }\n"
    "  float mapped = uLutOn != 0\n"
    "      ? texture(uProxyLut,vec2((l*8191.0+0.5)/8192.0,0.5)).r\n"
    "      : proxyMap(l);\n"
    "  frag = vec4(mapped,0.0,0.0,1.0);\n"
    "}\n";

// Analysis: both fields from the half-res luma proxy. Stochastic taps and the
// MC ratio are the same arithmetic the full-res deband pass used, with the
// radius expressed in PROXY texels.
const char *kFieldFs =
    "#version 300 es\n"
    "precision highp float;\n"
    "uniform sampler2D uL; uniform vec2 outSize;\n"
    "uniform float uClock, uRange, uTaps;\n"
    "uniform float uDebandOn;\n"
    "uniform float MCOn, MCStrength, MCZoneLo, MCRatioCap;\n"
    "in vec2 v_uv; out vec4 frag;\n"
    "float permute(float x){ return mod((34.0*x+1.0)*x, 289.0); }\n"
    "float rnd(float x){ return fract(x*0.024390243); }\n"
    "float L(vec2 uv){ return texture(uL, uv).r; }\n"
    "void main(){\n"
    "  vec2 texel = 1.0 / outSize;\n"
    "  float l = L(v_uv);\n"
    "  float avg = 0.0;\n"
    "  if (uDebandOn > 0.5) {\n"
    "    vec3 m = vec3(v_uv, uClock*0.0002) + 1.0;\n"
    "    float h = permute(permute(permute(m.x)+m.y)+m.z);\n"
    "    float dist = rnd(h)*uRange; h = permute(h);\n"
    "    float dir = rnd(h)*6.2831853; h = permute(h);\n"
    "    vec2 pt = dist*texel;\n"
    "    vec2 o = vec2(cos(dir), sin(dir));\n"
    "    float a0 = L(v_uv + pt*vec2( o.x,  o.y));\n"
    "    float a1 = L(v_uv + pt*vec2(-o.y,  o.x));\n"
    "    avg = (a0 + a1) * 0.5;\n"
    "    if (uTaps > 3.0) {\n"
    "      float a2 = L(v_uv + pt*vec2(-o.x, -o.y));\n"
    "      float a3 = L(v_uv + pt*vec2( o.y, -o.x));\n"
    "      avg = (a0 + a1 + a2 + a3) * 0.25;\n"
    "    }\n"
    "  }\n"
    "  float lift = 1.0;\n"
    "  if (MCOn > 0.5) {\n"
    // 1.18 PROXY texels: the proxy is half res, so this is the 2.36-source-pixel
    // scale the header documents.
    "    vec2 dx = vec2(texel.x, 0.0)*1.18261, dy = vec2(0.0, texel.y)*1.18261;\n"
    "    float bl = 0.252*L(v_uv)\n"
    "            + 0.187*(L(v_uv + dx) + L(v_uv - dx)\n"
    "                   + L(v_uv + dy) + L(v_uv - dy));\n"
    "    float logr = clamp(log(l/max(bl, 1e-5)), -1.0, 1.0);\n"
    "    float zone = smoothstep(MCZoneLo, MCZoneLo + 0.15, l);\n"
    "    lift = min(exp(MCStrength*zone*logr), 1.0 + MCRatioCap*MCStrength);\n"
    "  }\n"
    "  float correction = (uDebandOn > 0.5) ? avg - l : 0.0;\n"
    "  frag = vec4(correction, lift, 0.0, 1.0);\n"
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
        fprintf(stderr, "post_field shader: %s\n", log);
    }
    return id;
}

GLuint link(const char *vs, const std::string &fs, const char *tag) {
    const char *fsrc = fs.c_str();
    GLuint p = glCreateProgram();
    glAttachShader(p, compile(GL_VERTEX_SHADER, vs));
    glAttachShader(p, compile(GL_FRAGMENT_SHADER, fsrc));
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(p, sizeof log, nullptr, log);
        fprintf(stderr, "post_field link %s: %s\n", tag, log);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

}  // namespace

bool PostField::init(bool uintPlanes, bool curveLut) {
    uint_ = uintPlanes;
    curveLut_ = curveLut;
    const std::string proxy =
        std::string(kProxyHead) + (uintPlanes ? kProxyHeadUint : kProxyHeadFloat) +
        kProxyUniforms + "uniform highp sampler2D uProxyLut; uniform int uLutOn;\n" +
        kProxyHelpers + kProxyCurve + kProxyMainHead +
        (uintPlanes ? kProxyReadUint : kProxyReadFloat) + kProxyMainTail;
    progProxy_ = link(kVs, proxy, "proxy");
    progField_ = link(kVs, kFieldFs, "fields");
    const std::string lut = std::string(kProxyHead) + kProxyUniforms +
        kProxyHelpers + kProxyCurve +
        "out vec4 frag;\nvoid main(){frag=vec4(proxyMap((gl_FragCoord.x-0.5)/8191.0),0,0,1);}\n";
    progLut_ = link(kVs,lut,"proxy curve");
    if (!progProxy_ || !progField_ || !progLut_) {
        shutdown();
        return false;
    }
    glUseProgram(progProxy_);
    glUniform1i(glGetUniformLocation(progProxy_, "uY"), 0);
    glUniform1i(glGetUniformLocation(progProxy_, "uRgb"), 1);
    glUniform1i(glGetUniformLocation(progProxy_, "uProxyLut"), 2);
    glUniform1i(glGetUniformLocation(progProxy_, "uLutOn"), curveLut ? 1 : 0);
    pY_ = glGetUniformLocation(progProxy_, "uY");
    pRgb_ = glGetUniformLocation(progProxy_, "uRgb");
    pRgbOn_ = glGetUniformLocation(progProxy_, "uRgbOn");
    pSrc_ = glGetUniformLocation(progProxy_, "src");
    pFlip_ = glGetUniformLocation(progProxy_, "uFlipY");
    pSdrIn_ = glGetUniformLocation(progProxy_, "uSdrIn");
    pCurve_ = glGetUniformLocation(progProxy_, "uCurveOn");
    pSdrNits_ = glGetUniformLocation(progProxy_, "uSdrNits");
    pExposure_ = glGetUniformLocation(progProxy_, "uExposure");
    pHable_ = glGetUniformLocation(progProxy_, "uHableInv");
    pMlOn_ = glGetUniformLocation(progProxy_, "uMlOn");
    pMlG_ = glGetUniformLocation(progProxy_, "uMlG");
    pMlS_ = glGetUniformLocation(progProxy_, "uMlS");
    pMlR_ = glGetUniformLocation(progProxy_, "uMlR");
    pMlToe_ = glGetUniformLocation(progProxy_, "uMlToe");
    pMlKnee_ = glGetUniformLocation(progProxy_, "uMlKnee");
    pMlGuard_ = glGetUniformLocation(progProxy_, "uMlGuard");
    pMlHi_ = glGetUniformLocation(progProxy_, "uMlHi");
    pMlFloor_ = glGetUniformLocation(progProxy_, "uMlFloor");
    glGenTextures(1,&texLut_);
    glBindTexture(GL_TEXTURE_2D,texLut_);
    glTexImage2D(GL_TEXTURE_2D,0,GL_R16F,8192,1,0,GL_RED,GL_FLOAT,nullptr);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    GLint savedFbo=0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING,&savedFbo);
    glGenFramebuffers(1,&fboLut_);
    glBindFramebuffer(GL_FRAMEBUFFER,fboLut_);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,texLut_,0);
    const bool lutReady=glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER,savedFbo);
    if (!lutReady) {
        fprintf(stderr,"post_field: proxy curve FBO incomplete\n");
        shutdown();
        return false;
    }

    glUseProgram(progField_);
    glUniform1i(glGetUniformLocation(progField_, "uL"), 0);
    fL_ = glGetUniformLocation(progField_, "uL");
    fOut_ = glGetUniformLocation(progField_, "outSize");
    fClock_ = glGetUniformLocation(progField_, "uClock");
    fRange_ = glGetUniformLocation(progField_, "uRange");
    fTaps_ = glGetUniformLocation(progField_, "uTaps");
    fMcOn_ = glGetUniformLocation(progField_, "MCOn");
    fMcS_ = glGetUniformLocation(progField_, "MCStrength");
    fMcZ_ = glGetUniformLocation(progField_, "MCZoneLo");
    fMcR_ = glGetUniformLocation(progField_, "MCRatioCap");
    fDeb_ = glGetUniformLocation(progField_, "uDebandOn");

    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    const float quad[] = {-1, -1, 0, 1, 1, -1, 1, 1, 1, 1, 1, 0,
                          -1, -1, 0, 1, 1, 1,  1, 0, -1, 1, 0, 0};
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    return true;
}

void PostField::shutdown() {
    if (progProxy_) glDeleteProgram(progProxy_);
    if (progField_) glDeleteProgram(progField_);
    if (progLut_) glDeleteProgram(progLut_);
    if (fboLut_) glDeleteFramebuffers(1,&fboLut_);
    if (texLut_) glDeleteTextures(1,&texLut_);
    progLut_=fboLut_=texLut_=0;
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (fboL_) glDeleteFramebuffers(1, &fboL_);
    if (fbo_) glDeleteFramebuffers(1, &fbo_);
    if (texL_) glDeleteTextures(1, &texL_);
    if (tex_) glDeleteTextures(1, &tex_);
    progProxy_ = progField_ = vbo_ = fboL_ = fbo_ = texL_ = tex_ = 0;
    w_ = h_ = 0;
}

void PostField::build(GLuint yTex, GLuint rgbTex, int srcW, int srcH,
                      int flipY, const PostFieldCfg &c) {
    if (!progProxy_ || !progField_ || srcW <= 0 || srcH <= 0) return;
    const int w = std::max(1, (srcW + 1) / 2);
    const int h = std::max(1, (srcH + 1) / 2);
    if (w != w_ || h != h_) {
        w_ = w;
        h_ = h;
        if (texL_) glDeleteTextures(1, &texL_);
        if (tex_) glDeleteTextures(1, &tex_);
        if (fboL_) glDeleteFramebuffers(1, &fboL_);
        if (fbo_) glDeleteFramebuffers(1, &fbo_);
        glGenTextures(1, &texL_);
        glBindTexture(GL_TEXTURE_2D, texL_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R16F, w, h, 0, GL_RED,
                     GL_HALF_FLOAT, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &fboL_);
        glBindFramebuffer(GL_FRAMEBUFFER, fboL_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, texL_, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            fprintf(stderr, "post_field: luma FBO incomplete\n");

        glGenTextures(1, &tex_);
        glBindTexture(GL_TEXTURE_2D, tex_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RG16F, w, h, 0, GL_RG, GL_HALF_FLOAT,
                     nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &fbo_);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, tex_, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            fprintf(stderr, "post_field: field FBO incomplete\n");
        fprintf(stderr, "post_field: %dx%d proxy + fields (%s planes)\n", w, h,
                uint_ ? "integer" : "float");
    }

    const GLint p = glGetAttribLocation(progProxy_, "pos");
    const GLint u = glGetAttribLocation(progProxy_, "uv");

    // The caller may already have bound its target (the KMS panel FBO, with the
    // panel viewport). Each pass here rebinds its own, so put back exactly what
    // was there: restoring to 0 instead sent the fused draw to the default
    // framebuffer and left the panel black.
    GLint prevFbo = 0, prevVp[4] = {0, 0, 1, 1};
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_VIEWPORT, prevVp);

    // ---- proxy luma -------------------------------------------------------
    glBindFramebuffer(GL_FRAMEBUFFER, fboL_);
    glViewport(0, 0, w, h);
    glUseProgram(progProxy_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, yTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, rgbTex);
    glUniform1i(pRgbOn_, rgbTex ? 1 : 0);
    glUniform2f(pSrc_, (float)srcW, (float)srcH);
    glUniform1i(pFlip_, flipY ? 1 : 0);
    glUniform1i(pSdrIn_, c.sdrIn ? 1 : 0);
    glUniform1i(pCurve_, c.curveOn ? 1 : 0);
    glUniform1f(pSdrNits_, c.sdrNits);
    glUniform1f(pExposure_, c.exposure);
    glUniform1f(pHable_, c.hableInv > 0.0f ? c.hableInv : 1.0f);
    glUniform1i(pMlOn_, c.mlOn ? 1 : 0);
    glUniform1f(pMlG_, c.mlG);
    glUniform1f(pMlS_, c.mlS);
    glUniform1f(pMlR_, c.mlR);
    glUniform1f(pMlToe_, c.mlToe);
    glUniform1f(pMlKnee_, c.mlKnee);
    glUniform1f(pMlGuard_, c.mlGuard);
    glUniform1f(pMlHi_, c.mlHiKnee);
    glUniform1f(pMlFloor_, c.mlBlackFloor);
    if (curveLut_ && !c.sdrIn) {
        glBindFramebuffer(GL_FRAMEBUFFER,fboLut_);
        glViewport(0,0,8192,1);
        glUseProgram(progLut_);
        auto u1 = [&](const char *name,float value) {
            glUniform1f(glGetUniformLocation(progLut_,name),value);
        };
        auto ui = [&](const char *name,int value) {
            glUniform1i(glGetUniformLocation(progLut_,name),value);
        };
        ui("uSdrIn",0); ui("uCurveOn",c.curveOn); ui("uMlOn",c.mlOn);
        u1("uSdrNits",c.sdrNits); u1("uExposure",c.exposure);
        u1("uHableInv",c.hableInv>0 ? c.hableInv : 1.0f);
        u1("uMlG",c.mlG); u1("uMlS",c.mlS); u1("uMlR",c.mlR);
        u1("uMlToe",c.mlToe); u1("uMlKnee",c.mlKnee);
        u1("uMlGuard",c.mlGuard); u1("uMlHi",c.mlHiKnee);
        u1("uMlFloor",c.mlBlackFloor);
        const GLint lp=glGetAttribLocation(progLut_,"pos");
        glBindBuffer(GL_ARRAY_BUFFER,vbo_);
        glEnableVertexAttribArray(lp);
        glVertexAttribPointer(lp,2,GL_FLOAT,GL_FALSE,16,(void *)0);
        glDrawArrays(GL_TRIANGLES,0,6);
        glBindFramebuffer(GL_FRAMEBUFFER,fboL_);
        glViewport(0,0,w,h);
        glUseProgram(progProxy_);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D,texLut_);
    }
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glEnableVertexAttribArray(p);
    glEnableVertexAttribArray(u);
    glVertexAttribPointer(p, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
    glVertexAttribPointer(u, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
    glDrawArrays(GL_TRIANGLES, 0, 6);

    // ---- fields -----------------------------------------------------------
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, w, h);
    glUseProgram(progField_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texL_);
    glUniform2f(fOut_, (float)w, (float)h);
    glUniform1f(fClock_, c.clock);
    // Deband radius arrives in SOURCE texels; the proxy is half res.
    glUniform1f(fRange_, std::max(c.range * 0.5f, 0.5f));
    glUniform1f(fTaps_, c.taps);
    // MC-only when deband is off: the stochastic average is not used, so do
    // not pay for it. The proxy stays exact, so the MC lift is unchanged.
    glUniform1f(fDeb_, c.debandOn ? 1.0f : 0.0f);
    glUniform1f(fMcOn_, c.mcOn ? 1.0f : 0.0f);
    glUniform1f(fMcS_, c.mcStrength);
    glUniform1f(fMcZ_, c.mcZoneLo);
    glUniform1f(fMcR_, c.mcRatioCap);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glEnableVertexAttribArray(p);
    glEnableVertexAttribArray(u);
    glVertexAttribPointer(p, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
    glVertexAttribPointer(u, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)prevFbo);
    glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
}

}  // namespace uq
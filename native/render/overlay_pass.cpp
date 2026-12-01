#include "overlay_pass.h"

#include <cstdio>
#include <cstring>

namespace uq {
namespace {

const char *kVs =
    "#version 300 es\n"
    "in vec2 pos; in vec2 uv; out vec2 v_uv;\n"
    "void main(){ v_uv = uv; gl_Position = vec4(pos, 0.0, 1.0); }\n";

// Premultiplied source, blended over the frame with ONE / ONE_MINUS_SRC_ALPHA.
// uBgra swizzles the BGRA byte order mpv hands over (GL has no BGRA core format
// to upload as, and a CPU swizzle per subtitle change is not worth it).
//
// uHdr: the bitmap is in the VIDEO's colour space. For a PQ source that means a
// white glyph arrives as PQ ~0.58, which blended straight into our SDR output
// reads as mid-grey — the "dim subtitles" symptom. So un-premultiply, decode PQ
// to nits, normalise by the same reference white the tone map uses, re-encode as
// gamma 2.2 and re-premultiply.
const char *kFs =
    "#version 300 es\n"
    "precision mediump float;\n"
    "uniform sampler2D uTex; uniform int uBgra; uniform int uHdr;\n"
    "uniform float uRefWhite; uniform float uAlpha;\n"
    "in vec2 v_uv; out vec4 frag;\n"
    "vec3 pq_to_nits(vec3 p){\n"
    "  vec3 m = pow(clamp(p, 0.0, 1.0), vec3(1.0 / 78.84375));\n"
    "  vec3 n = max(m - 0.8359375, 0.0);\n"
    "  vec3 d = max(18.8515625 - 18.6875 * m, 1e-6);\n"
    "  return 10000.0 * pow(n / d, vec3(1.0 / 0.1593017578125));\n"
    "}\n"
    "void main(){\n"
    "  vec4 c = texture(uTex, v_uv);\n"
    "  if (uBgra != 0) c = vec4(c.b, c.g, c.r, c.a);\n"
    "  if (uHdr != 0 && c.a > 0.001) {\n"
    "    vec3 s = clamp(c.rgb / c.a, 0.0, 1.0);\n"
    "    vec3 sd = pow(clamp(pq_to_nits(s) / uRefWhite, 0.0, 1.0),\n"
    "                  vec3(1.0 / 2.2));\n"
    "    c = vec4(sd * c.a, c.a);\n"
    "  }\n"
    "  frag = c * uAlpha;\n"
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
        fprintf(stderr, "overlay shader: %s\n", log);
    }
    return id;
}

}  // namespace

bool OverlayPass::init() {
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
        fprintf(stderr, "overlay link: %s\n", log);
        glDeleteProgram(prog_);
        prog_ = 0;
        return false;
    }
    locTex_ = glGetUniformLocation(prog_, "uTex");
    locBgra_ = glGetUniformLocation(prog_, "uBgra");
    locHdr_ = glGetUniformLocation(prog_, "uHdr");
    locRefW_ = glGetUniformLocation(prog_, "uRefWhite");
    locAlpha_ = glGetUniformLocation(prog_, "uAlpha");
    glGenBuffers(1, &vbo_);
    return true;
}

void OverlayPass::reset() {
    n_ = 0;
    nextTex_ = 0;
}

unsigned OverlayPass::upload(const void *px, int w, int h, int stride, int fmt) {
    // The ring never hands out the last slot: upload_static() owns it for the
    // long-lived INFO card.
    return upload_into(nextTex_++ % (kMaxTex - 1), px, w, h, stride, fmt);
}

unsigned OverlayPass::upload_static(const void *px, int w, int h, int stride,
                                    int fmt) {
    return upload_into(kMaxTex - 1, px, w, h, stride, fmt);
}

void OverlayPass::release_static() {
    const int slot = kMaxTex - 1;
    if (tex_[slot]) glDeleteTextures(1, &tex_[slot]);
    tex_[slot] = 0;
    texW_[slot] = texH_[slot] = 0;
    imageW_[slot] = imageH_[slot] = 0;
}

bool OverlayPass::update_static(int x, int y, int w, int h, const void *px,
                                int stride) {
    const int slot = kMaxTex - 1;
    if (!tex_[slot] || !px || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        x > imageW_[slot] - w || y > imageH_[slot] - h || w > stride / 4 ||
        stride % 4) {
        fprintf(stderr, "overlay: invalid static update %d,%d %dx%d stride=%d\n",
                x, y, w, h, stride);
        return false;
    }
    // Same latched-error rule as upload_into(): report only our own errors.
    while (glGetError() != GL_NO_ERROR) {}
    GLint alignment, rowLength;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLength);
    glBindTexture(GL_TEXTURE_2D, tex_[slot]);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, stride / 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA,
                   GL_UNSIGNED_BYTE, px);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
    glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
    glBindTexture(GL_TEXTURE_2D, 0);
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR) {
        fprintf(stderr, "overlay: static update GL error 0x%x\n", error);
        return false;
    }
    return true;
}

unsigned OverlayPass::upload_into(int slot, const void *px, int w, int h,
                                  int stride, int fmt) {
    if (!prog_ && !init()) return 0;
    if (!px || w <= 0 || h <= 0 || w > stride / 4) {
        fprintf(stderr, "overlay: invalid upload %dx%d stride=%d\n", w, h, stride);
        return 0;
    }
    if (slot < 0 || slot >= kMaxTex) return 0;
    // Errors are LATCHED in GL, and this context is shared with the renderer
    // and the shell's own screens. A stale error from the previous frame made
    // every HDMI INFO upload report failure (0x501) while the texture was
    // fine — the card then never appeared. An upload may only report the
    // errors it causes, so start from a clean slate.
    while (glGetError() != GL_NO_ERROR) {}
    if (!tex_[slot]) glGenTextures(1, &tex_[slot]);
    GLint alignment, rowLength;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &rowLength);
    glBindTexture(GL_TEXTURE_2D, tex_[slot]);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    // Rows are top-down and the stride may be larger than the width.
    const bool reusable = slot == kMaxTex - 1 && texW_[slot] >= w &&
                          texH_[slot] >= h;
    const char *stage = "pixels";
    GLenum error = GL_NO_ERROR;
    if (!reusable && (texW_[slot] != w || texH_[slot] != h)) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, nullptr);
        texW_[slot] = w;
        texH_[slot] = h;
        stage = "image";
        error = glGetError();
    }
    // Upload row by row when the stride differs; GL_UNPACK_ROW_LENGTH would do
    // it in one call, but only in pixels and only if the stride is a multiple.
    if (error == GL_NO_ERROR && stride == w * 4) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA,
                        GL_UNSIGNED_BYTE, px);
        stage = "pixels";
        error = glGetError();
    } else if (error == GL_NO_ERROR) {
        const unsigned char *src = (const unsigned char *)px;
        for (int y = 0; y < h && error == GL_NO_ERROR; y++) {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, w, 1, GL_RGBA,
                            GL_UNSIGNED_BYTE, src + (size_t)y * stride);
            stage = "rows";
            error = glGetError();
        }
    }
    // LINEAR, not NEAREST: mpv hands bitmaps at the disc's canvas scale
    // (1920x1080 for PGS) with a destination rect at the panel scale, so they
    // are resampled here. Nearest turns glyph edges into staircases.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLength);
    glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
    glBindTexture(GL_TEXTURE_2D, 0);
    if (error != GL_NO_ERROR) {
        GLint maxTex = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTex);
        fprintf(stderr, "overlay: upload %dx%d stride=%d stage=%s err=0x%x "
                "maxTex=%d\n", w, h, stride, stage, error, (int)maxTex);
        texW_[slot] = texH_[slot] = 0;
        return 0;
    }
    imageW_[slot] = w;
    imageH_[slot] = h;
    // Encode the fmt bits in the handle: slot plus 1, with the swizzle and HDR
    // flags above it.
    return (unsigned)(slot + 1) | ((unsigned)(fmt & 0xf) << 8);
}

void OverlayPass::add(unsigned tex, int fmt, int x, int y, int w, int h,
                       float alpha) {
    if (n_ >= kMaxItems || !tex) return;
    Item &it = items_[n_++];
    it.tex = tex;
    it.fmt = fmt;
    it.x = x;
    it.y = y;
    it.w = w;
    it.h = h;
    it.alpha = alpha;
}

void OverlayPass::draw(int panelW, int panelH, int topDown, float refWhite) {
    if (!prog_ || n_ <= 0 || panelW <= 0 || panelH <= 0) return;
    glUseProgram(prog_);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(locTex_, 0);
    glUniform1f(locRefW_, refWhite > 1.0f ? refWhite : 203.0f);
    const GLint p = glGetAttribLocation(prog_, "pos");
    const GLint u = glGetAttribLocation(prog_, "uv");
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_SCISSOR_TEST);
    for (int i = 0; i < n_; i++) {
        const Item &it = items_[i];
        const int slot = (int)(it.tex & 0xff) - 1;
        if (slot < 0 || !tex_[slot]) continue;
        // Panel pixels (top-left origin) to clip space. On a top-down scanout
        // buffer the display's top row is at GL y=0, so the rect's TOP edge gets
        // the LOWER clip y; the bitmap's v=0 goes with the rect's top edge
        // either way.
        const float x0 = 2.0f * (float)it.x / (float)panelW - 1.0f;
        const float x1 = 2.0f * (float)(it.x + it.w) / (float)panelW - 1.0f;
        float yTop, yBot;
        if (topDown) {
            yTop = -1.0f + 2.0f * (float)it.y / (float)panelH;
            yBot = -1.0f + 2.0f * (float)(it.y + it.h) / (float)panelH;
        } else {
            yTop = 1.0f - 2.0f * (float)it.y / (float)panelH;
            yBot = 1.0f - 2.0f * (float)(it.y + it.h) / (float)panelH;
        }
        const float q[] = {x0, yTop, 0, 0, x1, yTop, 1, 0, x1, yBot, 1, 1,
                           x0, yTop, 0, 0, x1, yBot, 1, 1, x0, yBot, 0, 1};
        glBindTexture(GL_TEXTURE_2D, tex_[slot]);
        glUniform1i(locBgra_, (it.fmt & 1) ? 0 : 1);
        glUniform1i(locHdr_, (it.fmt & 2) ? 1 : 0);
        glUniform1f(locAlpha_, it.alpha);
        const float uMax = (float)imageW_[slot] / texW_[slot];
        const float vMax = (float)imageH_[slot] / texH_[slot];
        float cropped[24];
        memcpy(cropped, q, sizeof q);
        for (int vertex = 0; vertex < 6; ++vertex) {
            cropped[vertex * 4 + 2] *= uMax;
            cropped[vertex * 4 + 3] *= vMax;
        }
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glBufferData(GL_ARRAY_BUFFER, sizeof cropped, cropped, GL_DYNAMIC_DRAW);
        glEnableVertexAttribArray(p);
        glEnableVertexAttribArray(u);
        glVertexAttribPointer(p, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
        glVertexAttribPointer(u, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }
    glDisable(GL_BLEND);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void OverlayPass::shutdown() {
    if (prog_) glDeleteProgram(prog_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    for (int i = 0; i < kMaxTex; i++)
        if (tex_[i]) glDeleteTextures(1, &tex_[i]);
    memset(tex_, 0, sizeof tex_);
    memset(texW_, 0, sizeof texW_);
    memset(texH_, 0, sizeof texH_);
    memset(imageW_, 0, sizeof imageW_);
    memset(imageH_, 0, sizeof imageH_);
    prog_ = 0;
    vbo_ = 0;
    n_ = 0;
}

}  // namespace uq
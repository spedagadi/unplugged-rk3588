// Fused renderer behind a C API. Consumes P010 planes and draws the fused
// tone-map + grade into the currently bound framebuffer.
#include "zion_render.h"

#include <zlib.h>   // PNG snapshot (deflate + CRC), already in the image

#include <GLES3/gl3.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>   // display-target control-file poll

#include "fused_pass.h"
#include "fused_shader.h"
#include "auto_grade.h"
#include "sub_lift.h"
#include "present_kms.h"
#include "overlay_pass.h"
#include "scene_features.h"
#include "nls_bars.h"
#include "yuv_input.h"
#include "krig_pass.h"
#include "prof.h"

#ifndef DRM_FORMAT_R8
#define DRM_FORMAT_R8 0x20203852u   // 'R' '8' ' ' ' ' little-endian
#endif

// glEGLImageTargetTexture2DOES has no portable core typedef in the EGL
// headers shipped here, so declare the signature we call.
typedef void (*PFN_GL_EGL_IMAGE_TARGET_TEX)(GLenum target, EGLImageKHR image);

// Post chain (shared with the VP path). Dither is the deband pass's animated
// grain; see zion_post in the header.
#include "deband_pass.h"
#include "post_field.h"
#include "mc_pass.h"
#include "nls_geometry.h"
#include "nls_pass.h"
#include "sdr_targets.h"

// P010 planes are 10-bit codes in 16-bit words. Normalized 16-bit textures
// (GL_R16) need EXT_texture_norm16, which this driver lacks, so the planes go
// up as integer textures and the shader shifts the code out (P010_UINT).

struct zion_render {
    uq::FusedPass fp;
    uq::Prof prof;
    bool ready = false;
    GLuint texY = 0, texUV = 0;
    GLuint texElY = 0, texElUV = 0;
    int elW = 0, elH = 0;
    // Post chain. Everything is allocated lazily: the player pays only for the
    // stages it enables (SdrTargets A alone is ~20 MB at 3440x1440).
    zion_post post = {};
    uq::SdrTargets sdr;
    uq::McPass mc;
    uq::DebandPass deband;
    // OSD stage state (see zion_render_set_osd): the card texture and the rect
    // it covers, in panel pixels.
    unsigned osdTex = 0;
    int osdX = 0, osdY = 0, osdW = 0, osdH = 0;
    float osdAlpha = 1.0f;
    // Half-res deband average + cheap MC lift, applied inside the fused pass.
    // Replaces the full-res deband pass whenever the full MC pass is off
    // (ZION_FIELD=0 restores the old chain for an A/B).
    uq::PostField postField;
    int fieldUint = -1;         // plane family the field pass was built for
    bool fieldWanted = true;
    int inUint = 0;             // this frame's plane family (upload path = 1)
    GLuint inRgbTex = 0;        // RGB ingress texture (0 on the plane paths)
    uq::NlsPass nls;
    uq::SubLift subs;
    int sdrW = 0, sdrH = 0;
    bool postWarned = false;
    // Zero-copy input: the dmabuf is imported as ONE R8 EGLImage and unpacked
    // on the GPU by YuvInput, which hands the fused pass normalised float
    // planes (the vanilla shader, not the P010_UINT variant).
    uq::YuvInput yuv;
    uq::KrigPass krig;
    bool krigWanted = false;
    float krigChromaX = 0.0f;
    float krigChromaY = 0.5f;
    uq::FusedPass fpZc;
    // Capture ingest (VP): the caller imports the V4L2 buffer as an R8 texture
    // and this unpacks it, then the SAME float-plane fused pass + chain runs.
    uq::YuvInput yuvCap;
    int capKind = -1;
    bool fpFloatReady = false;
    int srcSdr = 0;          // source is gamma-encoded SDR: bypass the PQ curve
    // RGB ingress (in-process player): its own instance because the input
    // family is a uniform, and a process runs one mode at a time.
    uq::FusedPass fpRgb;
    bool fpRgbReady = false;
    // Scene statistics (ML features + bar bounds), shared by the AUTO grade and
    // NLS. Both instances feed one pass: only one input family is live per run.
    uq::FeaturePass feats;
    uq::SceneFeatures featNow;
    bool featOn = false;
    int featUint = -1;          // which plane variant feats was built for
    // Source DV profile (ZION_DV_PROFILE, set by the shell from ffprobe).
    // P5's plane is IPTPQc2: the feature tile must COMPOSE the RPU before the
    // models read the scene, or white walls look like peak highlights and the
    // gamma model darkens the picture. HDR10/P7/P8 planes are already PQ.
    int dvProfile = 0;
    struct zion_dv_meta dvMeta{};
    int dvMetaValid = 0;
    // AUTO grade: the three models predict per scene from featNow. The VO's
    // dials (sdrNits/exposure/ceiling/gamut/refWhite/S/knee/hiKnee/hiDesat/
    // blackFloor) stay authoritative; only g/R/toe/guard come from the models.
    uq::AutoGrade autoGrade;
    bool autoOn = false;
    unsigned autoFeatFrame = 0;
    bool autoModelsTried = false;
    // Active-picture rect from the detected bars (Windows bar policy). NLS
    // consumes it; it is published for any caller that wants the geometry.
    uq::NlsBarGate barGate;
    float activeRect[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    unsigned activeFrame = 0;
    // Deband local-average taps (ZION_DEBAND_TAPS=2 halves the fetches).
    float debandTaps = 4.0f;
    // What the last frame actually did, for zion_render_status().
    float nlsOutSaved[4] = {0, 0, 1, 1};
    float nlsRatioSaved[2] = {1, 1};
    float gradeNow[4] = {1.0f, 0.0f, 0.0f, 0.85f};
    int gradeNowOn = 0;
    float gpuMsLast = 0.0f;
    float gpuWorkMsLast = 0.0f;     // work window, excluding the flip wait
    double workSum = 0.0;
    int workN = 0;
    // EL in zero-copy mode is DRMPRIME too, so it gets its own import+unpack.
    uq::YuvInput yuvEl;
    GLuint elTex = 0, elImgTexY = 0, elImgTexUV = 0;
    int elFd = -1, elPitch = 0, elRows = 0;
    // EL textures actually drawn from, and their kind (0 = integer upload).
    GLuint elTexY = 0, elTexUV = 0;
    int elFloat = 0;
    EGLImageKHR elImg = EGL_NO_IMAGE_KHR;
    bool zcReady = false;
    // Parameters are stored so the lazily-created zero-copy FusedPass can be
    // initialised with them: it is built on the FIRST zc frame, long after
    // zion_render_params() ran, and an un-uploaded uSdrNits (0) divides the
    // whole image to black.
    uq::FusedTone toneSaved = {};
    uq::FusedGrade gradeSaved = {};
    // Chroma/taste live OUTSIDE the grade dials: zion_render_params() rebuilds
    // the grade from the tone dials every call and would otherwise wipe the
    // user's trims. apply_taste() folds these onto every grade pushed down.
    struct zion_taste tasteSaved = {0, 1.20f, 1.30f, 0.55f, 0.95f, 0.0f, 0.0f};
    uq::FusedDv dvSaved = {};
    bool haveTone = false;
    int toneCurveOn = 1;        // live tone-map bypass (zion_render_set_tone_enabled)
    // Output primaries: 0 = BT.709, 1 = BT.2020, 2 = DCI-P3 (D65).
    int outGamut = 0;
    // Debug comparison modes (see zion_render.h): raw source, and tone curve
    // with the Zion grade bypassed.
    int srcPass = 0;
    int gradeBypass = 0;
    // -1 = never set explicitly (the pass's own env default applies); else the
    // grid a lazily-created pass must replay on construction.
    int gradeLutWanted = -1;
    // DISPLAY TARGET (Windows hdr.transfer / hdr.blackNits). The player child's
    // VO cannot call zion_render_set_display() (vo_zion is compiled into mpv),
    // so with ZION_CTL_DISPLAY set — only the player child does that — the
    // library reads the two display keys from the same ZION_CTL file the VO
    // polls. The in-process VP renderer is driven by the Router directly.
    int dispTransfer = 5;
    float dispBlackNits = 0.0f;
    bool dispPoll = false;
    long long dispStamp = -1, dispSize = -1;
    GLuint zcTex = 0;
    EGLImageKHR zcImg = EGL_NO_IMAGE_KHR;
    int zcPitch = 0, zcRows = 0, zcW = 0, zcH = 0, zcFd = -1;
    // The decoder rotates a POOL of dmabufs, so the fd changes per frame. The
    // EGLImage was rebuilt on every change, measured at 1.6-3.9 ms/frame on the
    // submit thread. Cache one image per (fd, pitch, rows); the pool is small
    // and stable, so this turns the rebuild into a lookup.
    // ZION_ZC_NOCACHE=1 restores the rebuild-every-frame behaviour.
    struct ZcCache {
        int fd = -1, pitch = 0, rows = 0;
        EGLImageKHR img = EGL_NO_IMAGE_KHR;
        GLuint tex = 0;
        unsigned long stamp = 0;
    };
    static constexpr int kZcCacheN = 48;
    ZcCache zcCache[kZcCacheN];
    bool zcNoCache = false;
    unsigned long zcStamp = 0;
    unsigned zcHits = 0, zcMiss = 0, zcFrames = 0;
    PFNEGLCREATEIMAGEKHRPROC eglCreateImage_ = nullptr;
    PFNEGLDESTROYIMAGEKHRPROC eglDestroyImage_ = nullptr;
    PFN_GL_EGL_IMAGE_TARGET_TEX eglTargetTex_ = nullptr;
    unsigned char *snap = nullptr;   // last drawn framebuffer (RGBA)
    int snapW = 0, snapH = 0;
    int debandIterations = 1;
    float nlsCropX = 0.0f, nlsCropY = 0.0f;
    // Diagnostic (ZION_GTIME=1): upload+draw GPU time, measured with glFinish
    // around the frame, the same definition the VP harness uses (gpuT).
    // ZION_GTIME=2 additionally splits it into import / EL / fused / post, at
    // the cost of one glFinish per stage.
    // Subtitle lift (ZION_SUBS=1): with NLS the bars are gone, so subtitles
    // that mpv pushed into a bar are lifted out of it and blended AFTER the
    // warp, where the stretch cannot touch the glyphs. Internal (not in
    // zion_post) so the ABI does not move under the mpv VO until this is
    // promoted to a settings row.
    bool subsOn = false;
    float subsLo = 0.10f, subsHi = 0.35f, subsMargin = 0.035f;
    // Display ownership: when this is active the library draws into its own KMS
    // scanout buffers (10-bit, XB30+AFBC imported as AB30) and flips them, so
    // the caller's swapchain is not used at all.
    uq::KmsPresent kms;
    // Subtitles and other VO-drawn overlays, blended after the video.
    uq::OverlayPass ovl;
    bool gtime = false;
    int gdetail = 0;
    double gsum = 0.0;
    int gcount = 0;
    double msImport = 0, msEl = 0, msFused = 0, msPost = 0;
    double msUnpack = 0;
    int zcImports = 0;          // EGL images rebuilt in the current window
    int tw = 0, th = 0;          // texture geometry currently allocated
    int dw = 0, dh = 0;          // last output size
};

// The grade actually pushed to the shaders: the user's values with the debug
// grade-bypass applied. FusedGrade::on is the user's switch and is preserved in
// gradeSaved, so a bypass toggle never loses the setting.
static uq::FusedGrade pushed_grade(struct zion_render *z,
                                   const uq::FusedGrade &g)
{
    uq::FusedGrade p = g;
    if (z->gradeBypass) p.on = 0.0f;
    return p;
}

static void push_grade(struct zion_render *z, const uq::FusedGrade &g)
{
    const uq::FusedGrade p = pushed_grade(z, g);
    z->fp.setGrade(p);
    if (z->fpFloatReady) z->fpZc.setGrade(p);
    if (z->fpRgbReady) z->fpRgb.setGrade(p);
}

// The user's chroma/taste settings travel with every grade the renderer pushes,
// including the AUTO per-scene predictions and the "grade off" copy — otherwise
// a scene cut would silently reset the trims.
static void apply_taste(struct zion_render *z, uq::FusedGrade &g)
{
    const struct zion_taste &t = z->tasteSaved;
    g.chromaOn = t.chromaOn ? 1.0f : 0.0f;
    g.chromaNeutral = t.neutral;
    g.chromaFire = t.fire;
    g.chromaKnee = t.knee;
    g.chromaSkin = t.skin;
    g.tasteShadow = t.shadow;
    g.tastePunch = t.punch;
}

static void upload_plane(GLuint *tex, int w, int h, GLenum ifmt, GLenum fmt,
                         const void *data, int stride, int row_texels)
{
    if (!*tex) {
        glGenTextures(1, tex);
        glBindTexture(GL_TEXTURE_2D, *tex);
        glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, fmt, GL_UNSIGNED_SHORT,
                     nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    } else {
        glBindTexture(GL_TEXTURE_2D, *tex);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, row_texels);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, fmt, GL_UNSIGNED_SHORT, data);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    static int warn = 0;
    GLenum e = glGetError();
    if (e && warn < 5) {
        warn++;
        fprintf(stderr, "zion: upload ifmt=0x%x fmt=0x%x %dx%d err=0x%x\n",
                ifmt, fmt, w, h, e);
    }
}

// Instrument (defined further down, with the other probes): exact plane
// statistics read back on the CPU.
static void plane_stats(const char *tag, GLuint tex, int kind, int which,
                        int w, int h);

// DISPLAY TARGET from the control file (player child only; see dispPoll).
static void poll_display_ctl(struct zion_render *z);

// Shader source with the compile-time switches applied. ZION_ANALYTIC_PQ=0 puts
// the LUT-based PQ conversion back for an A/B: those LUTs cost two DEPENDENT
// texelFetch per call and the fused pass calls the PQ functions many times per
// pixel on an HDR title with the grade on, which at 4K was the dominant cost.
// Which PQ implementation this process compiles into every fused instantiation.
// The grade-LUT builder must use the SAME one, or its output carries a fixed
// PQ delta that the quality probe would (correctly) report as LUT error.
static bool analytic_pq()
{
    static int analytic = -1;
    if (analytic < 0) {
        const char *e = getenv("ZION_ANALYTIC_PQ");
        analytic = (e && e[0] == '0') ? 0 : 1;
    }
    return analytic != 0;
}

static std::string fused_source(bool uintPlanes, bool capture = false)
{
    const bool analytic = analytic_pq();
    std::string src = FS_PLANAR;
    size_t nl = src.find('\n');             // keep #version as the first line
    std::string defs;
    if (uintPlanes) defs += "#define P010_UINT 1\n";
    if (analytic) defs += "#define ANALYTIC_PQ 1\n";
    if (capture) defs += "#define ZION_CAPTURE 1\n";
    src.insert(nl + 1, defs);
    return src;
}

extern "C" struct zion_render *zion_render_new(void)
{
    // Same fused shader, compiled to sample integer P010 planes.
    std::string src = fused_source(true);

    auto *z = new zion_render();
    if (const char *mode = getenv("ZION_KRIG_CHROMA")) {
        if (!strcmp(mode, "left") || !strcmp(mode, "center") || !strcmp(mode, "topleft")) {
            z->krigWanted = true;
            z->krigChromaX = !strcmp(mode, "center") ? 0.5f : 0.0f;
            z->krigChromaY = !strcmp(mode, "topleft") ? 1.0f : 0.5f;
            fprintf(stderr, "zion: EXPERIMENTAL KrigBilateral BL chroma (%s)\n", mode);
        } else {
            fprintf(stderr, "zion: ZION_KRIG_CHROMA must be left, center or topleft; unset to disable\n");
            delete z;
            return nullptr;
        }
    }
    if (!z->fp.init(src.c_str())) {
        fprintf(stderr, "zion: fused pass init failed\n");
        delete z;
        return nullptr;
    }
    z->fp.setAnalyticPq(analytic_pq());
    z->fp.setRgbInput(false, false);
    z->fp.setChroma420(true);     // P010: half-height chroma
    z->zcNoCache = getenv("ZION_ZC_NOCACHE") != nullptr;
    z->dispPoll = getenv("ZION_CTL_DISPLAY") != nullptr;
    z->gtime = getenv("ZION_GTIME") != nullptr;
    {
        const char *e = getenv("ZION_DV_PROFILE");
        z->dvProfile = (e && *e) ? atoi(e) : 0;
        if (z->dvProfile > 0)
            fprintf(stderr, "zion: source DV profile %d (feature domain %s)\n",
                    z->dvProfile,
                    z->dvProfile == 5 ? "DV-composed PQ" : "PQ");
    }
    // 1 = one glFinish around the frame (the comparable number); 2 = a finish
    // per stage for attribution, which inflates the total by ~2x at 4K.
    z->gdetail = (z->gtime && atoi(getenv("ZION_GTIME")) >= 2) ? 1 : 0;
    // ZION_PROFILE=1: additive CPU+GPU breakdown with timer queries. Independent
    // of ZION_GTIME; they may run together, but the profiler does not stall.
    z->prof.init();
    {
        const char *e = getenv("ZION_DEBAND_TAPS");
        z->debandTaps = (e && atoi(e) == 2) ? 2.0f : 4.0f;
    }
    // Half-res post fields (ZION_FIELD=0 restores the full-resolution deband
    // pass for an A/B).
    {
        const char *e = getenv("ZION_FIELD");
        z->fieldWanted = !(e && e[0] == '0');
    }
    // Subtitle lift (see sub_lift.h). Off unless asked for: it only makes sense
    // together with NLS and subtitles pushed into the bar.
    {
        const char *e = getenv("ZION_SUBS");
        z->subsOn = e && atoi(e) != 0;
        if ((e = getenv("ZION_SUBS_LO"))) z->subsLo = (float)atof(e);
        if ((e = getenv("ZION_SUBS_HI"))) z->subsHi = (float)atof(e);
        if ((e = getenv("ZION_SUBS_MARGIN"))) z->subsMargin = (float)atof(e);
    }
    z->ready = true;
    return z;
}

extern "C" void zion_render_free(struct zion_render *z)
{
    if (!z) return;
    // The presenter's GL objects can only be deleted on a live context; if the
    // caller has already torn its context down, the process is about to exit
    // anyway and the fds go with it.
    if (z->kms.ready() && eglGetCurrentContext() != EGL_NO_CONTEXT)
        z->kms.shutdown();
    z->ovl.shutdown();
    z->deband.shutdown();
    z->mc.shutdown();
    z->nls.shutdown();
    z->feats.shutdown();
    z->sdr.shutdown();
    z->krig.shutdown();
    z->yuvCap.shutdown();
    z->fpZc.shutdown();
    free(z->snap);
    if (z->texY) glDeleteTextures(1, &z->texY);
    if (z->texUV) glDeleteTextures(1, &z->texUV);
    if (eglGetCurrentContext() != EGL_NO_CONTEXT) {
        for (int i = 0; i < zion_render::kZcCacheN; i++) {
            if (z->zcCache[i].tex) glDeleteTextures(1, &z->zcCache[i].tex);
            if (z->zcCache[i].img != EGL_NO_IMAGE_KHR && z->eglDestroyImage_)
                z->eglDestroyImage_(eglGetCurrentDisplay(), z->zcCache[i].img);
        }
    }
    z->fp.shutdown();
    delete z;
}

extern "C" bool zion_render_snapshot_latch(struct zion_render *z, int w, int h)
{
    if (!z || w <= 0 || h <= 0) return false;
    if (!z->snap || z->snapW != w || z->snapH != h) {
        free(z->snap);
        z->snap = (unsigned char *)malloc((size_t)w * h * 4);
        z->snapW = w;
        z->snapH = h;
    }
    if (!z->snap) return false;
    while (glGetError() != GL_NO_ERROR) {}
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, z->snap);
    return glGetError() == GL_NO_ERROR;
}

extern "C" unsigned zion_render_center_hash(struct zion_render *z, int w, int h)
{
    if (!z || w <= 0 || h <= 0) return 0;
    enum { N = 256 };
    unsigned char px[N * N * 4];
    const int x0 = (w - N) / 2 > 0 ? (w - N) / 2 : 0;
    const int y0 = (h - N) / 2 > 0 ? (h - N) / 2 : 0;
    while (glGetError() != GL_NO_ERROR) {}
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(x0, y0, N, N, GL_RGBA, GL_UNSIGNED_BYTE, px);
    if (glGetError() != GL_NO_ERROR) return 0;
    unsigned h32 = 2166136261u;               // FNV-1a
    for (size_t i = 0; i < sizeof px; i++) {
        h32 ^= px[i];
        h32 *= 16777619u;
    }
    return h32;
}

extern "C" bool zion_render_snapshot_write(struct zion_render *z,
                                           const char *path)
{
    if (!z || !z->snap || !path) return false;
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P6\n%d %d\n255\n", z->snapW, z->snapH);
    unsigned char *row = (unsigned char *)malloc((size_t)z->snapW * 3);
    if (!row) { fclose(f); return false; }
    // glReadPixels rows are bottom-up; PPM is top-down.
    for (int y = z->snapH - 1; y >= 0; y--) {
        const unsigned char *src = z->snap + (size_t)y * z->snapW * 4;
        for (int x = 0; x < z->snapW; x++) {
            row[x * 3 + 0] = src[x * 4 + 0];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4 + 2];
        }
        fwrite(row, 1, (size_t)z->snapW * 3, f);
    }
    free(row);
    fclose(f);
    fprintf(stderr, "zion: snapshot %dx%d -> %s\n", z->snapW, z->snapH, path);
    return true;
}

// ---- PNG snapshot ---------------------------------------------------------
// Minimal 8-bit RGBA PNG writer (zlib deflate + CRC). No libpng: the render
// library is shared by the player and the VP shell, and zlib is already on the
// image for both.
static void png_put32(unsigned char *p, unsigned v) {
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static bool png_chunk(FILE *f, const char *type, const unsigned char *data,
                      size_t n) {
    unsigned char b[4];
    png_put32(b, (unsigned)n);
    if (fwrite(b, 1, 4, f) != 4) return false;
    if (fwrite(type, 1, 4, f) != 4) return false;
    if (n && fwrite(data, 1, n, f) != n) return false;
    uLong crc = crc32(0L, (const Bytef *)type, 4);
    if (n) crc = crc32(crc, data, (uInt)n);
    png_put32(b, (unsigned)crc);
    return fwrite(b, 1, 4, f) == 4;
}

extern "C" bool zion_render_snapshot_write_png(struct zion_render *z,
                                               const char *path)
{
    if (!z || !z->snap || !path) return false;
    const int w = z->snapW, h = z->snapH;
    const size_t stride = (size_t)w * 4;
    unsigned char *raw = (unsigned char *)malloc((stride + 1) * (size_t)h);
    if (!raw) return false;
    // ORIENTATION: the previous frame needed a 180° rotation, so the correct
    // image is the readback exactly as stored — no row or column reversal.
    // (The 180° is already what the buffer gives us; PNG wants it verbatim.)
    for (int y = 0; y < h; y++) {
        unsigned char *dst = raw + (size_t)y * (stride + 1);
        dst[0] = 0;                       // filter: none
        memcpy(dst + 1, z->snap + (size_t)y * stride, stride);
    }
    uLongf zlen = compressBound((uLong)((stride + 1) * (size_t)h));
    unsigned char *zbuf = (unsigned char *)malloc((size_t)zlen);
    if (!zbuf) {
        free(raw);
        return false;
    }
    const int zrc = compress2(zbuf, &zlen, raw,
                              (uLong)((stride + 1) * (size_t)h), 6);
    free(raw);
    if (zrc != Z_OK) {
        free(zbuf);
        return false;
    }
    FILE *f = fopen(path, "wb");
    if (!f) {
        free(zbuf);
        return false;
    }
    static const unsigned char sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    unsigned char ihdr[13];
    bool ok = fwrite(sig, 1, 8, f) == 8;
    png_put32(ihdr, (unsigned)w);
    png_put32(ihdr + 4, (unsigned)h);
    ihdr[8] = 8;    // bit depth
    ihdr[9] = 6;    // colour type RGBA
    ihdr[10] = 0;   // deflate
    ihdr[11] = 0;   // adaptive filtering
    ihdr[12] = 0;   // no interlace
    ok = ok && png_chunk(f, "IHDR", ihdr, sizeof ihdr);
    ok = ok && png_chunk(f, "IDAT", zbuf, (size_t)zlen);
    ok = ok && png_chunk(f, "IEND", nullptr, 0);
    free(zbuf);
    if (fclose(f) != 0) ok = false;
    if (ok)
        fprintf(stderr, "zion: snapshot png %dx%d -> %s\n", w, h, path);
    else
        fprintf(stderr, "zion: snapshot png write failed: %s\n", path);
    return ok;
}

extern "C" bool zion_render_setup(struct zion_render *z, int srcW, int srcH)
{
    if (!z || !z->ready) return false;
    z->fp.setSourceSize(srcW, srcH);
    z->tw = srcW;
    z->th = srcH;
    return true;
}

extern "C" void zion_render_set_dv(struct zion_render *z,
                                   const struct zion_dv_meta *m)
{
    if (!z || !z->ready) return;
    // Keep the raw mapping too: the feature tile needs it to compose a P5
    // frame before the models read the scene.
    z->dvMetaValid = (m && m->on) ? 1 : 0;
    if (z->dvMetaValid) z->dvMeta = *m;
    uq::FusedDv d;
    if (!m || !m->on) {
        // Both instances, or a frame without an RPU would keep composing with
        // the previous frame's mapping on the zero-copy path only.
        z->dvSaved = d;
        z->fp.setDv(d);
        if (z->zcReady) z->fpZc.setDv(d);
        return;
    }
    d.on = 1.0f;
    d.nlq = m->nlq_active ? 1.0f : 0.0f;
    int bits = m->bl_bit_depth > 0 ? m->bl_bit_depth : 10;
    d.codeScale = (float)((1 << bits) - 1) / (float)(1 << bits);
    for (int c = 0; c < 3; c++) {
        d.yccOff[c] = m->nonlinear_offset[c];
        d.pivN[c] = m->num_pivots[c];
        d.pivLo[c] = m->num_pivots[c] > 0 ? m->pivots[c][0] : 0.0f;
        d.pivHi[c] = m->num_pivots[c] > 0
                         ? m->pivots[c][m->num_pivots[c] - 1] : 1.0f;
        for (int i = 0; i < 9; i++) d.piv[c][i] = m->pivots[c][i];
        for (int i = 0; i < 8; i++)
            for (int k = 0; k < 3; k++) d.poly[c][i][k] = m->poly[c][i][k];
        for (int i = 0; i < 8; i++) {
            d.mmrOrder[c][i] = m->mmr_order[c][i];
            d.mmrConst[c][i] = m->mmr_constant[c][i];
            for (int j = 0; j < 3; j++)
                for (int k = 0; k < 7; k++)
                    d.mmrCoef[c][i][j][k] = m->mmr_coeffs[c][i][j][k];
            if (m->method[c][i] == 1) d.hasMmr = 1;
        }
        d.nlqOff[c] = m->nlq_offset[c];
        d.nlqSlope[c] = m->nlq_slope[c];
        d.nlqThr[c] = m->nlq_threshold[c];
        d.nlqMax[c] = m->nlq_max[c];
    }
    // A/B instrument: ZION_MMR=0 falls back to the polynomial path, which is
    // what the shader did before MMR existed.
    static int mmrOff = -1;
    if (mmrOff < 0) {
        const char *e = getenv("ZION_MMR");
        mmrOff = (e && e[0] == '0') ? 1 : 0;
    }
    if (mmrOff) d.hasMmr = 0;
    for (int i = 0; i < 9; i++) {
        d.ycc[i] = m->ycc_to_rgb[i];
        d.lms[i] = m->rgb_to_lms[i];
    }
    // Say once which mapping kinds the title uses, and refuse nothing silently:
// MMR is implemented, anything outside {poly, MMR} would be.
    static bool reported = false;
    if (!reported) {
        reported = true;
        for (int c = 0; c < 3; c++) {
            for (int i = 0; i < m->num_pivots[c] - 1; i++) {
                if (m->method[c][i] == 1)
                    fprintf(stderr, "zion: DV MMR segment c=%d i=%d order %d\n",
                            c, i, m->mmr_order[c][i]);
                else if (m->method[c][i] != 0)
                    fprintf(stderr, "zion: WARNING DV unknown mapping_idc %d "
                            "c=%d i=%d\n", m->method[c][i], c, i);
            }
        }
    }
    z->dvSaved = d;
    z->fp.setDv(d);
    if (z->zcReady)
        z->fpZc.setDv(d);
}

// Enhancement layer for the zero-copy path: the base frame never leaves the
// GPU, but the EL planes come out of mpv in system memory, so they are
// uploaded as before (6 MB/frame at 1080p).
extern "C" void zion_render_upload_el(struct zion_render *z, const void *elY,
                                      int elYstride, const void *elUV,
                                      int elUVstride, int elW, int elH)
{
    if (!z || !z->ready || !elY || !elUV || elW <= 0 || elH <= 0) return;
    if (elW != z->elW || elH != z->elH) {
        z->fp.setDvElSize(elW, elH);
        if (z->zcReady)
            z->fpZc.setDvElSize(elW, elH);
        z->elW = elW;
        z->elH = elH;
    }
    upload_plane(&z->texElY, elW, elH, GL_R16UI, GL_RED_INTEGER, elY,
                 elYstride, elYstride / 2);
    upload_plane(&z->texElUV, elW / 2, elH / 2, GL_RG16UI, GL_RG_INTEGER,
                 elUV, elUVstride, elUVstride / 4);
    // Integer EL: drawn as codes.
    z->elTexY = z->texElY;
    z->elTexUV = z->texElUV;
    z->elFloat = 0;
    {
        static int on = -1, n = 0;
        if (on < 0) on = getenv("ZION_ELREAD") != nullptr;
        if (on && n++ < 2) {
            plane_stats("elY up", z->texElY, 1, 0, elW, elH);
            plane_stats("elC up", z->texElUV, 1, 1, elW, elH);
        }
    }
}

// Zero-copy EL: same dmabuf treatment as the base layer — import as one R8
// image, unpack on the GPU, read as codes via *1023 in the shader.
extern "C" void zion_render_upload_el_dmabuf(struct zion_render *z, int fd,
                                             int pitch, int yOffset,
                                             int cOffset, int elW, int elH)
{
    if (!z || !z->ready || fd < 0 || pitch <= 0 || elW <= 0 || elH <= 0) return;
    if (!z->zcReady) return;    // EGL procs come up with the base import
    std::chrono::steady_clock::time_point tEl;
    if (z->gdetail) {
        glFinish();
        tEl = std::chrono::steady_clock::now();
    }

    if (!z->yuvEl.width()) {
        z->yuvEl.setChroma420(true);    // before init(): it sizes the UV plane
        if (!z->yuvEl.init(elW, elH)) return;
        z->fp.setDvElSize(elW, elH);
        if (z->zcReady) z->fpZc.setDvElSize(elW, elH);
    }

    const int rows = cOffset / pitch + elH / 2;
    if (pitch != z->elPitch || rows != z->elRows || fd != z->elFd ||
        !z->elImgTexY) {
        if (z->elImgTexY) glDeleteTextures(1, &z->elImgTexY);
        if (z->elImg != EGL_NO_IMAGE_KHR && z->eglDestroyImage_)
            z->eglDestroyImage_(eglGetCurrentDisplay(), z->elImg);
        z->elImgTexY = 0;
        EGLint attr[] = {
            EGL_LINUX_DRM_FOURCC_EXT, (EGLint)DRM_FORMAT_R8,
            EGL_WIDTH, pitch,
            EGL_HEIGHT, rows,
            EGL_DMA_BUF_PLANE0_FD_EXT, fd,
            EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
            EGL_DMA_BUF_PLANE0_PITCH_EXT, pitch,
            EGL_NONE,
        };
        z->elImg = z->eglCreateImage_(eglGetCurrentDisplay(), EGL_NO_CONTEXT,
                                      EGL_LINUX_DMA_BUF_EXT, nullptr, attr);
        if (z->elImg == EGL_NO_IMAGE_KHR) {
            static int w = 0;
            if (w++ < 3) fprintf(stderr, "zion: EL eglCreateImage failed\n");
            return;
        }
        glGenTextures(1, &z->elImgTexY);
        glBindTexture(GL_TEXTURE_2D, z->elImgTexY);
        z->eglTargetTex_(GL_TEXTURE_2D, z->elImg);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        z->elPitch = pitch;
        z->elRows = rows;
        z->elFd = fd;
        static int once = 0;
        if (once++ < 2)
            fprintf(stderr, "zion: EL import %dx%d pitch=%d rows=%d\n",
                    elW, elH, pitch, rows);
    }

    z->prof.cpuBegin(uq::P_EL);
    z->prof.elBegin();
    z->yuvEl.unpack(z->elImgTexY, z->elPitch,
                    cOffset / pitch, yOffset / pitch);
    z->prof.elEnd();
    z->prof.cpuEnd(uq::P_EL);
    if (z->gdetail) {
        glFinish();
        z->msEl += std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - tEl).count();
    }
    z->elTexY = z->yuvEl.yTexture();
    z->elTexUV = z->yuvEl.uvTexture();
    z->elFloat = 1;
    {
        static int calls = 0, on = -1;
        if (on < 0) on = getenv("ZION_DVPROBE") != nullptr;
        if (on && (calls < 6 || calls % 30 == 0))
            fprintf(stderr, "zion: EL dmabuf #%d fd=%d pitch=%d y=%d c=%d "
                    "%dx%d tex=%u\n", calls, fd, pitch, yOffset, cOffset,
                    elW, elH, z->elTexY);
        calls++;
    }
    {
        static int on = -1, n = 0;
        if (on < 0) on = getenv("ZION_ELREAD") != nullptr;
        if (on && n++ < 2) {
            plane_stats("elY zc", z->elTexY, 0, 0, elW, elH);
            plane_stats("elC zc", z->elTexUV, 0, 1, elW, elH);
        }
    }
}

// ---------------------------------------------------------------------------
// Instrument (ZION_ELREAD=1): exact statistics of an EL/BL plane, read back on
// the CPU. A rendered picture is the wrong instrument here — gain, channel order
// and 8-bit quantization all lie — so the plane is resampled into a small RGBA8
// target with a known mapping (10-bit code / 1023) and the bytes are counted in
// C. kind: 0 = float R16F, 1 = integer R16UI. which: 0 = Y, 1 = UV.
static void plane_stats(const char *tag, GLuint tex, int kind, int which,
                        int w, int h)
{
    enum { N = 64 };
    static GLuint prog[2] = {0, 0}, fbo = 0, rbo = 0;
    auto mk = [](GLenum t, const char *s) {
        GLuint id = glCreateShader(t);
        glShaderSource(id, 1, &s, nullptr);
        glCompileShader(id);
        return id;
    };
    const char *vs =
        "#version 300 es\nout vec2 v_uv;\n"
        "void main(){ vec2 p = vec2(float((gl_VertexID<<1)&2),"
        " float(gl_VertexID&2)); v_uv = p;"
        " gl_Position = vec4(p*2.0-1.0, 0.0, 1.0); }\n";
    const char *fsF =
        "#version 300 es\nprecision highp float;\n"
        "uniform sampler2D uT; uniform vec2 uSize; uniform int uWhich;"
        " in vec2 v_uv; out vec4 frag;\n"
        "void main(){\n"
        "  ivec2 e = ivec2(clamp(floor(v_uv * uSize), vec2(0.0), uSize - 1.0));\n"
        "  vec4 c = (uWhich == 0) ? texelFetch(uT, e, 0)\n"
        "                         : texelFetch(uT, ivec2(e.x >> 1, e.y), 0);\n"
        "  frag = vec4(c.r, c.g, 0.0, 1.0);\n"
        "}\n";
    const char *fsI =
        "#version 300 es\nprecision highp float;\nprecision highp int;\n"
        "uniform usampler2D uT; uniform vec2 uSize; uniform int uWhich;"
        " in vec2 v_uv; out vec4 frag;\n"
        "void main(){\n"
        "  ivec2 e = ivec2(clamp(floor(v_uv * uSize), vec2(0.0), uSize - 1.0));\n"
        "  uvec4 c = (uWhich == 0) ? texelFetch(uT, e, 0)\n"
        "                          : texelFetch(uT, ivec2(e.x >> 1, e.y >> 1), 0);\n"
        "  frag = vec4(float(c.r >> 6u) / 1023.0, float(c.g >> 6u) / 1023.0,\n"
        "              0.0, 1.0);\n"
        "}\n";
    if (!prog[kind]) {
        prog[kind] = glCreateProgram();
        glAttachShader(prog[kind], mk(GL_VERTEX_SHADER, vs));
        glAttachShader(prog[kind], mk(GL_FRAGMENT_SHADER, kind ? fsI : fsF));
        glLinkProgram(prog[kind]);
        GLint ok = 0;
        glGetProgramiv(prog[kind], GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[1024];
            glGetProgramInfoLog(prog[kind], sizeof log, nullptr, log);
            fprintf(stderr, "zion: plane stats link: %s\n", log);
            return;
        }
    }
    if (!fbo) {
        GLuint t = 0;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, N, N, 0, GL_RGBA,
                     GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, t, 0);
        rbo = t;
    }
    while (glGetError() != GL_NO_ERROR) {}
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, N, N);
    glUseProgram(prog[kind]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glUniform1i(glGetUniformLocation(prog[kind], "uT"), 0);
    glUniform2f(glGetUniformLocation(prog[kind], "uSize"), (float)w, (float)h);
    glUniform1i(glGetUniformLocation(prog[kind], "uWhich"), which);
    glDisable(GL_BLEND);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    unsigned char px[N * N * 4];
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, N, N, GL_RGBA, GL_UNSIGNED_BYTE, px);
    GLenum err = glGetError();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    long s0 = 0, s1 = 0; int lo0 = 255, hi0 = 0, lo1 = 255, hi1 = 0;
    for (int i = 0; i < N * N; i++) {
        int a = px[i * 4], b = px[i * 4 + 1];
        s0 += a; s1 += b;
        if (a < lo0) lo0 = a;
        if (a > hi0) hi0 = a;
        if (b < lo1) lo1 = b;
        if (b > hi1) hi1 = b;
    }
    const double n = (double)(N * N);
    fprintf(stderr,
            "zion[%s]: tex=%u kind=%s which=%d %.2f/%.2f/%.2f  "
            "R mean=%.1f(%.0f code) min=%d max=%d  G mean=%.1f(%.0f code) "
            "min=%d max=%d  glerr=0x%x\n",
            tag, tex, kind ? "uint" : "float", which, (double)w, (double)h,
            0.0, s0 / n, s0 / n * 1023.0 / 255.0, lo0, hi0,
            s1 / n, s1 / n * 1023.0 / 255.0, lo1, hi1, err);
}

// Scene statistics for this frame: queue the tile + readback, harvest the
// previous one. `uintPlanes` selects the shader variant (P010 upload vs the
// zero-copy float planes); the first call decides, and a change re-inits.
static void prepare_auto_models(struct zion_render *z)
{
    if (!z->autoOn || !z->haveTone || z->autoModelsTried) return;
    z->autoModelsTried = true;
    if (!z->autoGrade.load(uq::AutoGrade::defaultDir())) {
        fprintf(stderr, "zion: AUTO grade UNAVAILABLE (models missing) "
                        "— grade disabled\n");
        z->autoOn = false;
        uq::FusedGrade off = z->gradeSaved;
        off.on = 0.0f;
        push_grade(z, off);
    }
}

static void run_features(struct zion_render *z, GLuint yTex, GLuint uvTex,
                         int flipY, bool uintPlanes, int srcW, int srcH)
{
    if (!z->featOn) return;
    if (!z->feats.ready() || z->featUint != (uintPlanes ? 1 : 0)) {
        z->feats.shutdown();
        if (!z->feats.init(uintPlanes)) {
            fprintf(stderr, "zion: scene statistics unavailable\n");
            z->featOn = false;
            return;
        }
        z->featUint = uintPlanes ? 1 : 0;
    }
    z->prof.cpuBegin(uq::P_FEAT_SUBMIT);
    z->prof.gpuBegin(uq::P_FEAT_SUBMIT);
    // DV P5: the plane is IPTPQc2, not PQ. Feed the tile the SAME compose the
    // fused pass applies, so the grade models measure the picture they were
    // trained on. HDR10/P7/P8 leave this null (their plane is already PQ).
    uq::DvTile dvt{};
    const uq::DvTile *dvp = nullptr;
    if (z->dvProfile == 5 && z->dvMetaValid && z->dvSaved.on > 0.5f) {
        const uq::FusedDv &d = z->dvSaved;
        dvt.codeScale = d.codeScale;
        for (int c = 0; c < 3; c++) {
            dvt.pivN[c] = d.pivN[c];
            dvt.pivLo[c] = d.pivLo[c];
            dvt.pivHi[c] = d.pivHi[c];
            dvt.yccOff[c] = d.yccOff[c];
            for (int i = 0; i < 9; i++) dvt.piv[c][i] = d.piv[c][i];
            for (int i = 0; i < 8; i++)
                for (int k = 0; k < 3; k++) dvt.poly[c][i][k] = d.poly[c][i][k];
        }
        for (int i = 0; i < 9; i++) {
            dvt.ycc[i] = d.ycc[i];
            dvt.lms[i] = d.lms[i];
        }
        dvp = &dvt;
    }
    z->feats.submit(yTex, uvTex, flipY, MLLumaDomain::PQ, srcW, srcH, dvp);
    z->prof.gpuEnd(uq::P_FEAT_SUBMIT);
    z->prof.cpuEnd(uq::P_FEAT_SUBMIT);
    z->prof.cpuBegin(uq::P_FEAT_CPU);
    const bool featPolled = z->feats.poll(z->featNow);
    z->prof.cpuEnd(uq::P_FEAT_CPU);
    if (featPolled) {
        // Bar policy runs on every published vector, independent of the grade:
        // NLS needs it even when the grade is off.
        //
        // EXCEPT when a caption is sitting in a bar. The strict content bounds
        // count it as picture, which walks the active rect down into the bar and
        // hands the warp a rect that includes the caption — measured: with a
        // caption pinned into the bottom bar the low-end bar count goes 18 -> 0
        // and the warp's ratio goes 1.0078 -> 1.1758, i.e. the picture visibly
        // slides and stretches. The reading is SKIPPED rather than corrected, so
        // the rect simply keeps the last value taken from a clean frame; nothing
        // that is working today is redefined. The window ages normally, so a
        // long caption-heavy stretch cannot freeze the policy: the next clean
        // frame is read as usual, and the union re-adopts at the next window.
        if (z->featNow.subBot < 0) {
            float rect[4];
            const float prev[4] = {z->activeRect[0], z->activeRect[1],
                                   z->activeRect[2], z->activeRect[3]};
            z->barGate.update(z->featNow.bars, rect);
            z->activeFrame = z->featNow.frames;
            for (int i = 0; i < 4; i++) z->activeRect[i] = rect[i];
            // Say it when it moves: the whole point of the window is that this
            // is rare. (x1000 for the exact grid fractions.)
            bool moved = false;
            for (int i = 0; i < 4; i++)
                if (fabsf(prev[i] - rect[i]) > 0.0005f) moved = true;
            if (moved) {
                static int logs = 0;
                if (logs++ < 60)
                    fprintf(stderr,
                            "zionactive f=%u l=%.4f b=%.4f r=%.4f t=%.4f "
                            "armed=%d\n", z->activeFrame, rect[0], rect[1],
                            rect[2], rect[3], z->barGate.armed ? 1 : 0);
            }
        } else {
            z->barGate.ageWindow();
        }
        // A new scene reading: re-predict the grade. Cheap (three tree walks),
        // once per frame at most, and only when the vector actually changed.
        if (z->autoOn && z->haveTone) {
            prepare_auto_models(z);
            if (z->autoOn) {
                static int cutLog = 0, logCap = -1;
                if (logCap < 0)
                    logCap = getenv("ZION_AUTO_LOG_ALL") ? 20000 : 400;
                uq::AutoGradeParams ap = z->autoGrade.update(
                    z->featNow.feat, ML_FEATURE_DIM, z->featNow.activeFrac,
                    z->featNow.meanNits, z->featNow.peakP995);
                uq::FusedGrade g = z->gradeSaved;
                g.on = g.on > 0.5f ? 1.0f : 0.0f;
                if (g.on > 0.5f) {
                    g.g = ap.gamma;
                    g.R = ap.rolloff;
                    g.toe = ap.shadow;
                    g.guard = ap.guard;
                }
                push_grade(z, g);
                z->autoFeatFrame = z->featNow.frames;
                z->gradeNow[0] = g.g;
                z->gradeNow[1] = g.R;
                z->gradeNow[2] = g.toe;
                z->gradeNow[3] = g.guard;
                z->gradeNowOn = (g.on > 0.5f && !z->gradeBypass) ? 1 : 0;
                if (cutLog < logCap) {
                    cutLog++;
                    fprintf(stderr, "zionauto f=%u l1=%.4f g=%.4f R=%.4f "
                            "toe=%.4f guard=%.3f cut=%d\n", z->featNow.frames,
                            z->featNow.feat[0], g.g, g.R, g.toe, g.guard,
                            z->autoGrade.cutLast() ? 1 : 0);
                }
            }
        }
    }
}

// The float-plane fused pass is shared by the zero-copy path and capture
// ingest. It is built ONCE and its parameters replayed: a lazily built pass
// misses every uniform uploaded before it existed (uSdrNits = 0 divided the
// whole image to black).
static bool init_float_pass(struct zion_render *z, int srcW, int srcH,
                            bool capture = false)
{
    if (z->fpFloatReady) return true;
    { std::string s = fused_source(false, capture); if (!z->fpZc.init(s.c_str(), capture)) return false; }
    z->fpZc.setAnalyticPq(analytic_pq());
    // Replay a grid chosen before this instance existed (the UI may have moved
    // the row during the UI phase; the pass is created on the first frame).
    if (z->gradeLutWanted >= 0) z->fpZc.setGradeLutN(z->gradeLutWanted);
    z->fpZc.setSourceSize(srcW, srcH);
    z->fpZc.setRgbInput(false, false);
    if (z->haveTone) {
        z->fpZc.setTone(z->toneSaved);
        z->fpZc.setGrade(pushed_grade(z, z->gradeSaved));
    }
    z->fpZc.setDv(z->dvSaved);
    z->fpZc.setSdrSource(z->srcSdr != 0);
    z->fpFloatReady = true;
    return true;
}

// ---------------------------------------------------------------------------
// Shared tail of both ingest paths: fused -> A (source-res FBO) -> [MC] ->
// [deband / dither] -> panel, or straight to the panel when no post stage is on.
//
// srcFlip is the value the DIRECT path needs for this input family (the P010
// upload and the top-down dmabuf disagree about it). The post chain stores into
// an FBO the deband pass samples with its own flip, so its storage flip is the
// same as the direct path or the inverse of it — ZION_POST_FLIP picks which.
//
// Both paths MUST come through here: the zero-copy path used to draw straight
// to the panel and silently ignored the whole post chain.
//
// "The panel" is either the caller's default framebuffer (a swapchain) or, when
// the KMS presenter is active, a buffer this library owns and flips itself.
static void bind_panel(struct zion_render *z) {
    glBindFramebuffer(GL_FRAMEBUFFER, z->kms.ready() ? z->kms.frameFbo() : 0);
}

static void present_impl(struct zion_render *z, uq::FusedPass &fp,
                    GLuint yTex, GLuint uvTex, GLuint elY, GLuint elUV,
                    int srcW, int srcH, int outW, int outH,
                    int vpX, int vpY, int vpW, int vpH,
                    int srcFlip)
{
    using clk = std::chrono::steady_clock;
    auto since = [](clk::time_point t) {
        return std::chrono::duration<double, std::milli>(clk::now() - t).count();
    };
    clk::time_point tf, tp;
    if (z->gdetail) { glFinish(); tf = clk::now(); }

    const bool anyPost = z->post.ditherOn || z->post.debandOn ||
                         z->post.mcOn || z->post.nlsOn;
    glDisable(GL_SCISSOR_TEST);
    fp.setElFloat(z->elFloat);

    // POST FIELD (post_field.h): deband + cheap MC as half-res fields applied
    // inside this pass. `useField` means no full-resolution deband pass is
    // needed, which is what lets the fused NLS path carry them.
    const bool wantNls = z->post.nlsOn && z->barGate.armed;
    const bool useField = z->fieldWanted && z->debandIterations == 1 && !z->post.mcOn &&
                          (z->post.debandOn || z->post.ditherOn ||
                           z->post.debandMcOn);
    // Build the fields for the flip this draw will use. The proxy samples the
    // source exactly as the fused pass does, so the field is indexed by the
    // fused pass's own data coordinate (uv2), warp included.
    auto arm_field = [&](int flip) {
        if (!useField) {
            fp.setPost(0, 0.0f, 0.0f, z->post.clock);
            return;
        }
        const float grain = z->post.ditherOn ? z->post.ditherGrain
                                             : z->post.debandGrain;
        if (z->capKind >= 0 && !z->post.debandOn && !z->post.debandMcOn) {
            fp.setPost(0, 0.0f, grain, z->post.clock);
            return;
        }
        const bool wantUint = z->inUint != 0;
        if (!z->postField.ready() || z->fieldUint != (wantUint ? 1 : 0)) {
            z->postField.shutdown();
            if (!z->postField.init(wantUint, z->capKind >= 0)) {
                fprintf(stderr, "zion: post fields unavailable\n");
                z->fieldWanted = false;
                fp.setPost(0, 0.0f, 0.0f, z->post.clock);
                return;
            }
            z->fieldUint = wantUint ? 1 : 0;
        }
        uq::PostFieldCfg c;
        c.threshold = z->post.debandThreshold;
        c.range = z->post.debandRange > 0.0f ? z->post.debandRange : 12.0f;
        c.taps = z->debandTaps;
        c.debandOn = z->post.debandOn ? 1 : 0;
        c.clock = z->post.clock;
        c.mcOn = z->post.debandMcOn;
        c.mcStrength = z->post.mcStrength;
        c.mcZoneLo = z->post.mcZoneLo;
        c.mcRatioCap = z->post.mcRatioCap;
        if (z->haveTone) {
            c.curveOn = z->toneSaved.curveOn;
            c.sdrNits = z->toneSaved.sdrNits;
            c.exposure = z->toneSaved.exposure;
        }
        c.hableInv = fp.hableInv();
        c.sdrIn = z->srcSdr;
        c.mlOn = z->gradeSaved.on > 0.5f ? 1 : 0;
        c.mlG = z->gradeSaved.g;
        c.mlS = z->gradeSaved.S;
        c.mlR = z->gradeSaved.R;
        c.mlToe = z->gradeSaved.toe;
        c.mlKnee = z->gradeSaved.knee;
        c.mlGuard = z->gradeSaved.guard;
        c.mlHiKnee = z->gradeSaved.hiKnee;
        c.mlBlackFloor = z->gradeSaved.blackFloor;
        z->prof.cpuBegin(uq::P_FIELD);
        z->prof.gpuBegin(uq::P_FIELD);
        z->postField.build(z->inRgbTex ? 0 : yTex, z->inRgbTex, srcW, srcH,
                           flip, c);
        z->prof.gpuEnd(uq::P_FIELD);
        z->prof.cpuEnd(uq::P_FIELD);
        // Dither IS deband at threshold 0 (MPC-BE): smoothing off, grain kept.
        const float thr = z->post.debandOn
                              ? z->post.debandThreshold * 0.00006103515625f
                              : 0.0f;
        fp.setPost(z->postField.tex(), thr, grain, z->post.clock);
    };

    const bool smallVp = vpW < 16 || vpH < 16;
    if (!anyPost || smallVp || (useField && !wantNls)) {
        // Pre-library path: fused straight into the swapchain FBO. With fields
        // and no NLS this is also the leanest route: one pass, no intermediate.
        bind_panel(z);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glViewport(vpX, vpY, vpW, vpH);
        fp.setFlipY(srcFlip);
        arm_field(srcFlip);
        z->prof.gpuBegin(uq::P_FUSED);
        fp.draw(yTex, uvTex, elY, elUV);
        z->prof.gpuEnd(uq::P_FUSED);
        if (z->gdetail) {
            glFinish();
            z->msFused += since(tf);
            z->msPost += 0.0;
        }
        return;
    }

    // ---- FUSED NLS: one pass, no intermediate -------------------------------
    // The two-pass chain shades a source-resolution intermediate (8.3 MP at 4K)
    // and then the warp shades the panel (4.95 MP): 3.6x the output's pixels,
    // measured as ~34 points of GPU load. Here the fused pass IS the warp — it
    // draws into the panel and maps each output pixel to its source sample with
    // the same geometry. ZION_NLS_FUSE=0 keeps the two-pass chain for an A/B.
    static int nlsFuse = -1;
    if (nlsFuse < 0) {
        const char *e = getenv("ZION_NLS_FUSE");
        nlsFuse = (e && e[0] == '0') ? 0 : 1;
    }
    const bool wantNlsFused = wantNls;
    // The fused pass can carry the warp. Anything else in the post chain needs
    // the two-pass chain — except the deband/dither/debandMc trio, which now
    // rides INSIDE this pass as the half-res fields (useField).
    const bool postBusy =
        z->post.mcOn ||
        ((z->post.debandOn || z->post.ditherOn) && !useField);
    if (nlsFuse && wantNlsFused && !postBusy) {
        uq::NlsSettings ns;
        ns.axis = z->post.nlsAxis ? z->post.nlsAxis : 1;
        ns.split = z->post.nlsSplit;
        ns.maxStretch = z->post.nlsMaxStretch > 0.0f ? z->post.nlsMaxStretch
                                                     : 1.4f;
        ns.barFill = z->post.nlsBarFill;
        ns.strength = z->post.nlsStrength;
        ns.center = z->post.nlsCenter;
        ns.curve = z->post.nlsCurve;
        float out[4] = {0, 0, 1, 1}, ratio[2] = {1, 1};
        uq::ComputeNlsGeometry(ns, out, ratio, z->activeRect, outW, outH, srcW,
                               srcH);
        z->nlsOutSaved[0] = out[0]; z->nlsOutSaved[1] = out[1];
        z->nlsOutSaved[2] = out[2]; z->nlsOutSaved[3] = out[3];
        z->nlsRatioSaved[0] = ratio[0]; z->nlsRatioSaved[1] = ratio[1];
        uq::FusedPass::NlsMap m;
        m.on = 1;
        for (int i = 0; i < 4; i++) m.active[i] = z->activeRect[i];
        m.out[0] = out[0]; m.out[1] = out[1]; m.out[2] = out[2]; m.out[3] = out[3];
        m.ratio[0] = ratio[0]; m.ratio[1] = ratio[1];
        m.crop[0] = z->nlsCropX; m.crop[1] = z->nlsCropY;
        m.strength = ns.strength;
        m.center = ns.center;
        m.curve = ns.curve;
        fp.setNlsMap(m);
        {
            static int once = 0;
            if (once++ < 3)
                fprintf(stderr,
                        "zion: NLS FUSED into the tone map (no intermediate): "
                        "active %.3f,%.3f..%.3f,%.3f out %.3f,%.3f..%.3f,%.3f "
                        "ratio %.4f/%.4f panel %dx%d\n", m.active[0], m.active[1],
                        m.active[2], m.active[3], m.out[0], m.out[1], m.out[2],
                        m.out[3], m.ratio[0], m.ratio[1], outW, outH);
        }
        bind_panel(z);
        glViewport(0, 0, outW, outH);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        // Same storage flip the intermediate used, or the warped sample lands
        // mirrored.
        static int nlsFuseFlip = -1;
        if (nlsFuseFlip < 0) {
            const char *e = getenv("ZION_POST_FLIP");
            const int postFlip = (e && e[0] == '0') ? 0 : 1;
            nlsFuseFlip = postFlip ? 1 : 0;
        }
        fp.setFlipY(nlsFuseFlip ? !srcFlip : srcFlip);
        arm_field(nlsFuseFlip ? !srcFlip : srcFlip);
        z->prof.gpuBegin(uq::P_FUSED);
        fp.draw(yTex, uvTex, elY, elUV);
        z->prof.gpuEnd(uq::P_FUSED);
        fp.clearNlsMap();
        if (z->gdetail) { glFinish(); z->msFused += since(tf); }
        return;
    }

    // Post path: the image area is the SOURCE size, not the panel-fit rect:
    // NLS will map source -> panel later, and the product requires the picture
    // to be processed at source resolution. The present scales A into the
    // viewport (vp rect) with the deband pass's bilinear tap.
    if (z->sdrW != srcW || z->sdrH != srcH || !z->sdr.ready()) {
        z->sdr.ensure(srcW, srcH);
        z->sdrW = srcW;
        z->sdrH = srcH;
        fprintf(stderr, "zion: post targets %dx%d (source)\n", srcW, srcH);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, z->sdr.fboA());
    glViewport(0, 0, srcW, srcH);
    static int postFlip = -1;
    if (postFlip < 0) {
        const char *e = getenv("ZION_POST_FLIP");
        // 1 (the default) is the upright orientation, verified by capture:
        // flip 0 renders the image inverted.
        postFlip = (e && e[0] == '0') ? 0 : 1;
    }
    fp.setFlipY(postFlip ? srcFlip : !srcFlip);
    arm_field(postFlip ? srcFlip : !srcFlip);
    z->prof.gpuBegin(uq::P_FUSED);
    fp.draw(yTex, uvTex, elY, elUV);
    z->prof.gpuEnd(uq::P_FUSED);
    if (z->gdetail) { glFinish(); z->msFused += since(tf); tp = clk::now(); }
    GLuint src = z->sdr.texA();

    if (z->post.mcOn) {
        if (!z->mc.ready() && !z->mc.init(nullptr))
            z->post.mcOn = 0;
        else {
            glBindFramebuffer(GL_FRAMEBUFFER, z->sdr.fboB());
            glViewport(0, 0, srcW, srcH);
            uq::McParams mp;
            mp.strength = z->post.mcStrength;
            mp.zoneLo = z->post.mcZoneLo;
            mp.ratioCap = z->post.mcRatioCap;
            z->prof.gpuBegin(uq::P_POST);
            z->mc.draw(src, fp.lutEotf(), fp.lutEnc(), srcW, srcH, mp);
            z->prof.gpuEnd(uq::P_POST);
            src = z->sdr.texB();
        }
    }

    bind_panel(z);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    // ---- NLS: the warp OWNS the panel rect ---------------------------------
    // The two-pass fallback (ZION_NLS_FUSE=0). In the default fused path this
    // branch is not reached: the fused pass already drew the warp.
    if (wantNls) {
        uq::NlsDrawParams np;
        // Source active rect from the bar gate (bottom-up UV, already what the
        // shader wants). Not armed / no reading -> the whole frame.
        for (int i = 0; i < 4; i++) np.active[i] = z->activeRect[i];
        // Keep the bilinear taps off the encoded bars by a source pixel.
        np.insetX = srcW > 0 ? 1.0f / (float)srcW : 0.0f;
        np.insetY = srcH > 0 ? 1.0f / (float)srcH : 0.0f;
        uq::NlsSettings ns;
        ns.axis = z->post.nlsAxis ? z->post.nlsAxis : 1;
        ns.split = z->post.nlsSplit;
        ns.maxStretch = z->post.nlsMaxStretch > 0.0f ? z->post.nlsMaxStretch
                                                     : 1.4f;
        ns.barFill = z->post.nlsBarFill;
        ns.strength = z->post.nlsStrength;
        ns.center = z->post.nlsCenter;
        ns.curve = z->post.nlsCurve;
        float out[4] = {0, 0, 1, 1}, ratio[2] = {1, 1};
        uq::ComputeNlsGeometry(ns, out, ratio, np.active, outW, outH, srcW,
                               srcH);
        np.out[0] = out[0]; np.out[1] = out[1];
        np.out[2] = out[2]; np.out[3] = out[3];
        np.ratio[0] = ratio[0]; np.ratio[1] = ratio[1];
        z->nlsOutSaved[0] = out[0]; z->nlsOutSaved[1] = out[1];
        z->nlsOutSaved[2] = out[2]; z->nlsOutSaved[3] = out[3];
        z->nlsRatioSaved[0] = ratio[0]; z->nlsRatioSaved[1] = ratio[1];
        np.strength = ns.strength;
        np.center = ns.center;
        np.curve = ns.curve;
        np.crop[0] = z->nlsCropX;
        np.crop[1] = z->nlsCropY;

        GLuint warp = src;
        // With the fields the deband/dither already happened in the fused draw,
        // so the warp samples the intermediate as-is.
        bool wantDeband = (z->post.debandOn || z->post.ditherOn) && !useField;
        if (wantDeband) {
            if (!z->deband.ready() && !z->deband.init(nullptr)) {
                wantDeband = false;
            } else {
                uq::DebandParams dp;
                dp.clock = z->post.clock;
                dp.iterations = z->debandIterations;
                dp.threshold = z->post.debandOn ? z->post.debandThreshold : 0.0f;
                dp.range = z->post.debandRange > 0.0f ? z->post.debandRange
                                                     : 12.0f;
                dp.grain = z->post.ditherOn ? z->post.ditherGrain
                                            : z->post.debandGrain;
                // The cheap MC fused into the deband (MPC-BE's own); the VP
                // profile runs it, the player does not.
                dp.mcOn = z->post.debandMcOn ? 1.0f : 0.0f;
                dp.mcStrength = z->post.mcStrength;
                dp.mcZoneLo = z->post.mcZoneLo;
                dp.mcRatioCap = z->post.mcRatioCap;
                dp.taps = z->debandTaps;
                glBindFramebuffer(GL_FRAMEBUFFER, z->sdr.fboC());
                glViewport(0, 0, srcW, srcH);
                z->prof.gpuBegin(uq::P_POST);
                z->deband.draw(src, srcW, srcH, dp, 0);
                z->prof.gpuEnd(uq::P_POST);
                warp = z->sdr.texC();
            }
        }
        if (!z->nls.ready() && !z->nls.init(nullptr)) {
            z->post.nlsOn = 0;      // fall through to the plain present next frame
        } else {
            static int once = 0;
            if (once++ < 8)
                fprintf(stderr,
                        "zion: NLS out %.3f,%.3f..%.3f,%.3f ratio %.4f/%.4f "
                        "active %.3f,%.3f..%.3f,%.3f panel %dx%d\n", np.out[0],
                        np.out[1], np.out[2], np.out[3], np.ratio[0],
                        np.ratio[1], np.active[0], np.active[1], np.active[2],
                        np.active[3], outW, outH);
            bind_panel(z);
            glViewport(0, 0, outW, outH);
            z->prof.gpuBegin(uq::P_POST);
            z->nls.draw(warp, np);
            // The bars are gone now; anything mpv rendered into one is still
            // in the source texture. Blend it back, over the warp, so the
            // glyphs keep their shape.
            if (z->subsOn && np.active[1] > 0.0f) {
                if (z->subs.ready() || z->subs.init())
                    z->subs.draw(warp, np.active[1], srcW, srcH, outW, outH,
                                 z->subsLo, z->subsHi, z->subsMargin, false);
            }
            z->prof.gpuEnd(uq::P_POST);
            if (z->gdetail) { glFinish(); z->msPost += since(tp); }
            return;
        }
    }

    glViewport(vpX, vpY, vpW, vpH);
    if (!z->deband.ready() && !z->deband.init(nullptr)) {
        // No deband pass: fall back to the direct draw so the frame shows.
        fp.setFlipY(srcFlip);
        z->prof.gpuBegin(uq::P_FUSED);
        fp.draw(yTex, uvTex, elY, elUV);
        z->prof.gpuEnd(uq::P_FUSED);
    } else {
        uq::DebandParams dp;
        dp.clock = z->post.clock;
        dp.iterations = z->debandIterations;
        // Dither = deband at threshold 0: smoothing off, grain kept.
        dp.threshold = z->post.debandOn ? z->post.debandThreshold : 0.0f;
        dp.range = z->post.debandRange > 0.0f ? z->post.debandRange : 12.0f;
        dp.grain = z->post.ditherOn ? z->post.ditherGrain
                                    : z->post.debandGrain;
        dp.mcOn = z->post.debandMcOn ? 1.0f : 0.0f;
        dp.mcStrength = z->post.mcStrength;
        dp.mcZoneLo = z->post.mcZoneLo;
        dp.mcRatioCap = z->post.mcRatioCap;
        dp.taps = z->debandTaps;
        if (useField) {
            // The fields already ran inside the fused draw; this pass is now
            // only the source -> panel scaler, so it must not apply them twice.
            dp.threshold = 0.0f;
            dp.grain = 0.0f;
            dp.mcOn = 0.0f;
        }
        // srcW/srcH give the texel step; the viewport above does the
        // source -> panel scaling when NLS is off.
        z->prof.gpuBegin(uq::P_POST);
        z->deband.draw(src, srcW, srcH, dp, 0);
        z->prof.gpuEnd(uq::P_POST);
    }
    if (z->gdetail) { glFinish(); z->msPost += since(tp); }
}

// The frame entry point every ingress uses. With the KMS presenter active the
// panel is the presenter's mode — not whatever the caller was told — and the
// buffer is flipped here, so the caller must not also present.
static bool present(struct zion_render *z, uq::FusedPass &fp, GLuint yTex,
                    GLuint uvTex, GLuint elY, GLuint elUV, int srcW, int srcH,
                    int outW, int outH, int vpX, int vpY, int vpW, int vpH,
                    int srcFlip)
{
    // A display-target change applies before this frame is drawn.
    poll_display_ctl(z);
    // The work window starts AFTER beginFrame(): that call reaps the previous
// flip, and the wait it does is the display cadence, not this frame's cost.
    // Measured this way the number moves when a stage is toggled; the
    // GTIME frame time does not.
    using wclk = std::chrono::steady_clock;
    wclk::time_point wt0;
    const bool workTimed = z->kms.ready();
    if (z->kms.ready()) {
        if (!z->kms.beginFrame()) return false;
        if (workTimed) wt0 = wclk::now();
        outW = z->kms.width();
        outH = z->kms.height();
        vpW = outW;
        vpH = outH;
        if (srcW > 0 && srcH > 0) {
            const double ar = (double)srcW / (double)srcH;
            if (outW / (double)outH > ar) vpW = (int)(vpH * ar + 0.5);
            else vpH = (int)(vpW / ar + 0.5);
        }
        vpX = (outW - vpW) / 2;
        vpY = (outH - vpH) / 2;
        // A GL FBO's row 0 is the scanout buffer's first row, which is the TOP;
        // the swapchain this path was written against is bottom-up. Flip the
        // source unless ZION_KMS_FLIP=0 says otherwise (one-run switch).
        static int kmsFlip = -1;
        if (kmsFlip < 0) {
            const char *e = getenv("ZION_KMS_FLIP");
            kmsFlip = (e && e[0] == '0') ? 0 : 1;
        }
        if (kmsFlip) srcFlip = !srcFlip;
    }
    present_impl(z, fp, yTex, uvTex, elY, elUV, srcW, srcH, outW, outH, vpX, vpY,
                 vpW, vpH, srcFlip);
    // Subtitles and any other VO-drawn overlay, blended over the picture in the
    // panel target before it is flipped.
    if (z->ovl.count() > 0) {
        bind_panel(z);
        glViewport(0, 0, outW, outH);
        z->prof.cpuBegin(uq::P_OVERLAY);
        z->prof.gpuBegin(uq::P_OVERLAY);
        // A KMS scanout buffer is top-down; a swapchain surface is not. The
        // reference white is the one this frame's tone map used, so a subtitle
        // lands at the same white as the picture.
        z->ovl.draw(outW, outH, z->kms.ready() ? 1 : 0,
                    z->haveTone ? z->toneSaved.refWhite : 203.0f);
        z->prof.gpuEnd(uq::P_OVERLAY);
        z->prof.cpuEnd(uq::P_OVERLAY);
    }
    z->ovl.reset();
    bool shown = true;
    if (z->kms.ready()) {
        // Dumb buffers carry no implicit fences, so the flip must not overtake
        // the draw.
        z->prof.cpuBegin(uq::P_FINISH);
        glFinish();
        if (workTimed) {
            const double wms =
                std::chrono::duration<double, std::milli>(wclk::now() - wt0)
                    .count();
            z->workSum += wms;
            if (++z->workN % 30 == 0) {
                z->gpuWorkMsLast = (float)(z->workSum / 30.0);
                z->workSum = 0.0;
            }
        }
        z->prof.cpuEnd(uq::P_FINISH);
        z->prof.cpuBegin(uq::P_FLIP);
        shown = z->kms.endFrame();
        z->prof.cpuEnd(uq::P_FLIP);
    }
    z->prof.tags(z->post.nlsOn && z->barGate.armed, z->fieldWanted, z->featOn,
                 z->zcReady);
    return shown;
}

// RGB ingress: the in-process player hands us a source-domain F16 texture.
static bool init_rgb_pass(struct zion_render *z, int srcW, int srcH, int sdr)
{
    if (z->fpRgbReady) return true;
    { std::string s = fused_source(false); if (!z->fpRgb.init(s.c_str())) return false; }
    z->fpRgb.setAnalyticPq(analytic_pq());
    if (z->gradeLutWanted >= 0) z->fpRgb.setGradeLutN(z->gradeLutWanted);
    z->fpRgb.setSourceSize(srcW, srcH);
    z->fpRgb.setRgbInput(true, sdr != 0);
    if (z->haveTone) {
        z->fpRgb.setTone(z->toneSaved);
        z->fpRgb.setGrade(pushed_grade(z, z->gradeSaved));
    }
    z->fpRgb.setDv(z->dvSaved);
    z->fpRgb.setSdrSource(z->srcSdr != 0);
    z->fpRgbReady = true;
    return true;
}

extern "C" void zion_render_frame_rgb(struct zion_render *z, unsigned tex,
                                      int sdrEncoded, int srcW, int srcH,
                                      int outW, int outH, int vpX, int vpY,
                                      int vpW, int vpH, int flipY)
{
    if (!z || !z->ready || !tex || srcW <= 0 || srcH <= 0) return;
    if (!init_rgb_pass(z, srcW, srcH, sdrEncoded)) return;
    // The fused pass samples the RGB source on unit 4; nothing else in the
    // chain touches that unit.
    z->inUint = 0;
    z->inRgbTex = tex;
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, tex);
    present(z, z->fpRgb, 0, 0, 0, 0, srcW, srcH, outW, outH, vpX, vpY, vpW,
            vpH, flipY);
}

// ---------------------------------------------------------------------------
// CAPTURE INGEST (VP mode). The caller imports the V4L2 buffer as one R8
// texture; from the unpack onward this is the same chain the player runs:
// unpack -> scene features -> AUTO grade -> bar policy -> fused -> deband -> NLS
// -> present. The only per-kind facts are the packed layout and whether chroma
// is half height.
static bool init_capture_pass(struct zion_render *z, int kind, int srcW, int srcH)
{
    // Rebuild the unpacker when the layout changes (mode switches, a DV source
    // arriving as NV16 after HDR10 arrived as NV20).
    if (kind != z->capKind || z->yuvCap.width() != srcW ||
        z->yuvCap.height() != srcH) {
        z->yuvCap.shutdown();
        // Layout is DERIVED from what the driver negotiated, never assumed:
        //   0 NV20 10-bit packed 4:2:2 · 1 NV16 8-bit 4:2:2
        //   2 NV12 8-bit 4:2:0        · 3 NV24 8-bit 4:4:4
        //   4 NV15 10-bit 4:2:0
        z->yuvCap.setEightBit(kind != 0 && kind != 4);
        z->yuvCap.setChroma420(kind == 2 || kind == 4);
        z->yuvCap.setChroma444(kind == 3);
        if (!z->yuvCap.init(srcW, srcH)) {
            fprintf(stderr, "zion: capture unpack init failed\n");
            return false;
        }
        z->capKind = kind;
        // The fused pass indexes chroma the way the unpacker stored it.
        z->fpZc.setChroma420(kind == 2 || kind == 4);
        z->fpZc.setChroma444(kind == 3);
        static const char *kKindName[] = {"10-bit 4:2:2", "8-bit 4:2:2",
                                           "8-bit 4:2:0", "8-bit 4:4:4",
                                           "10-bit 4:2:0"};
        fprintf(stderr, "zion: capture ingest %dx%d kind=%d (%s)\n", srcW, srcH,
                kind, kKindName[kind]);
    }
    return init_float_pass(z, srcW, srcH, true);
}

extern "C" int zion_render_prepare_r8(struct zion_render *z, int kind,
                                      int srcW, int srcH)
{
    if (!z || !z->ready || kind < 0 || kind > 4 || srcW <= 0 || srcH <= 0)
        return 0;
    if (!init_capture_pass(z, kind, srcW, srcH)) return 0;
    prepare_auto_models(z);
    if (z->featOn && (!z->feats.ready() || z->featUint != 0)) {
        z->feats.shutdown();
        if (!z->feats.init(false)) {
            fprintf(stderr, "zion: capture feature preparation failed\n");
            return 0;
        }
        z->featUint = 0;
    }
    if (!z->fpZc.prepareGradeLut()) {
        fprintf(stderr, "zion: capture grade preparation failed\n");
        return 0;
    }
    glFinish();
    return 1;
}

extern "C" int zion_render_warm_r8(struct zion_render *z, unsigned tex,
                                   int capW, int srcW, int srcH)
{
    if (!z || !z->ready || !tex || !z->kms.ready() || capW <= 0 ||
        srcW <= 0 || srcH <= 0) return 0;
    for (GLenum e; (e = glGetError()) != GL_NO_ERROR;)
        fprintf(stderr, "zion: pre-existing GL error 0x%x before GPU warmup\n", e);
    prepare_auto_models(z);
    // Exercise the real GPU target/variants before STREAMON. No frame is
    // flipped and no dummy statistics reach AUTO grade or the bar detector.
    z->yuvCap.unpack(tex, capW);
    if (const GLenum e = glGetError()) {
        fprintf(stderr, "zion: capture unpack warmup failed (GL 0x%x)\n", e);
        return 0;
    }
    if (z->featOn)
        z->feats.warmup(z->yuvCap.yTexture(), z->yuvCap.uvTexture(),
                        srcW, srcH);
    if (const GLenum e = glGetError()) {
        fprintf(stderr, "zion: capture feature warmup failed (GL 0x%x)\n", e);
        return 0;
    }
    if (!z->kms.beginFrame()) return 0;
    z->inUint = 0;
    z->inRgbTex = 0;
    const int w = z->kms.width(), h = z->kms.height();
    present_impl(z, z->fpZc, z->yuvCap.yTexture(), z->yuvCap.uvTexture(),
                 0, 0, srcW, srcH, w, h, 0, 0, w, h, 0);
    glFinish();
    const GLenum error = glGetError();
    if (error != GL_NO_ERROR) {
        fprintf(stderr, "zion: capture GPU warmup failed (GL 0x%x)\n", error);
        return 0;
    }
    return 1;
}

extern "C" int zion_render_frame_r8_checked(struct zion_render *z, unsigned tex,
                                     int kind, int capW, int srcW, int srcH,
                                     int outW, int outH, int vpX, int vpY,
                                     int vpW, int vpH, int flipY)
{
    if (!z || !z->ready || !tex || kind < 0 || kind > 4 ||
        srcW <= 0 || srcH <= 0) return 0;
    z->prof.frameBegin();
    using clk = std::chrono::steady_clock;
    clk::time_point t0;
    if (z->gtime) { glFinish(); t0 = clk::now(); }
    clk::time_point tImport;
    if (z->gdetail) tImport = clk::now();
    if (!init_capture_pass(z, kind, srcW, srcH)) return 0;
    if (z->gdetail) {
        glFinish();
        z->msImport += std::chrono::duration<double, std::milli>(
                           clk::now() - tImport).count();
    }

    z->prof.cpuBegin(uq::P_UNPACK);
    z->prof.gpuBegin(uq::P_UNPACK);
    z->yuvCap.unpack(tex, capW);
    z->prof.gpuEnd(uq::P_UNPACK);
    z->prof.cpuEnd(uq::P_UNPACK);

    z->inUint = 0;
    z->inRgbTex = 0;
    run_features(z, z->yuvCap.yTexture(), z->yuvCap.uvTexture(), flipY, false, srcW, srcH);
    const bool shown = present(z, z->fpZc, z->yuvCap.yTexture(), z->yuvCap.uvTexture(), 0, 0,
            srcW, srcH, outW, outH, vpX, vpY, vpW, vpH, flipY);

    if (z->gtime) {
        glFinish();
        z->gsum += std::chrono::duration<double, std::milli>(clk::now() - t0)
                       .count();
        if (++z->gcount % 120 == 0) {
            z->gpuMsLast = (float)(z->gsum / 120.0);
            fprintf(stderr, "zion: GPU %.2f ms/frame (cap)\n", z->gsum / 120.0);
            if (z->gdetail)
                fprintf(stderr,
                        "zion: breakdown import %.2f  fused %.2f  post %.2f  "
                        "= %.2f ms/frame\n",
                        z->msImport / 120.0, z->msFused / 120.0,
                        z->msPost / 120.0,
                        (z->msImport + z->msFused + z->msPost) / 120.0);
            z->gsum = 0.0;
            z->msImport = z->msFused = z->msPost = 0.0;
        }
    }
    z->prof.frameEnd();
    return shown ? 1 : 0;
}

extern "C" void zion_render_frame_r8(struct zion_render *z, unsigned tex,
                                     int kind, int capW, int srcW, int srcH,
                                     int outW, int outH, int vpX, int vpY,
                                     int vpW, int vpH, int flipY)
{
    zion_render_frame_r8_checked(z, tex, kind, capW, srcW, srcH, outW, outH,
                                 vpX, vpY, vpW, vpH, flipY);
}

// Zero-copy: import the whole dmabuf as one R8 EGLImage and let YuvInput
// unpack it on the GPU. Layout (measured on the board): one object, one layer,
// NV15 packed 10-bit 4:2:0, Y at yOffset, interleaved chroma at cOffset, both
// rows `pitch` bytes wide.
extern "C" void zion_render_frame_dmabuf(struct zion_render *z,
                                         int fd, int pitch,
                                         int yOffset, int cOffset,
                                         int srcW, int srcH, int outW,
                                         int outH, int vpX, int vpY,
                                         int vpW, int vpH, int flipY)
{
    if (!z || !z->ready || fd < 0 || pitch <= 0) return;
    (void)outW; (void)outH;
    z->prof.frameBegin();
    z->prof.cpuBegin(uq::P_IMPORT);

    using clk = std::chrono::steady_clock;
    clk::time_point t0;
    if (z->gtime) {
        glFinish();
        t0 = clk::now();
    }
    clk::time_point tImport;
    if (z->gdetail) tImport = clk::now();

    if (!z->zcReady) {
        z->eglCreateImage_ = (PFNEGLCREATEIMAGEKHRPROC)
            eglGetProcAddress("eglCreateImageKHR");
        z->eglDestroyImage_ = (PFNEGLDESTROYIMAGEKHRPROC)
            eglGetProcAddress("eglDestroyImageKHR");
        z->eglTargetTex_ = (PFN_GL_EGL_IMAGE_TARGET_TEX)
            eglGetProcAddress("glEGLImageTargetTexture2DOES");
        // 4:2:0: the UV plane is half height, so set this before init() sizes it.
        z->yuv.setChroma420(true);
        if (!z->eglCreateImage_ || !z->eglTargetTex_ ||
            !z->yuv.init(srcW, srcH) || !init_float_pass(z, srcW, srcH)) {
            fprintf(stderr, "zion: zero-copy init failed, staying on upload\n");
            return;
        }
        // The UV plane is half height, so the fused pass reads chroma at the
        // half-height row — the same rule the P010 upload path uses. (It used
        // to duplicate chroma rows per luma row and index by the luma row,
        // which made the UV unpack as expensive as the whole 4K luma pass.)
        z->fpZc.setChroma420(true);
        if (z->krigWanted) {
            if (!z->krig.init(srcW, srcH, z->krigChromaX, z->krigChromaY)) {
                fprintf(stderr, "zion: requested KrigBilateral initialization failed\n");
                return;
            }
            z->fpZc.setChroma420(false);
            z->fpZc.setChroma444(true);
        }
        z->zcReady = true;
        fprintf(stderr, "zion: zero-copy import ready (%dx%d) pitch=%d "
                "Y=%d UV=%d\n", srcW, srcH, pitch, yOffset, cOffset);
    }

    const int rows = cOffset / pitch + srcH / 2;
    // The decoder rotates a POOL of buffers, so the fd changes per frame. Keying
    // only on pitch/rows samples the first buffer forever (black/green after
    // the first frames), but rebuilding on every fd change cost 1.6-3.9 ms per
    // frame. One cached EGLImage per (fd, pitch, rows) makes the steady state a
    // lookup; a miss still builds exactly as before.
    if (pitch != z->zcPitch || rows != z->zcRows || fd != z->zcFd ||
        !z->zcTex) {
        const int cacheN = z->zcNoCache ? 1 : zion_render::kZcCacheN;
        int slot = -1;
        if (!z->zcNoCache) {
            for (int i = 0; i < cacheN; i++)
                if (z->zcCache[i].tex && z->zcCache[i].fd == fd &&
                    z->zcCache[i].pitch == pitch && z->zcCache[i].rows == rows) {
                    slot = i;
                    break;
                }
        }
        const bool found = slot >= 0;
        if (slot < 0) {
            // Free slot first, then least recently used.
            unsigned long oldest = ~0ul;
            for (int i = 0; i < cacheN; i++) {
                if (!z->zcCache[i].tex) { slot = i; break; }
                if (z->zcCache[i].stamp < oldest) {
                    oldest = z->zcCache[i].stamp;
                    slot = i;
                }
            }
            if (slot < 0) return;
            auto &c = z->zcCache[slot];
            if (c.tex) glDeleteTextures(1, &c.tex);
            if (c.img != EGL_NO_IMAGE_KHR && z->eglDestroyImage_)
                z->eglDestroyImage_(eglGetCurrentDisplay(), c.img);
            c = zion_render::ZcCache();
            EGLint attr[] = {
                EGL_LINUX_DRM_FOURCC_EXT, (EGLint)DRM_FORMAT_R8,
                EGL_WIDTH, pitch,
                EGL_HEIGHT, rows,
                EGL_DMA_BUF_PLANE0_FD_EXT, fd,
                EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
                EGL_DMA_BUF_PLANE0_PITCH_EXT, pitch,
                EGL_NONE,
            };
            c.img = z->eglCreateImage_(eglGetCurrentDisplay(), EGL_NO_CONTEXT,
                                       EGL_LINUX_DMA_BUF_EXT, nullptr, attr);
            if (c.img == EGL_NO_IMAGE_KHR) {
                static int w = 0;
                if (w++ < 3)
                    fprintf(stderr, "zion: eglCreateImage failed (0x%x)\n",
                            eglGetError());
                return;
            }
            while (glGetError() != GL_NO_ERROR) {}
            glGenTextures(1, &c.tex);
            glBindTexture(GL_TEXTURE_2D, c.tex);
            z->eglTargetTex_(GL_TEXTURE_2D, c.img);
            const GLenum e = glGetError();
            static int logged = 0;
            if (e && logged++ < 3)
                fprintf(stderr, "zion: zc import pitch=%d rows=%d glerr=0x%x\n",
                        pitch, rows, e);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            c.fd = fd;
            c.pitch = pitch;
            c.rows = rows;
            z->zcImports++;
        }
        if (found) z->zcHits++;
        else z->zcMiss++;
        auto &c = z->zcCache[slot];
        c.stamp = ++z->zcStamp;
        z->zcTex = c.tex;
        z->zcImg = c.img;
        z->zcPitch = pitch;
        z->zcRows = rows;
        z->zcFd = fd;
        if (z->prof.on && ++z->zcFrames % 120 == 0) {
            fprintf(stderr, "zion: zc cache hit %u miss %u (last 120 frames)\n",
                    z->zcHits, z->zcMiss);
            z->zcHits = z->zcMiss = 0;
        }
    }

    z->prof.cpuEnd(uq::P_IMPORT);
    clk::time_point tUnpack;
    if (z->gdetail) tUnpack = clk::now();
    z->prof.cpuBegin(uq::P_UNPACK);
    z->prof.gpuBegin(uq::P_UNPACK);
    // Decoder padding separates the planes even when the visible height is
    // not aligned (e.g. 2156 visible rows in a 2160-row luma allocation).
    z->yuv.unpack(z->zcTex, pitch, cOffset / pitch, yOffset / pitch);
    z->prof.gpuEnd(uq::P_UNPACK);
    z->prof.cpuEnd(uq::P_UNPACK);
    if (z->gdetail) {
        glFinish();
        z->msUnpack += std::chrono::duration<double, std::milli>(
                           clk::now() - tUnpack).count();
        z->msImport += std::chrono::duration<double, std::milli>(
                           tUnpack - tImport).count();
    }
    {
        static int on = -1, n = 0;
        if (on < 0) on = getenv("ZION_ELREAD") != nullptr;
        if (on && n++ < 2) {
            plane_stats("blY zc", z->yuv.yTexture(), 0, 0, srcW, srcH);
            plane_stats("blC zc", z->yuv.uvTexture(), 0, 1, srcW, srcH);
        }
    }

    // ZION_ZC_RAW=1: bypass the unpack and show the imported buffer itself,
    // amplified. If this is noisy grey the import holds data and the fault is
    // downstream; if it is black the buffer is empty when we sample it.
    if (getenv("ZION_ZC_RAW")) {
        const bool rawSrc = atoi(getenv("ZION_ZC_RAW")) != 2;
        static GLuint prog = 0;
        if (!prog) {
            auto mk = [](GLenum t, const char *s) {
                GLuint id = glCreateShader(t);
                glShaderSource(id, 1, &s, nullptr);
                glCompileShader(id);
                return id;
            };
            const char *vs =
                "#version 300 es\nout vec2 v_uv;\n"
                "void main(){ vec2 p = vec2(float((gl_VertexID<<1)&2),"
                " float(gl_VertexID&2)); v_uv = p;"
                " gl_Position = vec4(p*2.0-1.0, 0.0, 1.0); }\n";
            const char *fs =
                "#version 300 es\nprecision highp float;\n"
                "uniform sampler2D uT; in vec2 v_uv; out vec4 frag;\n"
                "void main(){ float r = texture(uT, v_uv).x;"
                " frag = vec4(vec3(r*8.0), 1.0); }\n";
            prog = glCreateProgram();
            glAttachShader(prog, mk(GL_VERTEX_SHADER, vs));
            glAttachShader(prog, mk(GL_FRAGMENT_SHADER, fs));
            glLinkProgram(prog);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, srcW, srcH);
        glUseProgram(prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, rawSrc ? z->zcTex : z->yuv.yTexture());
        glUniform1i(glGetUniformLocation(prog, "uT"), 0);
        glDisable(GL_BLEND);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        return;
    }

    // The MPP dmabuf stores rows top-down; the P010 upload path's flip value is
    // therefore inverted for this input. Verified by capture. present() needs
    // that resolved value, not the raw one.
    z->inUint = 0;
    z->inRgbTex = 0;
    run_features(z, z->yuv.yTexture(), z->yuv.uvTexture(), flipY == 0, false, srcW, srcH);
    GLuint chroma = z->yuv.uvTexture();
    if (z->krigWanted) {
        z->krig.draw(z->yuv.yTexture(), chroma);
        chroma = z->krig.texture();
    }
    present(z, z->fpZc, z->yuv.yTexture(), chroma,
            z->elTexY, z->elTexUV, srcW, srcH, outW, outH, vpX, vpY, vpW, vpH,
            flipY == 0);
    {
        static int n = 0, on = -1;
        if (on < 0) on = getenv("ZION_DVPROBE") != nullptr;
        if (on && n++ < 40) z->fpZc.probe("zc");
    }
    if (z->gtime) {
        glFinish();
        const double ms = std::chrono::duration<double, std::milli>(
                              clk::now() - t0).count();
        z->gsum += ms;
        // 30 frames (~1.25 s), not 120: the live rows are judged by watching
        // this number change when a stage is toggled, and a 5 s average
        // straddles two different pipeline states. The long-window figure for
        // an A/B comes from the profiler (ZION_PROFILE=1).
        if (++z->gcount % 30 == 0) {
            // zion_status.gpuMs (and therefore the page) reads this. The zc
            // path printed the number but never stored it, so the Device panel
            // and the fact line showed 0 for every zero-copy playback.
            z->gpuMsLast = (float)(z->gsum / 30.0);
            fprintf(stderr, "zion: GPU %.2f ms/frame (zc)\n", z->gsum / 30.0);
            if (z->gdetail)
                fprintf(stderr,
                        "zion: breakdown import %.2f (unpack %.2f) EL %.2f  "
                        "fused %.2f  post %.2f  = %.2f ms/frame  "
                        "EGL images rebuilt %d/30\n",
                        z->msImport / 30.0, z->msUnpack / 30.0,
                        z->msEl / 30.0, z->msFused / 30.0,
                        z->msPost / 30.0,
                        (z->msImport + z->msEl + z->msFused + z->msPost) / 30.0,
                        z->zcImports);
            z->gsum = 0.0;
            z->msImport = z->msEl = z->msFused = z->msPost = 0.0;
            z->msUnpack = 0.0;
            z->zcImports = 0;
        }
    }
    z->prof.frameEnd();
}

extern "C" void zion_render_set_post(struct zion_render *z,
                                     const struct zion_post *p)
{
    if (!z) return;
    z->post = p ? *p : (struct zion_post){0};
}

extern "C" void zion_render_set_deband_iterations(struct zion_render *z, int n)
{
    if (z) z->debandIterations = std::clamp(n, 1, 4);
}

extern "C" void zion_render_set_nls_crop(struct zion_render *z, float x, float y)
{
    if (!z) return;
    z->nlsCropX = std::clamp(x, 0.0f, 0.45f);
    z->nlsCropY = std::clamp(y, 0.0f, 0.45f);
}

extern "C" int zion_render_present_depth(struct zion_render *z)
{
    return z && z->kms.ready() ? (z->kms.deep() ? 10 : 8) : 0;
}

extern "C" void zion_render_features_enable(struct zion_render *z, int on)
{
    if (!z) return;
    z->featOn = on != 0;
    if (!z->featOn) return;
    if (!z->feats.ready()) {
        // The zero-copy path feeds float planes; the P010 upload path integer
        // ones. Whichever is live decides the variant, and the first frame tells
        // us which: init lazily on the first submit instead of here.
        z->feats.shutdown();
    }
}

// AUTO grade: gamma / highlight rolloff / shadow recovery come from the three
// .plxgb models, re-predicted per scene. Requires the scene features, so it
// turns them on. `modelsDir` may be NULL (ZION_ML_DIR, then /home/pi/models).
extern "C" int zion_render_auto_grade(struct zion_render *z, int on,
                                      const char *modelsDir)
{
    if (!z) return 0;
    z->autoOn = on != 0;
    if (!z->autoOn) {
        z->autoGrade.reset();
        return 1;
    }
    z->featOn = true;               // the models are driven by the features
    z->autoModelsTried = false;     // load on the next published vector
    if (modelsDir && modelsDir[0]) setenv("ZION_ML_DIR", modelsDir, 1);
    return 1;
}

extern "C" int zion_render_present_init(struct zion_render *z,
                                        const struct zion_present_cfg *cfg)
{
    if (!z || !cfg) return 0;
    uq::KmsPresentCfg c;
    c.cardFd = cfg->cardFd;
    c.depth = cfg->depth ? cfg->depth : 10;
    c.targetHz = cfg->targetHz;
    c.width = cfg->width;
    c.height = cfg->height;
    c.nbuf = cfg->nbuf ? cfg->nbuf : 3;
    c.colorspace = cfg->colorspace;
    c.quant = cfg->quant;
    return z->kms.init(c) ? 1 : 0;
}

extern "C" void zion_render_present_shutdown(struct zion_render *z)
{
    if (!z) return;
    z->kms.shutdown();
}

extern "C" int zion_render_present_buffered(struct zion_render *z, int prefill)
{
    return z && z->kms.enableBuffered(prefill) ? 1 : 0;
}

extern "C" void zion_render_present_suspend(struct zion_render *z)
{
    if (z) z->kms.suspendBuffered();
}

extern "C" int zion_render_present_active(struct zion_render *z)
{
    return (z && z->kms.ready()) ? 1 : 0;
}

extern "C" int zion_render_present_size(struct zion_render *z, int *w, int *h)
{
    if (!z || !z->kms.ready()) return 0;
    if (w) *w = z->kms.width();
    if (h) *h = z->kms.height();
    return 1;
}

extern "C" int zion_render_present_stats(struct zion_render *z,
                                         struct zion_present_stats *out)
{
    if (!z || !out || !z->kms.ready()) return 0;
    const auto cadence = z->kms.cadence();
    out->frames = cadence.frames();
    out->repeats = cadence.repeats();
    out->failures = z->kms.flipFailures();
    out->timeouts = z->kms.flipTimeouts();
    return 1;
}

extern "C" int zion_render_present_hdr(struct zion_render *z, int on, int maxCll,
                                       int maxFall)
{
    if (!z || !z->kms.ready()) return 0;
    return z->kms.setHdrMetadata(on != 0, (unsigned)maxCll, (unsigned)maxFall)
               ? 1
               : 0;
}

extern "C" void zion_render_overlay_begin(struct zion_render *z)
{
    if (!z) return;
    z->ovl.reset();
}

extern "C" unsigned zion_render_overlay_upload(struct zion_render *z,
                                               const void *px, int w, int h,
                                               int stride, int fmt)
{
    if (!z || !px) return 0;
    if (!z->ovl.ready() && !z->ovl.init()) return 0;
    return z->ovl.upload(px, w, h, stride, fmt ? 1 : 0);
}

// ---------------------------------------------------------------------------
// INFO-CARD / OSD: REMOVED. The stats card is gone as a feature. Every entry
// point below is kept as a NO-OP so the already-built vo_zion (compiled into
// mpv, not rebuilt) still resolves its symbols; none of them allocates a
// texture, touches the hardware overlay plane, or updates a value.
//
// The per-frame SUBTITLE path (overlay_upload / overlay_add / overlay_add_alpha
// / the overlay draw in present()) is NOT part of this removal and is kept.
// ---------------------------------------------------------------------------
extern "C" unsigned zion_render_overlay_upload_static(struct zion_render *z,
                                                     const void *px, int w,
                                                     int h, int stride, int fmt)
{
    (void)z; (void)px; (void)w; (void)h; (void)stride; (void)fmt;
    return 0;                       // no texture is ever created
}

extern "C" int zion_render_overlay_update_static(struct zion_render *z,
                                                  int x, int y, int w, int h,
                                                  const void *px, int stride)
{
    (void)z; (void)x; (void)y; (void)w; (void)h; (void)px; (void)stride;
    return 0;
}

extern "C" void zion_render_overlay_add_alpha(struct zion_render *z,
                                               unsigned tex, int x, int y,
                                               int w, int h, float alpha)
{
    (void)z; (void)tex; (void)x; (void)y; (void)w; (void)h; (void)alpha;
}

extern "C" void zion_render_overlay_release_static(struct zion_render *z)
{
    (void)z;
}

extern "C" int zion_render_card_show(struct zion_render *z, const void *px,
                                     int w, int h, int stride)
{
    (void)z; (void)px; (void)w; (void)h; (void)stride;
    return 0;                       // no hardware overlay plane is armed
}

extern "C" void zion_render_card_hide(struct zion_render *z)
{
    (void)z;
}

extern "C" void zion_render_set_osd(struct zion_render *z, unsigned tex, int x,
                                    int y, int w, int h, float alpha)
{
    (void)z; (void)tex; (void)x; (void)y; (void)w; (void)h; (void)alpha;
}

extern "C" int zion_render_card_patch(struct zion_render *z, int x, int y,
                                      int w, int h, const void *px, int stride)
{
    (void)z; (void)x; (void)y; (void)w; (void)h; (void)px; (void)stride;
    return 0;
}

extern "C" void zion_render_overlay_add(struct zion_render *z, unsigned tex,
                                        int x, int y, int w, int h)
{
    if (!z || !tex) return;
    // The handle carries the swizzle and colour-space choice from upload().
    z->ovl.add(tex, (int)((tex >> 8) & 0xf), x, y, w, h);
}

extern "C" int zion_render_active_rect(struct zion_render *z, float out[4])
{
    if (!z || !out || !z->featNow.valid) return 0;
    for (int i = 0; i < 4; i++) out[i] = z->activeRect[i];
    return z->barGate.armed ? 1 : 0;
}

// SDR (gamma-encoded BT.709) source: the PQ tone map must not touch it. The
// capture path classifies the signal and calls this; the file player gets the
// same flag from mpv's params.
extern "C" void zion_render_set_source_sdr(struct zion_render *z, int on)
{
    if (!z) return;
    z->srcSdr = on ? 1 : 0;
    z->fp.setSdrSource(on != 0);
    z->fpZc.setSdrSource(on != 0);
    z->fpRgb.setSdrSource(on != 0);
}

extern "C" void zion_render_set_input_bt709(struct zion_render *z, int on)
{
    if (!z) return;
    z->fp.setInputBt709(on != 0);
    z->fpZc.setInputBt709(on != 0);
    z->fpRgb.setInputBt709(on != 0);
}

extern "C" void zion_render_status(struct zion_render *z,
                                   struct zion_status *out)
{
    if (!out) return;
    *out = (struct zion_status){0};
    if (!z) return;
    out->srcW = z->tw;
    out->srcH = z->th;
    out->featureFrame = z->featNow.frames;
    out->barsArmed = z->barGate.armed ? 1 : 0;
    for (int i = 0; i < 4; i++) out->active[i] = z->activeRect[i];
    out->nlsOn = z->post.nlsOn ? 1 : 0;
    for (int i = 0; i < 4; i++) out->nlsOut[i] = z->nlsOutSaved[i];
    out->nlsRatio[0] = z->nlsRatioSaved[0];
    out->nlsRatio[1] = z->nlsRatioSaved[1];
    for (int i = 0; i < 4; i++) out->grade[i] = z->gradeNow[i];
    out->gradeOn = z->gradeNowOn;
    out->gpuMs = z->gpuMsLast;
    out->gpuWorkMs = z->gpuWorkMsLast;
    out->dvLutN = z->zcReady ? z->fpZc.dvLutN() : z->fp.dvLutN();
    out->dither10 = (z->zcReady ? z->fpZc.dither10() : z->fp.dither10()) ? 1 : 0;
    out->gradeLutN = z->zcReady ? z->fpZc.gradeLutN() : z->fp.gradeLutN();
    out->chromaOn = z->tasteSaved.chromaOn ? 1 : 0;
    out->tasteShadow = z->tasteSaved.shadow;
    out->tastePunch = z->tasteSaved.punch;
    out->outputGamut = z->outGamut;
    // Already in SOURCE rows, as edges (see FindSubBand in scene_features).
    if (z->featNow.valid && z->featNow.subBot > 0) {
        out->subValid = 1;
        out->subTop = z->featNow.subTop;
        out->subBot = z->featNow.subBot;
    }
    out->picBottom = (z->featNow.valid && z->featNow.picBot > 0)
                         ? z->featNow.picBot
                         : (z->th > 0 ? z->th : 0);
    // The scene reading behind the AUTO grade (scene_features side outputs).
    // peakP995 is a PQ CODE (the feature histogram is binned in PQ, 0..1), not
    // a nit value; published straight through it read as "no data" everywhere
    // above 1 nit. Convert here so the field name is true.
    if (z->featNow.valid) {
        const float pq = z->featNow.peakP995;
        float nits = 0.0f;
        if (pq > 0.0f) {
            const float m1 = 0.1593017578125f, m2 = 78.84375f;
            const float c1 = 0.8359375f, c2 = 18.8515625f, c3 = 18.6875f;
            const float p = std::pow(pq > 1.0f ? 1.0f : pq, 1.0f / m2);
            const float num = p - c1 > 0.0f ? p - c1 : 0.0f;
            const float den = c2 - c3 * p > 1e-6f ? c2 - c3 * p : 1e-6f;
            nits = 10000.0f * std::pow(num / den, 1.0f / m1);
        }
        out->scenePeakNits = nits;
        out->sceneMeanNits = z->featNow.meanNits;
    }
}

extern "C" unsigned zion_render_get_features(struct zion_render *z, float *feat,
                                             int nfeat, int *barTop,
                                             int *barBottom, int *barLeft,
                                             int *barRight, int *blank)
{
    if (!z || !z->featNow.valid) return 0;
    if (feat) {
        const int n = nfeat < ML_FEATURE_DIM ? nfeat : ML_FEATURE_DIM;
        for (int i = 0; i < n; i++) feat[i] = z->featNow.feat[i];
    }
    const MLBarBounds &b = z->featNow.bars;
    const bool isBlank = b.contentBottom < 0;
    if (barTop) *barTop = b.contentTop;
    if (barBottom) *barBottom = b.contentBottom;
    if (barLeft) *barLeft = b.contentLeft;
    if (barRight) *barRight = b.contentRight;
    if (blank) *blank = isBlank ? 1 : 0;
    return z->featNow.frames;
}

extern "C" void zion_render_frame(struct zion_render *z, const void *y,
                                  int ystride, const void *uv, int uvstride,
                                  const void *elY, int elYstride,
                                  const void *elUV, int elUVstride,
                                  int elW, int elH,
                                  int srcW, int srcH, int outW, int outH,
                                  int vpX, int vpY, int vpW, int vpH,
                                  int flipY)
{
    if (!z || !z->ready || !y || !uv) return;
    z->prof.frameBegin();
    z->prof.cpuBegin(uq::P_IMPORT);

    using clk = std::chrono::steady_clock;
    clk::time_point t0;
    if (z->gtime) {
        glFinish();
        t0 = clk::now();
    }

    if (srcW != z->tw || srcH != z->th)
        zion_render_setup(z, srcW, srcH);

    upload_plane(&z->texY, srcW, srcH, GL_R16UI, GL_RED_INTEGER, y, ystride,
                 ystride / 2);
    upload_plane(&z->texUV, srcW / 2, srcH / 2, GL_RG16UI, GL_RG_INTEGER,
                 uv, uvstride, uvstride / 4);
    z->prof.cpuEnd(uq::P_IMPORT);

    if (elY && elUV && elW > 0 && elH > 0) {
        // ONE implementation for the system-memory EL: it uploads the planes
        // AND points elTexY/elTexUV/elFloat at them. Uploading here without
        // that state left the fused pass sampling texture 0, i.e. reading EL
        // codes of zero, which the NLQ turns into a large negative residual
        // everywhere (the "upload path" DV reference was wrong, not zero-copy).
        zion_render_upload_el(z, elY, elYstride, elUV, elUVstride, elW, elH);
    }

    const bool anyPost = z->post.ditherOn || z->post.debandOn ||
                         z->post.mcOn || z->post.nlsOn;
    {
        static int on = -1, n = 0;
        if (on < 0) on = getenv("ZION_ELREAD") != nullptr;
        if (on && n++ < 2) {
            plane_stats("blY up", z->texY, 1, 0, srcW, srcH);
            plane_stats("blC up", z->texUV, 1, 1, srcW, srcH);
        }
    }
    (void)anyPost;
    z->inUint = 1;
    z->inRgbTex = 0;
    run_features(z, z->texY, z->texUV, flipY != 0, true, srcW, srcH);
    present(z, z->fp, z->texY, z->texUV, z->elTexY, z->elTexUV, srcW, srcH,
            outW, outH, vpX, vpY, vpW, vpH, flipY != 0);
    {
        static int n = 0, on = -1;
        if (on < 0) on = getenv("ZION_DVPROBE") != nullptr;
        if (on && n++ < 3) z->fp.probe("upload");
    }
    {
        static int warn = 0;
        GLenum e = glGetError();
        if (e && warn < 5) {
            warn++;
            fprintf(stderr, "zion: draw err=0x%x\n", e);
        }
    }
    z->dw = outW;
    z->dh = outH;

    if (z->gtime) {
        glFinish();
        const double ms = std::chrono::duration<double, std::milli>(
                              clk::now() - t0).count();
        z->gsum += ms;
        if (++z->gcount % 120 == 0) {
            z->gpuMsLast = (float)(z->gsum / 120.0);
            fprintf(stderr, "zion: GPU %.2f ms/frame\n", z->gsum / 120.0);
            z->gsum = 0.0;
        }
    }
    z->prof.frameEnd();
}

extern "C" void zion_render_params(
    struct zion_render *z, float sdrNits, float exposure, float ceilNits,
    float gamutCap, float refWhite, float gradeOn, float g, float R, float toe,
    float knee, float guard, float hiKnee, float hiDesat, float blackFloor)
{
    uq::FusedTone t;
    t.sdrNits = sdrNits;
    t.exposure = exposure;
    t.ceilNits = ceilNits;
    t.gamutCap = gamutCap;
    t.refWhite = refWhite;
    t.curveOn = z->toneCurveOn;   // an A/B bypass survives parameter updates
    t.outGamut = z->outGamut;     // likewise the output primaries
    t.passthrough = z->srcPass ? 1 : 0;
    // The display target survives params(): it is set by its own API (or read
    // from the control file), not by these dials.
    t.dispTransfer = z->dispTransfer;
    {
        const float white = sdrNits > 1.0f ? sdrNits : 1.0f;
        float br = z->dispBlackNits / white;
        if (br < 0.0f) br = 0.0f;
        if (br > 0.99f) br = 0.99f;
        t.dispBlack = br;
    }

    uq::FusedGrade gr;
    gr.on = gradeOn;
    gr.S = 1.0f;
    gr.g = g;
    gr.R = R;
    gr.toe = toe;
    gr.knee = knee;
    gr.guard = guard;
    gr.hiKnee = hiKnee;
    gr.hiDesat = hiDesat;
    gr.blackFloor = blackFloor;
    apply_taste(z, gr);   // user chroma/taste survive every params() call

    z->toneSaved = t;
    z->gradeSaved = gr;
    // What the status reports before (and instead of) a model prediction. The
    // AUTO path overwrites these; every other mode leaves the dials in charge,
    // and a stale model reading here would make the UI lie about the picture.
    z->gradeNow[0] = gr.g;
    z->gradeNow[1] = gr.R;
    z->gradeNow[2] = gr.toe;
    z->gradeNow[3] = gr.guard;
    z->gradeNowOn = (gr.on > 0.5f && !z->gradeBypass) ? 1 : 0;
    z->haveTone = true;
    z->fp.setTone(t);
    push_grade(z, gr);
    if (z->fpFloatReady) z->fpZc.setTone(t);
}

// Carry the display target onto the saved tone and every instantiated pass.
// Lazy passes are built later from toneSaved, so replaying it there is what
// lets a display change survive an ingress switch.
static void push_display(struct zion_render *z)
{
    const float white =
        z->toneSaved.sdrNits > 1.0f ? z->toneSaved.sdrNits : 1.0f;
    z->toneSaved.dispTransfer = z->dispTransfer;
    float br = z->dispBlackNits / white;
    if (br < 0.0f) br = 0.0f;
    if (br > 0.99f) br = 0.99f;      // Windows DisplayBlackNorm's clamp
    z->toneSaved.dispBlack = br;
    if (!z->haveTone) return;        // params() picks both up
    z->fp.setTone(z->toneSaved);
    if (z->fpFloatReady) z->fpZc.setTone(z->toneSaved);
    if (z->fpRgbReady) z->fpRgb.setTone(z->toneSaved);
}

extern "C" void zion_render_set_display(struct zion_render *z, int transfer,
                                        float blackNits)
{
    if (!z) return;
    if (transfer < 0 || transfer > 5) transfer = 5;
    if (blackNits < 0.0f) blackNits = 0.0f;
    z->dispTransfer = transfer;
    z->dispBlackNits = blackNits;
    push_display(z);
    fprintf(stderr, "zion: display target transfer=%d black=%.3f nits\n",
            transfer, (double)blackNits);
}

// The display keys are the only ones this library reads from the control
// file; vo_zion owns the rest. Parsed on change only (mtime + size).
static void poll_display_ctl(struct zion_render *z)
{
    if (!z->dispPoll) return;
    const char *env = getenv("ZION_CTL");
    const char *path = (env && *env) ? env : "/tmp/zion_ctl";
    struct stat st;
    if (stat(path, &st) != 0) return;
    const long long stamp =
        (long long)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
    if (stamp == z->dispStamp && (long long)st.st_size == z->dispSize) return;
    z->dispStamp = stamp;
    z->dispSize = (long long)st.st_size;
    FILE *f = fopen(path, "r");
    if (!f) return;
    int transfer = z->dispTransfer;
    float black = z->dispBlackNits;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        int v;
        float fv;
        if (sscanf(line, "disptransfer %d", &v) == 1) transfer = v;
        else if (sscanf(line, "dispblack %f", &fv) == 1) black = fv;
    }
    fclose(f);
    if (transfer != z->dispTransfer || black != z->dispBlackNits)
        zion_render_set_display(z, transfer, black);
}

extern "C" void zion_render_set_dither10(struct zion_render *z, int on)
{
    if (!z) return;
    z->fp.setDither(on != 0);
    if (z->zcReady) z->fpZc.setDither(on != 0);
    if (z->fpRgbReady) z->fpRgb.setDither(on != 0);
}

extern "C" void zion_render_set_taste(struct zion_render *z,
                                      const struct zion_taste *t)
{
    if (!z || !t) return;
    z->tasteSaved = *t;
    apply_taste(z, z->gradeSaved);
    // Taste ONLY: the grade dials may currently be a model prediction for this
    // scene, and re-pushing the params copy would undo it until the next cut.
    z->fp.setTaste(z->gradeSaved);
    if (z->fpFloatReady) z->fpZc.setTaste(z->gradeSaved);
    if (z->fpRgbReady) z->fpRgb.setTaste(z->gradeSaved);
}

extern "C" void zion_render_set_grade_lut(struct zion_render *z, int n)
{
    if (!z) return;
    // Same rule as the DV grid: every instantiated pass gets the grid, because
    // which one draws depends on the ingress path. A pass that does not exist
    // yet replays this from gradeLutWanted on construction.
    z->gradeLutWanted = (n >= 16 && n <= 128) ? n : 0;
    z->fp.setGradeLutN(z->gradeLutWanted);
    if (z->fpFloatReady) z->fpZc.setGradeLutN(z->gradeLutWanted);
    if (z->fpRgbReady) z->fpRgb.setGradeLutN(z->gradeLutWanted);
}

extern "C" void zion_render_set_output_gamut(struct zion_render *z, int mode)
{
    if (!z) return;
    if (mode < 0 || mode > 3) mode = 0;
    // Follow source (3) on this path is BT.2020: every HDR/DV source is 2020,
    // and the SDR early-return never reaches the converter matrix.
    const int resolved = (mode == 3) ? 1 : mode;
    z->outGamut = resolved;
    z->toneSaved.outGamut = resolved;
    z->fp.setOutputGamut(resolved);
    if (z->fpFloatReady) z->fpZc.setOutputGamut(resolved);
    if (z->fpRgbReady) z->fpRgb.setOutputGamut(resolved);
    // The sink must interpret the signal in the primaries we deliver. The
    // property's enum was dumped from this kernel (tools/dv-p7/dump_colorspace.c):
    //   0 Default, 2 BT709_YCC, 7 opRGB, 9 BT2020_RGB, 11 DCI-P3_RGB_D65.
    // 709 uses opRGB (7), the RGB sRGB/709 colorimetry — NOT 0 (Default),
    // which this driver handles with a full CRTC re-mode. P3 is 11, not 10
    // (10 is BT2020_YCC, i.e. a YCbCr colorimetry on an RGB signal).
    if (z->kms.ready()) {
        const int cs = resolved == 1 ? 9 : (resolved == 2 ? 11 : 7);
        if (!z->kms.setColorspace(cs))
            fprintf(stderr,
                    "zion: connector Colorspace %d not accepted (output gamut "
                    "%d); sink left unchanged\n", cs, resolved);
    }
}

extern "C" void zion_render_set_passthrough(struct zion_render *z, int on)
{
    if (!z) return;
    z->srcPass = on ? 1 : 0;
    // FusedTone::passthrough is what the shader's STAGE -1 reads; it emits the
    // decoded source signal (PQ/BT.2020) with no curve, matrix, grade or encode.
    z->toneSaved.passthrough = z->srcPass;
    z->fp.setTone(z->toneSaved);
    if (z->fpFloatReady) z->fpZc.setTone(z->toneSaved);
    if (z->fpRgbReady) z->fpRgb.setTone(z->toneSaved);
}

extern "C" void zion_render_set_grade_bypass(struct zion_render *z, int on)
{
    if (!z) return;
    z->gradeBypass = on ? 1 : 0;
    // Push a copy with on = 0; gradeSaved keeps the user's switch, so turning
    // the bypass off restores exactly what was running before.
    push_grade(z, z->gradeSaved);
    z->gradeNowOn = (z->gradeSaved.on > 0.5f && !z->gradeBypass) ? 1 : 0;
}

extern "C" void zion_render_set_dv_lut(struct zion_render *z, int n)
{
    if (!z) return;
    // Every instantiated fused pass gets the same grid: which one is drawing
    // depends on the ingress path, and a stale grid would silently differ.
    z->fp.setDvLutN(n);
    if (z->zcReady) z->fpZc.setDvLutN(n);
    if (z->fpRgbReady) z->fpRgb.setDvLutN(n);
}

extern "C" void zion_render_set_tone_enabled(struct zion_render *z, int on)
{
    if (!z) return;
    z->toneCurveOn = on ? 1 : 0;
    z->toneSaved.curveOn = z->toneCurveOn;
    if (!z->haveTone) return;      // params will pick the value up
    z->fp.setTone(z->toneSaved);
    if (z->zcReady) z->fpZc.setTone(z->toneSaved);
    if (z->fpRgbReady) z->fpRgb.setTone(z->toneSaved);
}








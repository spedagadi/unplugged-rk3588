#include "present_kms.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <system_error>

#include <drm_fourcc.h>
#include <xf86drm.h>

namespace uq {
namespace {

typedef EGLImageKHR (*PFN_createimage)(EGLDisplay, EGLContext, EGLenum, void *,
                                       const EGLint *);
typedef void (*PFN_imagetexture)(GLenum, EGLImageKHR);

PFN_createimage create_image() {
    static PFN_createimage fn =
        (PFN_createimage)eglGetProcAddress("eglCreateImageKHR");
    return fn;
}
PFN_imagetexture image_texture() {
    static PFN_imagetexture fn =
        (PFN_imagetexture)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    return fn;
}

// The VOP2 accepts 10-bit RGB only compressed. XB30 is the framebuffer format,
// AB30 the one Mali will import; they share the B/G/R field order, so there is
// no channel swap in between.
struct Candidate {
    uint32_t fb, egl;
    uint64_t modifier;
    int over_alloc;
    const char *name;
};
const Candidate kCands[] = {
    {DRM_FORMAT_XBGR2101010, DRM_FORMAT_ABGR2101010, 0x0800000000000001ULL, 1,
     "XB30+AFBC(16x16)"},
    {DRM_FORMAT_XBGR2101010, DRM_FORMAT_ABGR2101010, 0x0800000000000011ULL, 1,
     "XB30+AFBC(16x16,YTR)"},
    {DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888, 0, 0, "XR24(8-bit,linear)"},
};

int set_prop(int fd, uint32_t obj, uint32_t type, const char *name,
             uint64_t val) {
    drmModeObjectProperties *p = drmModeObjectGetProperties(fd, obj, type);
    if (!p) return -1;
    int rc = -1;
    for (uint32_t i = 0; i < p->count_props; i++) {
        drmModePropertyRes *pr = drmModeGetProperty(fd, p->props[i]);
        if (pr && !strcmp(pr->name, name))
            rc = drmModeObjectSetProperty(fd, obj, type, pr->prop_id, val);
        if (pr) drmModeFreeProperty(pr);
        if (rc == 0) break;
    }
    drmModeFreeObjectProperties(p);
    return rc;
}

uint32_t find_prop_id(int fd, uint32_t obj, uint32_t type, const char *name) {
    drmModeObjectProperties *p = drmModeObjectGetProperties(fd, obj, type);
    if (!p) return 0;
    uint32_t id = 0;
    for (uint32_t i = 0; i < p->count_props; i++) {
        drmModePropertyRes *pr = drmModeGetProperty(fd, p->props[i]);
        if (pr && !strcmp(pr->name, name)) id = pr->prop_id;
        if (pr) drmModeFreeProperty(pr);
        if (id) break;
    }
    drmModeFreeObjectProperties(p);
    return id;
}

uint64_t get_prop(int fd, uint32_t obj, uint32_t type, const char *name) {
    drmModeObjectProperties *p = drmModeObjectGetProperties(fd, obj, type);
    uint64_t v = 0;
    if (p) {
        for (uint32_t i = 0; i < p->count_props; i++) {
            drmModePropertyRes *pr = drmModeGetProperty(fd, p->props[i]);
            if (pr && !strcmp(pr->name, name)) v = p->prop_values[i];
            if (pr) drmModeFreeProperty(pr);
        }
        drmModeFreeObjectProperties(p);
    }
    return v;
}

// HDR static metadata, layouts as in <drm/drm_mode.h>. The sizes are asserted so
// a header drift is a compile error rather than a garbled infoframe.
struct HdrInfoframe {
    unsigned char eotf, metadata_type;
    struct { unsigned short x, y; } display_primaries[3];
    struct { unsigned short x, y; } white_point;
    unsigned short max_display_mastering_luminance;
    unsigned short min_display_mastering_luminance;
    unsigned short max_cll, max_fall;
};
struct HdrOutputMetadata {
    unsigned int metadata_type;
    union { HdrInfoframe hdr10; } hdmi_metadata_type1;
};
static_assert(sizeof(HdrInfoframe) == 26, "HDR infoframe layout");
static_assert(sizeof(HdrOutputMetadata) == 32, "HDR output metadata layout");

std::mutex eventMutex;
int read_events(int fd, drmEventContext *ev, int timeoutMs) {
    pollfd pf{fd, POLLIN, 0};
    const int r = poll(&pf, 1, timeoutMs);
    if (r <= 0) return r;
    // Presenters share the shell's DRM fd. Another reader may have consumed
    // the readiness notification, so recheck while holding the read lock.
    std::lock_guard<std::mutex> lock(eventMutex);
    if (poll(&pf, 1, 0) <= 0) return 0;
    if (drmHandleEvent(fd, ev) == 0) return 1;
    return errno == EAGAIN ? 0 : -1;
}

// Instrumentation: the difference between "the sink is not locking to this
// timing" and "we are out of memory" is not visible on screen, so it is logged.
double mono_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}
long cma_free_kb() {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return -1;
    char line[128];
    long v = -1;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "CmaFree: %ld kB", &v) == 1) break;
    fclose(f);
    return v;
}

}  // namespace

bool KmsPresent::findOutput(double targetHz, int wantW, int wantH) {
    drmModeRes *res = drmModeGetResources(card_);
    if (!res) return false;
    bool found = false;
    for (int i = 0; i < res->count_connectors && !found; i++) {
        drmModeConnector *c = drmModeGetConnector(card_, res->connectors[i]);
        if (!c) continue;
        if (c->connection != DRM_MODE_CONNECTED || c->count_modes <= 0) {
            drmModeFreeConnector(c);
            continue;
        }
        // The preferred mode is first, and its resolution is the one to match a
        // rate against. A requested size the EDID does not list falls back to the
        // preferred size rather than leaving the screen dark.
        int pw = wantW > 0 ? wantW : c->modes[0].hdisplay;
        int ph = wantH > 0 ? wantH : c->modes[0].vdisplay;
        int best = -1;
        double bestErr = 1e9, bestHz = 0;
        int exact = -1;
        for (int pass = 0; pass < 2 && best < 0; pass++) {
            if (pass == 1 && (pw != c->modes[0].hdisplay ||
                              ph != c->modes[0].vdisplay)) {
                fprintf(stderr,
                        "kms: no mode at %dx%d in the EDID; using the preferred "
                        "%dx%d\n", pw, ph, c->modes[0].hdisplay,
                        c->modes[0].vdisplay);
                pw = c->modes[0].hdisplay;
                ph = c->modes[0].vdisplay;
                bestErr = 1e9;
            }
            for (int m = 0; m < c->count_modes; m++) {
                const drmModeModeInfo *md = &c->modes[m];
                if (md->hdisplay != pw || md->vdisplay != ph) continue;
                const double hz = (double)md->clock * 1000.0 /
                                  ((double)md->htotal * md->vtotal);
                if (targetHz > 0 && fabs(hz - targetHz) < 0.01) {
                    exact = m;
                    best = m;
                    break;
                }
                const double err = targetHz > 0 ? fabs(hz - targetHz) : 1e9;
                if (best < 0 || err < bestErr) {
                    best = m; bestErr = err; bestHz = hz;
                }
            }
        }
        if (best < 0) { drmModeFreeConnector(c); continue; }

        if (targetHz > 0 && exact < 0) {
            // No such rate in the EDID: synthesise it from the closest mode by
            // scaling the pixel clock and keeping the blanking. Only the
            // vertical rate changes.
            edidMode_ = c->modes[best];
            mode_ = edidMode_;
            mode_.clock = (int)((double)edidMode_.clock * targetHz / bestHz + 0.5);
            mode_.vrefresh = (int)(targetHz + 0.5);
            mode_.type = DRM_MODE_TYPE_USERDEF;
            snprintf(mode_.name, sizeof mode_.name, "custom%.3f", targetHz);
            synth_ = true;
            fprintf(stderr,
                    "kms: no EDID rate at %.3f Hz for %dx%d (closest %.3f), "
                    "synthesised clock %d kHz\n", targetHz, pw, ph, bestHz,
                    mode_.clock);
        } else {
            mode_ = exact >= 0 ? c->modes[exact] : c->modes[best];
            synth_ = false;
            fprintf(stderr, "kms: EDID mode %s at %.3f Hz\n", mode_.name,
                    (double)mode_.clock * 1000.0 /
                        ((double)mode_.htotal * mode_.vtotal));
        }
        conn_ = c->connector_id;
        if (c->encoder_id) {
            drmModeEncoder *e = drmModeGetEncoder(card_, c->encoder_id);
            if (e) { crtc_ = e->crtc_id; drmModeFreeEncoder(e); }
        }
        if (!crtc_ && res->count_crtcs > 0) crtc_ = res->crtcs[0];
        fprintf(stderr, "kms: connector %u -> %s %dx%d @%dHz crtc %u\n", conn_,
                mode_.name, mode_.hdisplay, mode_.vdisplay, mode_.vrefresh,
                crtc_);
        drmModeFreeConnector(c);
        found = crtc_ != 0;
    }
    drmModeFreeResources(res);
    if (!found) fprintf(stderr, "kms: no connected output\n");
    return found;
}

void KmsPresent::setConnectorProps(const KmsPresentCfg &cfg) {
    // Before the modeset, or the link runs 24-bit while the plane is 30-bit.
    //
    // A SAME-VALUE WRITE IS NOT FREE. This driver commits the connector on
    // every property write, and a commit re-modesets the CRTC ("vop disable
    // intf" / "vop enable intf" in the log), which drops the sink's sync for
    // as long as the monitor takes to relock — a black screen. The product
    // leaves the connector at 10-bit full-range opRGB, so every presenter
    // that initialised afterwards (the player child, or the shell taking the
    // panel back after playback) blanked the display just by initialising.
    // Write only what actually differs.
    const int depth = cfg.depth >= 10 ? 10 : 8;
    auto set_if = [&](const char *name, uint64_t v) -> int {
        if (get_prop(card_, conn_, DRM_MODE_OBJECT_CONNECTOR, name) == v)
            return 0;                       // already there: no commit
        return set_prop(card_, conn_, DRM_MODE_OBJECT_CONNECTOR, name, v);
    };
    int r1 = set_if("color_depth", depth == 10 ? 10u : 8u);
    int r2 = set_if("color_format", 0u);
    int r3 = -1;
    if (cfg.quant >= 0) r3 = set_if("quant_range", (uint64_t)cfg.quant);
    int r4 = -1;
    if (cfg.colorspace >= 0) r4 = set_if("Colorspace", (uint64_t)cfg.colorspace);
    fprintf(stderr,
            "kms: connector cfg rc depth=%d format=%d quant=%d colorspace=%d "
            "-> %llu/%llu/%llu/%llu\n",
            r1, r2, r3, r4,
            (unsigned long long)get_prop(card_, conn_,
                                         DRM_MODE_OBJECT_CONNECTOR, "color_depth"),
            (unsigned long long)get_prop(card_, conn_,
                                         DRM_MODE_OBJECT_CONNECTOR, "color_format"),
            (unsigned long long)get_prop(card_, conn_,
                                         DRM_MODE_OBJECT_CONNECTOR, "quant_range"),
            (unsigned long long)get_prop(card_, conn_,
                                         DRM_MODE_OBJECT_CONNECTOR, "Colorspace"));
}

bool KmsPresent::setColorspace(int v) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (!ready_) return false;
    // A same-value write is not free: this driver commits the connector on
    // every property write, and a colorimetry commit costs ~250 ms of flips
    // (measured: 6 dropped frames per switch). Skip when nothing changes.
    if ((unsigned long long)get_prop(card_, conn_, DRM_MODE_OBJECT_CONNECTOR,
                                     "Colorspace") == (unsigned long long)v)
        return true;
    // Preferred: a NON-BLOCKING atomic commit of only this connector property.
    // It is queued and applied at the next commit, so the render thread and the
    // pending page flips are not held for the driver's ~250 ms re-sync. If the
    // driver refuses it (needs a modeset, or atomic is unavailable) fall back
    // to the legacy blocking write, which works but stalls.
    if (atomicOk_ && csProp_) {
        // Stage it; beginFrame() commits it while no flip is in flight. A
        // direct commit here is refused with -EBUSY whenever the player has a
        // flip pending, which is almost always.
        pendingCs_ = v;
        fprintf(stderr, "kms: Colorspace -> %d (staged for the next frame)\n",
                v);
        return true;
    }
    const int rc = set_prop(card_, conn_, DRM_MODE_OBJECT_CONNECTOR,
                            "Colorspace", (uint64_t)v);
    const unsigned long long now =
        (unsigned long long)get_prop(card_, conn_, DRM_MODE_OBJECT_CONNECTOR,
                                     "Colorspace");
    fprintf(stderr, "kms: Colorspace -> %d rc=%d now=%llu (legacy)\n", v, rc,
            now);
    return rc >= 0 && now == (unsigned long long)v;
}

bool KmsPresent::makeBuffers(int nbuf) {
    EGLDisplay dpy = eglGetCurrentDisplay();
    if (dpy == EGL_NO_DISPLAY) {
        fprintf(stderr, "kms: no current EGL display to import on\n");
        return false;
    }
    PFN_createimage ci = create_image();
    PFN_imagetexture it = image_texture();
    const auto di = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(
        eglGetProcAddress("eglDestroyImageKHR"));
    if (!ci || !it || !di) {
        fprintf(stderr, "kms: EGL image entry points missing\n");
        return false;
    }
    const char *want8 = getenv("ZION_KMS_8BIT");
    const bool allow8 = want8 && want8[0] != '0';

    // AFBC buffers are allocated taller than the picture: the compressed
    // payload can exceed the raw frame (uncompressed superblocks plus headers,
    // ~1.07x worst case). 1.5x was a blind safe bound and cost 16 MB per 4K
    // buffer; 1.25x keeps a wide margin over that worst case. On this box the
    // whole CMA pool is committed during a DV FEL film, so the difference is
    // the headroom that lets the next allocation succeed.
    static double overFactor = -1.0;
    if (overFactor < 0) {
        const char *e = getenv("ZION_KMS_OVERALLOC");
        overFactor = (e && *e) ? atof(e) : 1.25;
        if (overFactor < 1.0 || overFactor > 2.0) overFactor = 1.25;
    }
    for (unsigned ci_ = 0; ci_ < sizeof kCands / sizeof kCands[0]; ci_++) {
        const Candidate &c = kCands[ci_];
        // ZION_KMS_8BIT FORCES the 8-bit path (the name says 8): without this it
        // only permitted it, the 10-bit candidate was tried first and won, and a
        // "8-bit" A/B silently measured 10-bit.
        if (allow8 && c.modifier != 0) continue;
        if (c.fb == DRM_FORMAT_XRGB8888 && !allow8 && deep_) {
            // Only fall back to 8-bit when the operator asked for it: a silent
            // 8-bit fallback is how this looked "working" and was not.
            continue;
        }
        bool ok = true;
        for (int i = 0; i < nbuf && ok; i++) {
            struct drm_mode_create_dumb cd;
            memset(&cd, 0, sizeof cd);
            cd.width = w_;
            cd.height = c.over_alloc ? (unsigned)(h_ * overFactor) : (unsigned)h_;
            cd.bpp = 32;
            if (ioctl(card_, DRM_IOCTL_MODE_CREATE_DUMB, &cd) < 0) {
                perror("kms: CREATE_DUMB");
                ok = false;
                break;
            }
            buf_[i].handle = cd.handle;
            buf_[i].pitch = cd.pitch;
            if (drmPrimeHandleToFD(card_, cd.handle, O_RDWR | O_CLOEXEC,
                                   &buf_[i].dmabuf) < 0) {
                perror("kms: PrimeHandleToFD");
                ok = false;
                break;
            }
            uint32_t hs[4] = {cd.handle, 0, 0, 0};
            uint32_t ps[4] = {cd.pitch, 0, 0, 0};
            uint32_t os[4] = {0, 0, 0, 0};
            uint64_t ms[4] = {c.modifier, 0, 0, 0};
            const int frc = c.modifier
                                ? drmModeAddFB2WithModifiers(
                                      card_, w_, h_, c.fb, hs, ps, os, ms,
                                      &buf_[i].fb, DRM_MODE_FB_MODIFIERS)
                                : drmModeAddFB2(card_, w_, h_, c.fb, hs, ps, os,
                                                &buf_[i].fb, 0);
            if (frc < 0) {
                perror("kms: AddFB2");
                ok = false;
                break;
            }
            EGLint attr[32];
            int a = 0;
            attr[a++] = EGL_LINUX_DRM_FOURCC_EXT;      attr[a++] = (EGLint)c.egl;
            attr[a++] = EGL_WIDTH;                    attr[a++] = w_;
            attr[a++] = EGL_HEIGHT;                   attr[a++] = h_;
            attr[a++] = EGL_DMA_BUF_PLANE0_FD_EXT;    attr[a++] = buf_[i].dmabuf;
            attr[a++] = EGL_DMA_BUF_PLANE0_OFFSET_EXT; attr[a++] = 0;
            attr[a++] = EGL_DMA_BUF_PLANE0_PITCH_EXT; attr[a++] = (EGLint)cd.pitch;
            if (c.modifier) {
                attr[a++] = EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT;
                attr[a++] = (EGLint)(c.modifier & 0xffffffffu);
                attr[a++] = EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT;
                attr[a++] = (EGLint)(c.modifier >> 32);
            }
            attr[a++] = EGL_NONE;
            EGLImageKHR im = ci(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT,
                                nullptr, attr);
            if (im == EGL_NO_IMAGE_KHR) {
                fprintf(stderr, "kms: EGLImage %d failed 0x%x\n", i,
                        eglGetError());
                ok = false;
                break;
            }
            glGenTextures(1, &buf_[i].tex);
            glBindTexture(GL_TEXTURE_2D, buf_[i].tex);
            it(GL_TEXTURE_2D, im);
            // The texture retains its EGLImage sibling. Keeping the image
            // handle too leaked whole scanout pools across VP restarts.
            if (!di(dpy, im)) {
                fprintf(stderr, "kms: EGLImage release failed 0x%x\n",
                        eglGetError());
                ok = false;
                break;
            }
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glGenFramebuffers(1, &buf_[i].fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, buf_[i].fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                   GL_TEXTURE_2D, buf_[i].tex, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                fprintf(stderr, "kms: buffer %d FBO INCOMPLETE on %s\n", i,
                        c.name);
                ok = false;
                break;
            }
            // Paint it once: a buffer that is still on screen must not flash
            // black when a flip lands late.
            glViewport(0, 0, w_, h_);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (!ok) {
            // Drop what this candidate managed to build and try the next.
            for (int i = 0; i < nbuf; i++) {
                if (buf_[i].fbo) glDeleteFramebuffers(1, &buf_[i].fbo);
                if (buf_[i].tex) glDeleteTextures(1, &buf_[i].tex);
                if (buf_[i].fb) drmModeRmFB(card_, buf_[i].fb);
                if (buf_[i].dmabuf > 0) close(buf_[i].dmabuf);
                if (buf_[i].handle) {
                    struct drm_mode_destroy_dumb dd;
                    memset(&dd, 0, sizeof dd);
                    dd.handle = buf_[i].handle;
                    ioctl(card_, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
                }
                buf_[i] = Buf();
                buf_[i].dmabuf = -1;
            }
            continue;
        }
        name_ = c.name;
        deep_ = c.fb != DRM_FORMAT_XRGB8888;
        fprintf(stderr, "kms: %d buffers on %s (%dx%d, pitch %u, mod 0x%llx)\n",
                nbuf, c.name, w_, h_, buf_[0].pitch,
                (unsigned long long)c.modifier);
        return true;
    }
    fprintf(stderr, "kms: no scanout format worked\n");
    return false;
}

bool KmsPresent::init(const KmsPresentCfg &cfg) {
    if (ready_) return true;
    if (cfg.cardFd < 0) {
        fprintf(stderr, "kms: no DRM fd\n");
        return false;
    }
    card_ = cfg.cardFd;
    cfgHz_ = cfg.targetHz;
    if (!findOutput(cfg.targetHz, cfg.width, cfg.height)) return false;
    // Live Colorspace changes: cache the property id and enable the atomic
    // client cap so setColorspace() can queue the change instead of blocking.
    csProp_ = find_prop_id(card_, conn_, DRM_MODE_OBJECT_CONNECTOR,
                           "Colorspace");
    atomicOk_ = drmSetClientCap(card_, DRM_CLIENT_CAP_ATOMIC, 1) == 0;
    fprintf(stderr, "kms: Colorspace live path: prop=%u atomic=%d\n",
            csProp_, atomicOk_ ? 1 : 0);
    w_ = mode_.hdisplay;
    h_ = mode_.vdisplay;
    nbuf_ = cfg.nbuf < 1 ? 1 :
            (cfg.nbuf > DisplayQueue::capacity ? DisplayQueue::capacity : cfg.nbuf);
    deep_ = cfg.depth >= 10;
    setConnectorProps(cfg);
    if (!makeBuffers(nbuf_)) return false;
    cur_ = 0;
    ready_ = true;
    clearStalePlanes();
    // The card plane is created ONCE, here, and composed hidden. Creating it on
    // the first INFO press (and removing it on close) is a VOP topology change
    // and that — not the pixels — is what stuttered the picture.
    {
        const char *e = getenv("ZION_CARD_PLANE");
        if (!(e && e[0] == '0')) initCardPlane(w_, h_);
    }
    return true;
}

bool KmsPresent::beginFrame() {
    if (!ready_) return false;
    if (buffered_) {
        std::unique_lock<std::mutex> lock(queueMutex_);
        if (!queueCv_.wait_for(lock, std::chrono::milliseconds(500), [&] {
                return queue_.hasFree() || queueStop_ || queueFailed_;
            })) {
            ++flipTimeout_;
            queueFailed_ = true;
            fprintf(stderr, "kms: buffered output stayed full for 500 ms\n");
            queueCv_.notify_all();
            return false;
        }
        if (queueStop_ || queueFailed_) return false;
        cur_ = queue_.acquire();
        glBindFramebuffer(GL_FRAMEBUFFER, buf_[cur_].fbo);
        return true;
    }
    // Reap the flip issued LAST frame before drawing into the next buffer. It
    // completed a whole frame interval ago, so the event is already on the fd;
    // this keeps the draw off the vblank deadline and guarantees only one flip is
    // ever in flight (this driver answers a second with -ENOMEM).
    if (flipPending_) {
        if (!waitFlip(100)) return false;
        flipPending_ = false;
    }
    applyPending();
    glBindFramebuffer(GL_FRAMEBUFFER, buf_[cur_].fbo);
    return true;
}

void KmsPresent::applyPending() {
    // DEFERRED CARD MERGE. The plane is updated here — the one point in the
    // frame with no flip in flight — so an INFO press never blocks on the
    // video. The video plane is untouched by this commit.
    if (cardHidePending_) {
        if (commitCard(0)) {
            cardOn_ = false;
            cardHidePending_ = false;
        }
    } else if (cardPending_) {
        if (commitCard(cardPendingFb_)) cardPending_ = false;
    }
    // FADE: one commit per step, at the frame boundary, on the plane's global
    // alpha. No pixels are touched, so a fade cannot cost a frame.
    if (fadeDir_ != 0) {
        fadeAlpha_ += fadeDir_ > 0 ? 10922 : -10922;
        if (fadeAlpha_ >= 65535) {
            fadeAlpha_ = 65535;
            fadeDir_ = 0;
        } else if (fadeAlpha_ <= 0) {
            fadeAlpha_ = 0;
            fadeDir_ = 0;
            // Only take the plane down when there is no alpha to fade with;
            // otherwise it stays composed at zero and costs no topology change.
            if (!ovlPropAlpha_) cardHidePending_ = true;
        }
        if (cardOn_ && cardCur_ >= 0)
            commitCard(cardBuf_[cardCur_].fb);
    }
    // Staged connector colorimetry: no flip is in flight here, so the atomic
    // commit is accepted and the change rides the frame this function is about
    // to draw. Doing it in the setter (mid-frame) was refused -EBUSY and fell
    // back to the legacy write, which blocks the flips for ~90-250 ms — the
    // black screen the user sees on a gamut switch.
    if (pendingCs_ >= 0) {
        const int v = pendingCs_;
        pendingCs_ = -1;
        bool applied = false;
        if (atomicOk_ && csProp_) {
            drmModeAtomicReq *req = drmModeAtomicAlloc();
            if (req &&
                drmModeAtomicAddProperty(req, conn_, csProp_,
                                         (uint64_t)v) >= 0) {
                const int arc = drmModeAtomicCommit(
                    card_, req, DRM_MODE_ATOMIC_NONBLOCK, nullptr);
                drmModeAtomicFree(req);
                fprintf(stderr,
                        "kms: Colorspace -> %d (atomic, frame boundary) "
                        "rc=%d\n", v, arc);
                applied = arc == 0;
            } else if (req) {
                drmModeAtomicFree(req);
            }
        }
        if (!applied) {
            const int rc = set_prop(card_, conn_, DRM_MODE_OBJECT_CONNECTOR,
                                    "Colorspace", (uint64_t)v);
            fprintf(stderr, "kms: Colorspace -> %d (legacy fallback) rc=%d\n",
                    v, rc);
        }
    }
}

void KmsPresent::onFlip(int, unsigned sequence, unsigned sec, unsigned usec,
                        void *data) {
    // An accepted event keeps its completion state alive even if its presenter
    // had to shut down after a timeout.
    std::unique_ptr<std::shared_ptr<FlipEvent>> token(
        static_cast<std::shared_ptr<FlipEvent> *>(data));
    FlipEvent &event = **token;
    event.sequence = sequence;
    event.ms = (double)sec * 1000.0 + (double)usec / 1000.0;
    event.done.store(true, std::memory_order_release);
}

int KmsPresent::queueFlip(int index) {
    auto *token = new std::shared_ptr<FlipEvent>(flipEvent_);
    const bool wasDone = flipEvent_->done.exchange(false);
    const int rc = drmModePageFlip(card_, crtc_, buf_[index].fb,
                                   DRM_MODE_PAGE_FLIP_EVENT, token);
    if (rc != 0) {
        flipEvent_->done.store(wasDone);
        delete token;
    }
    return rc;
}

bool KmsPresent::waitFlip(int timeoutMs) {
    drmEventContext ev;
    memset(&ev, 0, sizeof ev);
    ev.version = 2;
    ev.page_flip_handler = onFlip;
    const double deadline = mono_ms() + timeoutMs;
    while (!flipEvent_->done.load(std::memory_order_acquire) &&
           mono_ms() < deadline) {
        if (read_events(card_, &ev, 10) < 0 && errno != EINTR) break;
    }
    if (!flipEvent_->done.load(std::memory_order_acquire)) {
        ++flipTimeout_;
        fprintf(stderr, "kms: page flip did not complete within %d ms\n",
                timeoutMs);
        return false;
    }
    const unsigned sequence = flipEvent_->sequence;
    const double ms = flipEvent_->ms;
    std::lock_guard<std::mutex> lock(statsMutex_);
    if (!cadence_.observe(sequence))
        fprintf(stderr, "kms: non-increasing flip sequence %u\n", sequence);
    if (refreshSamples_++ == 0) {
        refreshFirstMs_ = ms;
        refreshFirstSeq_ = sequence;
    } else if (refreshSamples_ == 13) {
        const unsigned intervals = sequence - refreshFirstSeq_;
        const double elapsed = ms - refreshFirstMs_;
        if (intervals > 0 && elapsed > 0)
            fprintf(stderr, "kms: measured refresh %.3f ms (%.3f Hz), async\n",
                    elapsed / intervals, 1000.0 * intervals / elapsed);
    }
    return true;
}

bool KmsPresent::setRate(double hz) {
    if (buffered_) {
        fprintf(stderr, "kms: stop buffered presentation before changing rate\n");
        return false;
    }
    if (!ready_ || hz <= 0.0) return false;
    const double wasHz = cfgHz_;
    const int wantW = w_, wantH = h_;
    // A flip issued by the last endFrame may still be in flight. Land it first,
    // or we read a CRTC that is still scanning the PREVIOUS buffer and re-attach
    // that one instead of the frame we just drew.
    if (flipPending_) {
        if (!waitFlip(100)) return false;
        flipPending_ = false;
    }
    // findOutput() picks or synthesises the timing for this rate at the panel's
    // size and re-resolves connector/crtc (the same ones).
    if (!findOutput(hz, wantW, wantH)) return false;
    if (mode_.hdisplay != w_ || mode_.vdisplay != h_) {
        // A different size needs different buffers; leave it to init().
        cfgHz_ = wasHz;
        return false;
    }
    // RE-ATTACH THE FRAME ON THE GLASS. endFrame() advances cur_ AFTER flipping,
    // so buf_[cur_] is the NEXT buffer — never drawn, still the black that
    // makeBuffers() painted. Using it here blanked the panel the instant the
    // rate changed, which is why the transition screen vanished. Ask the CRTC
    // which of our buffers it is scanning and give that one back.
    const int drawn = last_ >= 0 ? last_ : cur_;
    unsigned onGlass = buf_[drawn].fb;
    drmModeCrtc *live = drmModeGetCrtc(card_, crtc_);
    if (live && live->buffer_id) {
        for (int i = 0; i < nbuf_; i++)
            if (buf_[i].fb == live->buffer_id) onGlass = buf_[i].fb;
    }
    if (live) drmModeFreeCrtc(live);
    uint32_t conns[1] = {(uint32_t)conn_};
    if (drmModeSetCrtc(card_, crtc_, onGlass, 0, 0, conns, 1, &mode_)) {
        cfgHz_ = wasHz;
        return false;
    }
    crtcSet_ = true;
    cfgHz_ = hz;
    cadence_.reset();
    refreshSamples_ = 0;
    fprintf(stderr, "kms: rate %.3f Hz, fb %u (the one on the glass) kept\n", hz,
            onGlass);
    return true;
}

bool KmsPresent::endFrame() {
    if (!ready_) return false;
    if (buffered_) {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (queueStop_ || queueFailed_) return false;
        if (!queue_.publish(cur_)) {
            queueFailed_ = true;
            fprintf(stderr, "kms: invalid buffered frame ownership\n");
            queueCv_.notify_all();
            return false;
        }
        queueCv_.notify_all();
        return true;
    }
    if (!presentBuffer(cur_)) return false;
    cur_ = (cur_ + 1) % nbuf_;
    return true;
}

bool KmsPresent::presentBuffer(int index) {
    last_ = index;
    if (!crtcSet_) {
        // ADOPT A CONFIGURED CRTC. If somebody already leaves this CRTC driving
        // a framebuffer at exactly this mode — the shell's transition screen,
        // while the player's presenter starts up — a SetCrtc here re-modesets
        // and the sink drops sync: that is the black between the transition
        // screen and the first film frame. A page flip replaces the picture in
        // one vblank and the film simply appears.
        drmModeCrtc *live = drmModeGetCrtc(card_, crtc_);
        bool sameMode = false;
        if (live && live->mode_valid && live->buffer_id != 0) {
            const drmModeModeInfo &a = live->mode;
            sameMode = a.clock == mode_.clock && a.htotal == mode_.htotal &&
                       a.vtotal == mode_.vtotal &&
                       a.hdisplay == mode_.hdisplay &&
                       a.vdisplay == mode_.vdisplay;
        }
        if (live) drmModeFreeCrtc(live);
        if (sameMode &&
            queueFlip(index) == 0) {
            crtcSet_ = true;
            flipPending_ = true;
            fprintf(stderr, "kms: adopted the configured CRTC with a flip\n");
            return true;
        }
        uint32_t conns[1] = {(uint32_t)conn_};
        int rc = drmModeSetCrtc(card_, crtc_, buf_[index].fb, 0, 0, conns, 1,
                                &mode_);
        if (rc != 0 && synth_) {
            // A synthesised rate is a guess until the sink locks to it. Never
            // leave the screen dark on a guess.
            fprintf(stderr,
                    "kms: synthesised %.3f Hz refused (rc=%d); falling back to "
                    "the EDID mode\n", cfgHz_, rc);
            mode_ = edidMode_;
            synth_ = false;
            rc = drmModeSetCrtc(card_, crtc_, buf_[index].fb, 0, 0, conns, 1,
                                &mode_);
        }
        fprintf(stderr, "kms: SetCrtc rc=%d fb=%u %dx%d %s\n", rc, buf_[index].fb,
                w_, h_, synth_ ? "(synthesised rate)" : "");
        if (rc != 0) return false;
        crtcSet_ = true;
    } else {
        // SYNCHRONOUS flip, applied at the next vblank. Async was tried and
        // rejected: it applies wherever the draw happens to finish, so the
        // switch lands mid-scan and the picture jitters even while the flip
        // cadence looks perfect in the log. Waiting here for the CURRENT flip
        // would add a vblank to the draw, which is why the previous flip is
        // reaped in beginFrame() instead.
        //
        // DRAIN FIRST. A flip this file did not reap — the shell stopped
        // drawing while another process owned the display — stays queued, and
        // the kernel answers EBUSY for a flip it would otherwise accept. That
        // was the "flip refused" on the way back to the library, which fell
        // through to a full SetCrtc and a mode relock.
        {
            for (int guard = 0; guard < 8; guard++) {
                drmEventContext ev;
                memset(&ev, 0, sizeof ev);
                ev.version = 2;
                ev.page_flip_handler = onFlip;
                if (read_events(card_, &ev, 0) <= 0) break;
            }
        }
        int rc = queueFlip(index);
        if (rc == -EBUSY || rc == -ENOMEM) {
            // A flip is still pending: consume its event properly, then retry.
            if (!waitFlip(100)) return false;
            rc = queueFlip(index);
        }
        if (rc != 0) {
            static int warned = 0;
            flipFail_++;
            if (warned++ < 3)
                fprintf(stderr, "kms: PageFlip rc=%d (fb %u)\n", rc,
                        buf_[index].fb);
            return false;       // do NOT advance the buffer on a failed flip
        }
        flipPending_ = true;
        // Flip cadence, so a synthesised rate can be checked against what the
        // panel actually does, and CMA, so memory pressure is visible.
        {
            const double now = mono_ms();
            if (lastFlip_ > 0) {
                const double d = now - lastFlip_;
                sumMs_ += d;
                if (d > maxMs_) maxMs_ = d;
                winN_++;
            }
            lastFlip_ = now;
            if (++repN_ >= 100) {
                repN_ = 0;
                fprintf(stderr,
                        "kms: flips %ld mean %.2f ms max %.2f ms | fail %ld "
                        "timeout %ld repeats %llu | cmaFree %ld kB | sync\n",
                        winN_, winN_ ? sumMs_ / winN_ : 0.0, maxMs_,
                        flipFail_.load(), flipTimeout_.load(),
                        (unsigned long long)cadence_.repeats(), cma_free_kb());
                winN_ = 0;
                sumMs_ = 0;
                maxMs_ = 0;
            }
        }
    }
    return true;
}

bool KmsPresent::enableBuffered(int prefill) {
    if (!ready_ || crtcSet_ || buffered_ || prefill < 1 ||
        prefill > nbuf_ - 2) {
        fprintf(stderr, "kms: invalid buffered presenter configuration\n");
        return false;
    }
    // Keep readiness checks safe even if another DRM reader does not share
    // this implementation's event-read mutex.
    savedFdFlags_ = fcntl(card_, F_GETFL);
    if (savedFdFlags_ < 0 ||
        fcntl(card_, F_SETFL, savedFdFlags_ | O_NONBLOCK) < 0) {
        fprintf(stderr, "kms: cannot make event reads nonblocking: %s\n",
                strerror(errno));
        savedFdFlags_ = -1;
        return false;
    }
    queue_.reset(nbuf_, prefill);
    queueStop_ = queueFailed_ = false;
    buffered_ = true;
    try {
        displayThread_ = std::thread(&KmsPresent::displayLoop, this);
    } catch (const std::system_error &e) {
        buffered_ = false;
        if (fcntl(card_, F_SETFL, savedFdFlags_) < 0)
            perror("kms: restore DRM fd flags");
        savedFdFlags_ = -1;
        fprintf(stderr, "kms: cannot start display thread: %s\n", e.what());
        return false;
    }
    fprintf(stderr, "kms: buffered output, %d buffers, %d-frame prefill\n",
            nbuf_, prefill);
    return true;
}

void KmsPresent::suspendBuffered() {
    if (!displayThread_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        queueStop_ = true;
        queueCv_.notify_all();
    }
    displayThread_.join();
}

void KmsPresent::displayLoop() {
    for (;;) {
        int index;
        bool ok;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [&] {
                return queueStop_ || queueFailed_ || queue_.canPresent();
            });
            if (queueStop_ || queueFailed_) return;
            index = queue_.next();
            applyPending();
            ok = presentBuffer(index);
        }
        if (ok && flipPending_) {
            ok = waitFlip(100);
            if (ok) flipPending_ = false;
        }
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (!ok || !queue_.complete(index)) {
                queueFailed_ = true;
                fprintf(stderr, "kms: buffered display stopped after flip failure\n");
                queueCv_.notify_all();
                return;
            }
            queueCv_.notify_all();
        }
    }
}

bool KmsPresent::setHdrMetadata(bool on, unsigned maxCll, unsigned maxFall) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (!ready_) return false;
    if (hdrBlob_) {
        drmModeDestroyPropertyBlob(card_, hdrBlob_);
        hdrBlob_ = 0;
    }
    if (!on) {
        set_prop(card_, conn_, DRM_MODE_OBJECT_CONNECTOR, "HDR_OUTPUT_METADATA",
                 0);
        hdrOn_ = false;
        return true;
    }
    HdrOutputMetadata md;
    memset(&md, 0, sizeof md);
    md.metadata_type = 0;                 // static metadata type 1
    md.hdmi_metadata_type1.hdr10.eotf = 2;      // PQ: this is what puts the sink in HDR
    md.hdmi_metadata_type1.hdr10.metadata_type = 0;
    // BT.2020 primaries and D65, in 0.00002 units of x/y.
    const unsigned short p[3][2] = {{35400, 14600}, {8500, 39850}, {6550, 2300}};
    for (int i = 0; i < 3; i++) {
        md.hdmi_metadata_type1.hdr10.display_primaries[i].x = p[i][0];
        md.hdmi_metadata_type1.hdr10.display_primaries[i].y = p[i][1];
    }
    md.hdmi_metadata_type1.hdr10.white_point.x = 15635;
    md.hdmi_metadata_type1.hdr10.white_point.y = 16450;
    md.hdmi_metadata_type1.hdr10.max_display_mastering_luminance = 1000;
    md.hdmi_metadata_type1.hdr10.min_display_mastering_luminance = 1;   // 0.0001
    md.hdmi_metadata_type1.hdr10.max_cll = (unsigned short)maxCll;
    md.hdmi_metadata_type1.hdr10.max_fall = (unsigned short)maxFall;
    if (drmModeCreatePropertyBlob(card_, &md, sizeof md, &hdrBlob_) != 0) {
        fprintf(stderr, "kms: HDR metadata blob failed\n");
        return false;
    }
    if (set_prop(card_, conn_, DRM_MODE_OBJECT_CONNECTOR, "HDR_OUTPUT_METADATA",
                 hdrBlob_) != 0) {
        fprintf(stderr, "kms: HDR_OUTPUT_METADATA not accepted\n");
        return false;
    }
    hdrOn_ = true;
    fprintf(stderr, "kms: HDR static metadata set (PQ, BT.2020/D65, 1000/0.0001, "
                    "CLL %u FALL %u)\n", maxCll, maxFall);
    return true;
}

bool KmsPresent::onGlass() const {
    if (!ready_ || !crtc_ || card_ < 0) return false;
    drmModeCrtc *live = drmModeGetCrtc(card_, crtc_);
    if (!live) return true;         // cannot tell: assume ours, keep the memory
    unsigned id = live->buffer_id;
    drmModeFreeCrtc(live);
    if (!id) return false;
    for (int i = 0; i < nbuf_; i++)
        if (buf_[i].fb == id) return true;
    return false;
}

// A composed plane OUTLIVES the process that created it: after a restart the
// zeroed card plane was still on the glass, painting black over everything, and
// no code was left to turn it off. Every presenter start clears any overlay
// plane already bound to this CRTC before it draws a single frame.
void KmsPresent::clearStalePlanesUnused() {
    if (!atomicOk_ || card_ < 0 || !crtc_) return;
    drmModePlaneRes *res = drmModeGetPlaneResources(card_);
    if (!res) return;
    for (uint32_t i = 0; i < res->count_planes; i++) {
        drmModePlane *p = drmModeGetPlane(card_, res->planes[i]);
        if (!p) continue;
        if (p->crtc_id != crtc_) {
            drmModeFreePlane(p);
            continue;
        }
        const uint32_t typeId =
            find_prop_id(card_, p->plane_id, DRM_MODE_OBJECT_PLANE, "type");
        uint64_t type = 0;
        if (typeId) {
            drmModeObjectProperties *pr = drmModeObjectGetProperties(
                card_, p->plane_id, DRM_MODE_OBJECT_PLANE);
            if (pr) {
                for (uint32_t k = 0; k < pr->count_props; k++)
                    if (pr->props[k] == typeId) type = pr->prop_values[k];
                drmModeFreeObjectProperties(pr);
            }
        }
        // type 1 = OVERLAY. The primary/legacy plane belongs to the CRTC and
        // must not be touched here.
        if (type == DRM_PLANE_TYPE_OVERLAY) {
            const uint32_t crtcId = find_prop_id(card_, p->plane_id,
                                                 DRM_MODE_OBJECT_PLANE,
                                                 "CRTC_ID");
            const uint32_t fbId = find_prop_id(card_, p->plane_id,
                                               DRM_MODE_OBJECT_PLANE, "FB_ID");
            if (crtcId && fbId) {
                drmModeAtomicReq *req = drmModeAtomicAlloc();
                if (req) {
                    drmModeAtomicAddProperty(req, p->plane_id, crtcId, 0);
                    drmModeAtomicAddProperty(req, p->plane_id, fbId, 0);
                    const int rc = drmModeAtomicCommit(
                        card_, req, DRM_MODE_ATOMIC_NONBLOCK, nullptr);
                    drmModeAtomicFree(req);
                    fprintf(stderr, "kms: stale overlay plane %u cleared (rc=%d)\n",
                            p->plane_id, rc);
                }
            }
        }
        drmModeFreePlane(p);
    }
    drmModeFreePlaneResources(res);
}

// DISABLED. The overlay-plane card is not part of the shipping path: on this
// driver a plane commit from a legacy-configured CRTC returns EINVAL, and a
// composed plane that outlives its process paints black over the UI. The code
// stays for the day the presenter moves to atomic, but it never runs.
bool KmsPresent::initCardPlane(int w, int h) {
    cardTried_ = true;
    (void)w;
    (void)h;
    return false;
}

void KmsPresent::clearStalePlanes() {}

bool KmsPresent::initCardPlaneUnused(int w, int h) {
    cardTried_ = true;
    if (!atomicOk_ || card_ < 0 || !crtc_) return false;
    drmModePlaneRes *res = drmModeGetPlaneResources(card_);
    if (!res) return false;
    uint32_t chosen = 0;
    for (uint32_t i = 0; i < res->count_planes && !chosen; i++) {
        drmModePlane *p = drmModeGetPlane(card_, res->planes[i]);
        if (!p) continue;
        if (!(p->possible_crtcs & (1u << 0)) && p->crtc_id && p->crtc_id != crtc_) {
            drmModeFreePlane(p);
            continue;
        }
        bool fmt = false;
        for (uint32_t f = 0; f < p->count_formats; f++)
            if (p->formats[f] == DRM_FORMAT_ARGB8888) fmt = true;
        // An overlay plane, not the primary the video owns.
        if (fmt && p->crtc_id == 0) chosen = p->plane_id;
        drmModeFreePlane(p);
    }
    drmModeFreePlaneResources(res);
    if (!chosen) {
        fprintf(stderr, "kms: no overlay plane for the card (GPU overlay kept)\n");
        return false;
    }
    ovlId_ = chosen;
    ovlPropCrtc_ = find_prop_id(card_, ovlId_, DRM_MODE_OBJECT_PLANE, "CRTC_ID");
    ovlPropFb_ = find_prop_id(card_, ovlId_, DRM_MODE_OBJECT_PLANE, "FB_ID");
    ovlPropX_ = find_prop_id(card_, ovlId_, DRM_MODE_OBJECT_PLANE, "CRTC_X");
    ovlPropY_ = find_prop_id(card_, ovlId_, DRM_MODE_OBJECT_PLANE, "CRTC_Y");
    ovlPropW_ = find_prop_id(card_, ovlId_, DRM_MODE_OBJECT_PLANE, "CRTC_W");
    ovlPropH_ = find_prop_id(card_, ovlId_, DRM_MODE_OBJECT_PLANE, "CRTC_H");
    ovlPropSrcX_ = find_prop_id(card_, ovlId_, DRM_MODE_OBJECT_PLANE, "SRC_X");
    ovlPropSrcY_ = find_prop_id(card_, ovlId_, DRM_MODE_OBJECT_PLANE, "SRC_Y");
    ovlPropSrcW_ = find_prop_id(card_, ovlId_, DRM_MODE_OBJECT_PLANE, "SRC_W");
    ovlPropSrcH_ = find_prop_id(card_, ovlId_, DRM_MODE_OBJECT_PLANE, "SRC_H");
    ovlPropZ_ = find_prop_id(card_, ovlId_, DRM_MODE_OBJECT_PLANE, "zpos");
    ovlPropAlpha_ = find_prop_id(card_, ovlId_, DRM_MODE_OBJECT_PLANE, "alpha");
    if (!ovlPropCrtc_ || !ovlPropFb_ || !ovlPropW_ || !ovlPropH_ ||
        !ovlPropSrcW_ || !ovlPropSrcH_) {
        fprintf(stderr, "kms: overlay plane %u lacks the properties a card needs\n",
                ovlId_);
        return false;
    }
    // ONE buffer, not two: patches are written in place into the buffer that is
    // on the glass, so there is no back buffer to manage.
    for (int i = 0; i < 1; i++) {
        struct drm_mode_create_dumb cd;
        memset(&cd, 0, sizeof cd);
        cd.width = (unsigned)w;
        cd.height = (unsigned)h;
        cd.bpp = 32;
        if (ioctl(card_, DRM_IOCTL_MODE_CREATE_DUMB, &cd) < 0) {
            perror("kms: card CREATE_DUMB");
            return false;
        }
        cardBuf_[i].handle = cd.handle;
        cardBuf_[i].pitch = cd.pitch;
        cardBuf_[i].size = (size_t)cd.pitch * h;
        uint32_t hs[4] = {cd.handle, 0, 0, 0};
        uint32_t ps[4] = {cd.pitch, 0, 0, 0};
        uint32_t os[4] = {0, 0, 0, 0};
        if (drmModeAddFB2(card_, w, h, DRM_FORMAT_ARGB8888, hs, ps, os,
                          &cardBuf_[i].fb, 0) < 0) {
            perror("kms: card AddFB2");
            return false;
        }
        struct drm_mode_map_dumb md;
        memset(&md, 0, sizeof md);
        md.handle = cd.handle;
        if (ioctl(card_, DRM_IOCTL_MODE_MAP_DUMB, &md) < 0) {
            perror("kms: card MAP_DUMB");
            return false;
        }
        cardBuf_[i].map = mmap(nullptr, cardBuf_[i].size, PROT_READ | PROT_WRITE,
                            MAP_SHARED, card_, md.offset);
        if (cardBuf_[i].map == MAP_FAILED) {
            cardBuf_[i].map = nullptr;
            perror("kms: card mmap");
            return false;
        }
    }
    cardW_ = w;
    cardH_ = h;
    cardReady_ = true;
    // Buffers exist from start-up, but the plane is NOT composed until there is
    // a card to show. Composing it at boot put a zeroed (opaque, depending on
    // the plane's blend mode) buffer over the whole screen — the UI vanished.
    cardCur_ = -1;
    cardOn_ = false;
    fadeAlpha_ = 0;
    fprintf(stderr, "kms: card plane %u ready (%dx%d, ARGB8888), not composed\n",
            ovlId_, w, h);
    return true;
}

bool KmsPresent::commitCard(unsigned fb) {
    if (!cardReady_) return false;
    drmModeAtomicReq *req = drmModeAtomicAlloc();
    if (!req) return false;
    bool ok = true;
    auto add = [&](uint32_t prop, uint64_t val) {
        if (!prop) return;
        if (drmModeAtomicAddProperty(req, ovlId_, prop, val) < 0) ok = false;
    };
    add(ovlPropCrtc_, fb ? crtc_ : 0);
    add(ovlPropFb_, fb);
    if (fb) {
        add(ovlPropX_, 0);
        add(ovlPropY_, 0);
        add(ovlPropW_, (uint64_t)cardW_);
        add(ovlPropH_, (uint64_t)cardH_);
        add(ovlPropSrcX_, 0);
        add(ovlPropSrcY_, 0);
        add(ovlPropSrcW_, (uint64_t)cardW_ << 16);
        add(ovlPropSrcH_, (uint64_t)cardH_ << 16);
        add(ovlPropZ_, 1);   // above the video plane
        // Global plane alpha: the fade is this value, not repainted pixels.
        if (ovlPropAlpha_) add(ovlPropAlpha_, (uint64_t)fadeAlpha_);
    }
    const uint32_t flags = DRM_MODE_ATOMIC_NONBLOCK;
    const int rc = ok ? drmModeAtomicCommit(card_, req, flags, nullptr) : -1;
    drmModeAtomicFree(req);
    if (rc != 0) {
        static int fails = 0;
        if (fails++ < 3)
            fprintf(stderr, "kms: card plane commit failed %d (%s)\n", rc,
                    strerror(errno));
        return false;
    }
    return true;
}

bool KmsPresent::showCard(const void *bgra, int w, int h, int stride) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (!bgra || w <= 0 || h <= 0 || stride < w * 4) return false;
    if (!cardReady_) {
        if (cardTried_) return false;      // already refused once
        if (!initCardPlane(w, h)) return false;
    }
    if (w != cardW_ || h != cardH_) return false;
    // The plane is already composed (at alpha 0 from start-up). A show is: put
    // the pixels into the live buffer, then fade the plane's alpha up.
    CardBuf &cur = cardBuf_[0];
    if (!cur.map) return false;
    const unsigned char *src = (const unsigned char *)bgra;
    for (int y = 0; y < h; y++)
        memcpy((unsigned char *)cur.map + (size_t)y * cur.pitch,
               src + (size_t)y * stride, (size_t)w * 4);
    cardCur_ = 0;
    if (!cardOn_) {
        // First content: compose the plane now, hidden, and let beginFrame
        // fade it in. This is the only topology change this path ever makes.
        cardPendingFb_ = cardBuf_[0].fb;
        cardPending_ = true;
        cardOn_ = true;
        fadeAlpha_ = 0;
    }
    if (ovlPropAlpha_) fadeDir_ = 1;   // fade in; no commit for the pixels
    return true;
}

bool KmsPresent::cardPatch(int x, int y, int w, int h, const void *px,
                           int stride) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (!cardReady_ || !cardOn_ || cardCur_ < 0 || !px) return false;
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > cardW_ ||
        y + h > cardH_ || stride < w * 4)
        return false;
    CardBuf &cur = cardBuf_[cardCur_];
    for (int r = 0; r < h; r++)
        memcpy((unsigned char *)cur.map + (size_t)(y + r) * cur.pitch +
                   (size_t)x * 4,
               (const unsigned char *)px + (size_t)r * stride, (size_t)w * 4);
    return true;
}

void KmsPresent::hideCard() {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (!cardReady_ || !cardOn_) return;
    // Fade to transparent and LEAVE the plane composed at alpha 0. Taking it
    // down is a topology change — the very thing that made every press and
    // every close stutter.
    if (ovlPropAlpha_) {
        fadeDir_ = -1;
    } else {
        cardHidePending_ = true;   // no alpha property: the only option is off
    }
    cardPending_ = false;
}

void KmsPresent::shutdown() {
    suspendBuffered();
    buffered_ = false;
    if (flipPending_ && !waitFlip(500))
        fprintf(stderr, "kms: shutting down with an unconfirmed flip\n");
    if (savedFdFlags_ >= 0) {
        if (fcntl(card_, F_SETFL, savedFdFlags_) < 0)
            perror("kms: restore DRM fd flags");
        savedFdFlags_ = -1;
    }
    for (int i = 0; i < nbuf_; i++) {
        if (buf_[i].fbo) glDeleteFramebuffers(1, &buf_[i].fbo);
        if (buf_[i].tex) glDeleteTextures(1, &buf_[i].tex);
        if (buf_[i].fb) drmModeRmFB(card_, buf_[i].fb);
        if (buf_[i].dmabuf > 0) close(buf_[i].dmabuf);
        if (buf_[i].handle) {
            struct drm_mode_destroy_dumb dd;
            memset(&dd, 0, sizeof dd);
            dd.handle = buf_[i].handle;
            ioctl(card_, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
        }
        buf_[i] = Buf();
        buf_[i].dmabuf = -1;
    }
    for (int i = 0; i < 2; i++) {
        if (cardBuf_[i].map) munmap(cardBuf_[i].map, cardBuf_[i].size);
        if (cardBuf_[i].fb) drmModeRmFB(card_, cardBuf_[i].fb);
        if (cardBuf_[i].handle) {
            struct drm_mode_destroy_dumb dd;
            memset(&dd, 0, sizeof dd);
            dd.handle = cardBuf_[i].handle;
            ioctl(card_, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
        }
        cardBuf_[i] = CardBuf();
    }
    cardReady_ = cardOn_ = false;
    cardCur_ = -1;
    if (hdrBlob_) drmModeDestroyPropertyBlob(card_, hdrBlob_);
    hdrBlob_ = 0;
    nbuf_ = 0;
    crtcSet_ = false;
    ready_ = false;
    cadence_.reset();
    refreshSamples_ = 0;
    flipPending_ = false;
    flipEvent_ = std::make_shared<FlipEvent>();
}

}  // namespace uq
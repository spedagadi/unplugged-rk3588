#include "vp_engine.h"
#include "router.h"
#include "capture_device.h"
#include "capture_timing.h"

#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <cstdio>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstring>
#include <climits>

#include "../render/fused_shader.h"

#ifndef V4L2_PIX_FMT_NV20
#define V4L2_PIX_FMT_NV20 v4l2_fourcc('N', 'V', '2', '0')
#endif
#ifndef V4L2_PIX_FMT_NV15
#define V4L2_PIX_FMT_NV15 v4l2_fourcc('N', 'V', '1', '5')
#endif
#ifndef DRM_FORMAT_R8
#define DRM_FORMAT_R8 0x20203852u
#endif

typedef void (*PFN_EGL_IMAGE_TARGET_TEX)(GLenum, void *);

namespace uq {

// The FULL signal label. The container tells us what the source is sending:
// LLDV (player-led) arrives as an 8-bit 4:2:2 BT.2020 signal with the RPU
// already applied — exactly what this receiver hands us — while a TV-led stream
// comes as 8-bit 4:4:4, and a 10-bit 4:2:2 DV stream can only be reported by its
// depth. Never shortened here: the compact status line shortens it itself.
const char *VpEngine::signalLabel() const {
    switch (signal_) {
        case Signal::Sdr:
            return "SDR";
        case Signal::Hdr10:
            return "HDR10";
        case Signal::Dv:
            switch (fmt_) {
                case PixelFormat::NV16_8_422: return "Dolby Vision LLDV";
                case PixelFormat::NV24_8_444: return "Dolby Vision (TV-led)";
                case PixelFormat::NV20_10_422: return "Dolby Vision (10-bit)";
                default: return "Dolby Vision";
            }
        default:
            return "\xe2\x80\x94";   // em dash: nothing identified yet
    }
}

bool VpEngine::openDevice(const char *dev) {
    fd_ = open(dev, O_RDWR | O_CLOEXEC);
    if (fd_ < 0) {
        perror("vp: open");
        return false;
    }
    v4l2_format fmt;
    memset(&fmt, 0, sizeof fmt);
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (ioctl(fd_, VIDIOC_G_FMT, &fmt) < 0) {
        perror("vp: G_FMT");
        return false;
    }
    fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
    fmt.fmt.pix_mp.num_planes = 1;
    // CHOOSE the capture format — do not inherit the driver's current one. The
    // receiver keeps whatever format the previous stream negotiated, and an
    // 8-bit one throws away the source's depth: measured with a BT.2020 (DV)
    // source captured as NV16 8-bit 4:2:2. 10-bit 4:2:2 (NV20) is what the
    // renderer's DV path wants; the rest are fallbacks for sources the receiver
    // will only deliver in a narrower layout.
    bool selected = false;
    for (int attempt = 0; attempt < 10 && !selected; ++attempt) {
        static const unsigned kWant[] = {V4L2_PIX_FMT_NV20, V4L2_PIX_FMT_NV15,
                                         V4L2_PIX_FMT_NV24, V4L2_PIX_FMT_NV16,
                                         V4L2_PIX_FMT_NV12};
        bool busy = false;
        for (unsigned w : kWant) {
            v4l2_format t = fmt;
            t.fmt.pix_mp.pixelformat = w;
            t.fmt.pix_mp.field = V4L2_FIELD_NONE;
            t.fmt.pix_mp.num_planes = 1;
            if (ioctl(fd_, VIDIOC_S_FMT, &t) == 0) {
                if (t.fmt.pix_mp.pixelformat != w) continue;
                fmt = t;
                selected = true;
                fprintf(stderr, "vp: capture format '%c%c%c%c' accepted\n",
                        (char)(w & 0xff), (char)((w >> 8) & 0xff),
                        (char)((w >> 16) & 0xff), (char)((w >> 24) & 0xff));
                break;
            }
            if (errno == EBUSY) busy = true;
        }
        if (!selected && busy && attempt < 9) usleep(200 * 1000);
        else if (!selected) break;
    }
    if (!selected) {
        fprintf(stderr, "vp: no supported capture format available\n");
        return false;
    }
    // The RX's stream teardown after a mode switch is asynchronous; retry
    // briefly on EBUSY rather than treating it as a hard failure.
    bool fmtOk = false;
    for (int i = 0; i < 10; i++) {
        if (ioctl(fd_, VIDIOC_S_FMT, &fmt) == 0) {
            fmtOk = true;
            break;
        }
        if (errno != EBUSY) break;
        usleep(200 * 1000);
    }
    if (!fmtOk) {
        perror("vp: S_FMT");
        return false;
    }
    if (ioctl(fd_, VIDIOC_G_FMT, &fmt) < 0) {
        perror("vp: G_FMT2");
        return false;
    }
    srcW_ = (int)fmt.fmt.pix_mp.width;
    srcH_ = (int)fmt.fmt.pix_mp.height;
    stride_ = (int)fmt.fmt.pix_mp.plane_fmt[0].bytesperline;
    if (!validateCaptureTiming("allocating capture buffers")) return false;
    switch (fmt.fmt.pix_mp.pixelformat) {
        case V4L2_PIX_FMT_NV24:
            rows_ = 3.0f;
            fmt_ = PixelFormat::NV24_8_444;
            eightBit_ = true;
            break;
        case V4L2_PIX_FMT_NV16:
            rows_ = 2.0f;
            fmt_ = PixelFormat::NV16_8_422;
            eightBit_ = true;
            break;
        case V4L2_PIX_FMT_NV12:
            rows_ = 1.5f;
            fmt_ = PixelFormat::NV12_8_420;
            eightBit_ = true;
            break;
        case V4L2_PIX_FMT_NV20:
            rows_ = 2.0f;   // NV20
            fmt_ = PixelFormat::NV20_10_422;
            eightBit_ = false;
            break;
        case V4L2_PIX_FMT_NV15:
            rows_ = 1.5f;
            fmt_ = PixelFormat::NV15_10_420;
            eightBit_ = false;
            break;
        default:
            fprintf(stderr, "vp: driver returned unsupported capture format 0x%08x\n",
                    fmt.fmt.pix_mp.pixelformat);
            return false;
    }

    // ---- signal classification ---------------------------------------------
    // Older receivers may leave xfer_func invalid. Preserve the existing
    // BT.2020/depth heuristic in that case; it is not proof of HDR type.
    {
        const unsigned cs = (unsigned)fmt.fmt.pix_mp.colorspace;
        const unsigned xf = (unsigned)fmt.fmt.pix_mp.xfer_func;
        transferReported_ = capture_transfer_reported(xf);
        signal_ = classify_capture_signal(cs, xf, eightBit_);
        fprintf(stderr,
                "vp: signal colorspace=%u xfer=%u quant=%u -> %s%s%s\n",
                (unsigned)cs, (unsigned)xf, (unsigned)fmt.fmt.pix_mp.quantization,
                signal_ == Signal::Dv ? "DV (BT.2020, no static metadata)"
              : signal_ == Signal::Hdr10 ? "HDR10"
              : signal_ == Signal::Sdr ? "SDR" : "unknown",
                eightBit_ ? " (8-bit capture)" : " (10-bit capture)",
                transferReported_ ? "" : " [xfer not reported; inferred]");
    }
    if (!input_desc_from_v4l2(
            (uint32_t)fmt.fmt.pix_mp.pixelformat,
            (uint32_t)fmt.fmt.pix_mp.colorspace,
            (uint32_t)fmt.fmt.pix_mp.xfer_func,
            (uint32_t)fmt.fmt.pix_mp.quantization, srcW_, srcH_,
            &inputDesc_))
        fprintf(stderr, "vp: capture descriptor has an unsupported pixel format\n");

    v4l2_requestbuffers req;
    memset(&req, 0, sizeof req);
    req.count = 8;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    req.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd_, VIDIOC_REQBUFS, &req) < 0) {
        perror("vp: REQBUFS");
        return false;
    }
    nbuf_ = (int)req.count;
    ptr_.resize(nbuf_);
    len_.resize(nbuf_);
    dmafd_.resize(nbuf_, -1);
    for (int i = 0; i < nbuf_; i++) {
        v4l2_buffer b;
        memset(&b, 0, sizeof b);
        v4l2_plane pl[VIDEO_MAX_PLANES];
        memset(pl, 0, sizeof pl);
        b.type = req.type;
        b.memory = req.memory;
        b.index = i;
        b.m.planes = pl;
        b.length = 1;
        if (ioctl(fd_, VIDIOC_QUERYBUF, &b) < 0) {
            perror("vp: QUERYBUF");
            return false;
        }
        ptr_[i] = (unsigned char *)mmap(nullptr, pl[0].length,
                                        PROT_READ | PROT_WRITE, MAP_SHARED,
                                        fd_, pl[0].m.mem_offset);
        len_[i] = pl[0].length;
        if (ptr_[i] == MAP_FAILED) {
            ptr_[i] = nullptr;
            perror("vp: mmap");
            return false;
        }
        struct v4l2_exportbuffer ex;
        memset(&ex, 0, sizeof ex);
        ex.type = req.type;
        ex.index = i;
        ex.plane = 0;
        if (ioctl(fd_, VIDIOC_EXPBUF, &ex) < 0) {
            perror("vp: EXPBUF");
            return false;
        }
        dmafd_[i] = ex.fd;
        if (ioctl(fd_, VIDIOC_QBUF, &b) < 0) {
            perror("vp: QBUF");
            return false;
        }
    }
    v4l2_event_subscription sub{};
    sub.type = V4L2_EVENT_SOURCE_CHANGE;
    if (ioctl(fd_, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0)
        perror("vp: subscribe source change (stall recovery remains enabled)");
    return true;
}

bool VpEngine::importBuffers() {
    EGLDisplay dpy = eglGetCurrentDisplay();
    if (dpy == EGL_NO_DISPLAY) return false;
    // The import is a single R8 image spanning the whole buffer (stride wide,
    // rows of the frame tall), so its dimensions are derived, not given. Print
    // them: an EGL refusal here is almost always a size/pitch the driver will
    // not accept, and the failure line alone cannot tell which.
    fprintf(stderr,
            "vp: import %dx%d stride=%d rows=%d nbuf=%d fmt=%d -> R8 %dx%d\n",
            srcW_, srcH_, stride_, (int)rows_, nbuf_, (int)fmt_, stride_,
            (int)(srcH_ * rows_));
    auto createImage =
        (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    auto targetTex =
        (PFN_EGL_IMAGE_TARGET_TEX)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    destroyImage_ =
        (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    if (!createImage || !targetTex) return false;
    tex_.resize(nbuf_);
    img_.resize(nbuf_);
    for (int i = 0; i < nbuf_; i++) {
        EGLint attr[] = {
            EGL_LINUX_DRM_FOURCC_EXT, (EGLint)DRM_FORMAT_R8,
            EGL_WIDTH, stride_,
            EGL_HEIGHT, (EGLint)(srcH_ * rows_),
            EGL_DMA_BUF_PLANE0_FD_EXT, dmafd_[i],
            EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
            EGL_DMA_BUF_PLANE0_PITCH_EXT, stride_,
            EGL_NONE,
        };
        img_[i] = createImage(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT,
                              nullptr, attr);
        if (img_[i] == EGL_NO_IMAGE_KHR) {
            fprintf(stderr, "vp: eglCreateImage failed buffer %d (egl 0x%x)\n",
                    i, (unsigned)eglGetError());
            return false;
        }
        glGenTextures(1, &tex_[i]);
        glBindTexture(GL_TEXTURE_2D, tex_[i]);
        targetTex(GL_TEXTURE_2D, img_[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    return true;
}


// Push the UI's settings into the renderer. The renderer owns everything from
// the unpack onward; these are the dials it must not guess.
void VpEngine::pushSettings()
{
    if (!zr_) return;
    zion_render_setup(zr_, srcW_, srcH_);
    if (router_) {
        // The router is the single source of truth: web/remote changes land in
        // its structs and this is where they reach the renderer.
        router_->bind(zr_);
        return;
    }
    zion_render_params(zr_, tone_.sdrNits, tone_.exposure,
                       tone_.ceilNits > 0.0f ? tone_.ceilNits
                                             : 4.8f * tone_.sdrNits,
                       tone_.gamutCap, tone_.refWhite, grade_.on, grade_.g,
                       grade_.R, grade_.toe, grade_.knee, grade_.guard,
                       grade_.hiKnee, grade_.hiDesat, grade_.blackFloor);
    // VP runs the cheap MC fused into the deband (MPC-BE's own); the full pass
    // is the 24 Hz profile and is off here.
    struct zion_post post = {0};
    post.ditherOn = 0;
    post.ditherGrain = 0.0f;
    post.debandOn = 1;
    post.debandThreshold = 32.0f;
    post.debandRange = 12.0f;
    post.debandGrain = 0.0f;
    post.mcOn = 0;
    post.debandMcOn = 1;
    post.mcStrength = 0.15f;
    post.mcZoneLo = 0.15f;
    post.mcRatioCap = 1.4f;
    post.nlsOn = nls_.enabled ? 1 : 0;
    post.nlsStrength = nls_.strength;
    post.nlsCenter = nls_.center;
    post.nlsCurve = nls_.curve;
    post.nlsAxis = nls_.axis;
    post.nlsSplit = nls_.split;
    post.nlsMaxStretch = nls_.maxStretch > 0.0f ? nls_.maxStretch : 1.4f;
    post.nlsBarFill = nls_.barFill > 0.0f ? nls_.barFill : 1.0f;
    post.clock = 0.0f;            // static grain seed at 50/24 Hz
    zion_render_set_post(zr_, &post);
    // AUTO grade: the models predict per scene from the library's own feature
    // vector. SH_ML_AUTO=0 keeps the dial values for A/B.
    const char *a = getenv("SH_ML_AUTO");
    const int autoOn = a ? (a[0] != '0') : 1;
    if (autoOn) zion_render_auto_grade(zr_, 1, getenv("SH_ML_DIR"));
}

bool VpEngine::start() {
    if (panelW_ <= 0 || panelH_ <= 0) return false;
    if (!openDevice(capture_device()) || !importBuffers()) {
        stop();
        return false;
    }

    // The library reads its instruments at construction.
    {
        const char *g = getenv("SH_GTIME");
        if (g) setenv("ZION_GTIME", g, 1);   // 1 = frame total, 2 = per stage
    }
    zr_ = zion_render_new();
    if (!zr_) {
        fprintf(stderr, "vp: renderer init failed\n");
        stop();
        return false;
    }
    // The unpack layout is DERIVED from the driver's pixelformat, never assumed:
// NV24 is 4:4:4 and NV16/NV20 are 4:2:2, so collapsing them (as a ternary on
// "is it NV20" did) reads chroma from the wrong places and the picture goes
// colour-wrong on ordinary SDR input.
    switch (fmt_) {
        case PixelFormat::NV20_10_422: kind_ = 0; break;
        case PixelFormat::NV16_8_422:  kind_ = 1; break;
        case PixelFormat::NV12_8_420:  kind_ = 2; break;
        case PixelFormat::NV24_8_444:  kind_ = 3; break;
        case PixelFormat::NV15_10_420: kind_ = 4; break;
        default:
            fprintf(stderr, "vp: unsupported capture format, refusing to "
                    "guess\n");
            stop();
            return false;
    }
    pushSettings();
    // Preparing resources does not flip the panel; the status screen remains
    // visible until the acquisition gate accepts the first video frame.
    // SDR is gamma-encoded: the PQ tone map must not run on it.
    zion_render_set_source_sdr(zr_, signal_ == Signal::Sdr ? 1 : 0);
    zion_render_set_input_bt709(zr_, inputDesc_.matrix == Matrix::BT709 ? 1 : 0);
    if (!zion_render_prepare_r8(zr_, kind_, srcW_, srcH_)) {
        fprintf(stderr, "vp: capture renderer preparation failed\n");
        stop();
        return false;
    }

    ready_ = true;
    st_ = EngineStatus();
    dropEstimate_.reset();
    dropEstimateWarned_ = false;
    st_.ok = true;
    st_.kind = EngineKind::CaptureVp;
    st_.modeName = "VP";
    st_.input = inputDesc_;
    snapPath_ = getenv("SH_SNAP");
    {
        const char *f = getenv("SH_SNAP_FRAME");
        snapFrame_ = f ? atoi(f) : 240;
    }
    return true;
}

// rk_hdmirx private ioctl (see /home/pi/hdmi/hdmirx_tool.c): the image's
// headers do not carry it, and the number only encodes `int`.
#define ZION_BASE_VIDIOC_PRIVATE 192
#define ZION_CMD_SET_HPD _IOW('V', ZION_BASE_VIDIOC_PRIVATE + 4, int)

bool VpEngine::setHpd(int on) {
    if (fd_ < 0) return false;
    int v = on ? 1 : 0;
    return ioctl(fd_, ZION_CMD_SET_HPD, &v) == 0;
}

bool VpEngine::inputRate(double *hz) {
    if (fd_ < 0 || !hz) return false;
    *hz = 0.0;
    inputFps_ = 0.0;
    v4l2_dv_timings timings{};
    if (ioctl(fd_, VIDIOC_QUERY_DV_TIMINGS, &timings) < 0) {
        if (errno != ENOLINK && errno != ENOLCK && errno != ENODATA &&
            errno != EINTR)
            perror("vp: query input rate");
        return false;
    }
    const v4l2_bt_timings &bt = timings.bt;
    if (timings.type != V4L2_DV_BT_656_1120 || bt.interlaced) return true;
    const double w = (double)bt.width + bt.hfrontporch + bt.hsync + bt.hbackporch;
    const double h = (double)bt.height + bt.vfrontporch + bt.vsync + bt.vbackporch;
    if (w > 0.0 && h > 0.0) *hz = (double)bt.pixelclock / (w * h);
    inputFps_ = *hz;
    return true;
}

VpEngine::CaptureCounters VpEngine::captureCounters() {
    CaptureCounters counters;
    FILE *f = fopen("/sys/class/hdmirx/hdmirx/capture_stats", "r");
    if (!f) {
        if (!captureStatsWarned_) {
            perror("vp: exact capture counters unavailable");
            fprintf(stderr, "vp: timestamp estimate is not an exact loss count\n");
        }
        captureStatsWarned_ = true;
        return counters;
    }
    unsigned long long epoch = 0, frames = 0, starved = 0, errors = 0;
    unsigned delivered = 0;
    const int n = fscanf(f,
        "version=1 epoch=%llu frames=%llu starved=%llu dma_errors=%llu delivered=%u",
        &epoch, &frames, &starved, &errors, &delivered);
    fclose(f);
    if (n != 5 || starved > LLONG_MAX || errors > LLONG_MAX) {
        if (!captureStatsWarned_)
            fprintf(stderr, "vp: invalid capture_stats ABI; exact counts unavailable\n");
        captureStatsWarned_ = true;
        return counters;
    }
    captureStatsWarned_ = false;
    counters.exact = true;
    counters.starved = (long long)starved;
    counters.dmaErrors = (long long)errors;
    return counters;
}

bool VpEngine::tick(double nowMs) {
    if (!ready_ || !zr_) return false;
    if (router_) router_->apply_pending();
    if (!streaming_) {
        if (!rateReady_) return false;
        if (!startStreaming()) {
            st_.ok = false;
            ready_ = false;
            sourceChanged_ = true;
            return false;
        }
    }
    if (streaming_ && nowMs >= nextLockCheckMs_) {
        nextLockCheckMs_ = nowMs + 100.0;
        v4l2_dv_timings timings{};
        if (ioctl(fd_, VIDIOC_QUERY_DV_TIMINGS, &timings) == 0) {
            lostLockChecks_ = 0;
            if (!capture_timing_matches(timings, srcW_, srcH_)) {
                fprintf(stderr, "vp: HDMI timing changed from %dx%d to %ux%u\n",
                        srcW_, srcH_, timings.bt.width, timings.bt.height);
                sourceChanged_ = true;
                return false;
            }
        } else if (errno == ENOLINK || errno == ENOLCK || errno == ENODATA) {
            if (presentReady_ && ++lostLockChecks_ >= 2) {
                fprintf(stderr, "vp: HDMI timing lock lost\n");
                sourceChanged_ = true;
            }
            if (presentReady_) return false;
        } else if (errno != EINTR) {
            perror("vp: query HDMI timing during capture");
        }
    }
    if (lostLockChecks_ > 0) return false;
    // A frozen picture must not keep reporting its old rate: the EMA above is
    // only fed by presented frames, so a stall would otherwise show 25 fps
    // forever while nothing was arriving.
    if (lastMs_ > 0.0 && nowMs - lastMs_ > 1500.0) st_.fps = 0.0;
    // A 4 ms wait, not a zero-timeout poll: with the source asleep ("link has
// been severed") a non-blocking poll turns the shell's frame loop into a busy
// spin at 100% of a core for as long as the input is gone.
    pollfd pfd{ fd_, POLLIN | POLLPRI, 0 };
    if (poll(&pfd, 1, 4) <= 0) return false;
    if (pfd.revents & POLLPRI) {
        v4l2_event event{};
        if (ioctl(fd_, VIDIOC_DQEVENT, &event) == 0) {
            if (event.type == V4L2_EVENT_SOURCE_CHANGE) {
                if (presentReady_) {
                    fprintf(stderr, "vp: HDMI source change (flags 0x%x)\n",
                            event.u.src_change.changes);
                    sourceChanged_ = true;
                } else {
                    v4l2_dv_timings timings{};
                    if (ioctl(fd_, VIDIOC_QUERY_DV_TIMINGS, &timings) == 0) {
                        if (!capture_timing_matches(timings, srcW_, srcH_)) {
                            fprintf(stderr, "vp: HDMI source changed during acquisition\n");
                            sourceChanged_ = true;
                        }
                    } else if (errno != ENOLINK && errno != ENOLCK &&
                               errno != ENODATA && errno != EINTR) {
                        perror("vp: query timing after source change");
                    }
                }
            }
        } else if (errno != EAGAIN && errno != EINTR) {
            perror("vp: dequeue source event");
        }
        if (sourceChanged_) return false;
    }
    if (!(pfd.revents & POLLIN)) return false;
    v4l2_buffer b;
    memset(&b, 0, sizeof b);
    v4l2_plane pl[VIDEO_MAX_PLANES];
    memset(pl, 0, sizeof pl);
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    b.memory = V4L2_MEMORY_MMAP;
    b.m.planes = pl;
    b.length = 1;
    if (ioctl(fd_, VIDIOC_DQBUF, &b) < 0) return false;

    // ACQUISITION GATE — DRIVER SIGNALLING, not frame counting and not pixels.
    // VIDIOC_QUERY_DV_TIMINGS succeeds only when the receiver has LOCKED a
    // timing; while it is still locking the driver answers ENOLCK ("No locks
    // available"). A frame count alone cannot tell that apart: the receiver
    // delivers frames the whole time it is locking, and they are black. So the
    // panel changes hands when the DRIVER says the signal is locked AND a short
    // burst has been consumed (ZION_VP_WARMUP, default 20). The queried timings
    // are also kept, so a mid-stream source change is detectable.
    if (!presentReady_) {
        const char *e = getenv("ZION_VP_WARMUP");
        const int want = e ? atoi(e) : 20;
        ++warmFrames_;
        if ((warmFrames_ % 10) == 1) {
            struct v4l2_dv_timings t;
            memset(&t, 0, sizeof t);
            const bool ok = ioctl(fd_, VIDIOC_QUERY_DV_TIMINGS, &t) == 0;
            if (!ok && lastLocked_)
                fprintf(stderr, "vp: receiver lost its timing lock\n");
            else if (ok && !lastLocked_)
                fprintf(stderr, "vp: receiver locked %ux%u\n", t.bt.width,
                        t.bt.height);
            lastLocked_ = ok;
        }
        if (warmFrames_ <= want || !lastLocked_ || !rateReady_) {
            ioctl(fd_, VIDIOC_QBUF, &b);
            return false;
        }
        fprintf(stderr, "vp: signal locked after %d frames — presenting\n",
                warmFrames_);
    }

    presentReady_ = true;

    // Bounded, one-shot render-thread stall for on-device FIFO acceptance.
    // The display worker must keep scanning queued frames during this sleep.
    if (frames_ == 240) {
        const char *test = getenv("SH_VP_STALL_MS");
        if (test && *test) {
            char *end = nullptr;
            const long ms = strtol(test, &end, 10);
            if (*end || ms < 1 || ms > 1000) {
                fprintf(stderr, "vp: invalid SH_VP_STALL_MS (expected 1..1000)\n");
            } else {
                fprintf(stderr, "vp: acceptance render stall %ld ms at frame 240\n", ms);
                usleep((useconds_t)ms * 1000);
            }
        }
    }

    // The aspect-fit rect for the NLS-off case; with NLS on the warp owns the
    // whole panel and this is unused.
    int vpW, vpH;
    const double ar = (srcH_ > 0) ? (double)srcW_ / (double)srcH_ : 1.0;
    const double par = (panelH_ > 0) ? (double)panelW_ / (double)panelH_ : 1.0;
    if (par > ar) {
        vpH = panelH_;
        vpW = (int)(vpH * ar + 0.5);
    } else {
        vpW = panelW_;
        vpH = (int)(vpW / ar + 0.5);
    }
    const int vpX = (panelW_ - vpW) / 2;
    const int vpY = (panelH_ - vpH) / 2;

    const char *inputSnapPath = getenv("SH_VP_INPUT_SNAP");
    if (inputSnapPath && *inputSnapPath && !inputSnapAttempted_) {
        inputSnapAttempted_ = true;
        const size_t bytes = (size_t)((double)stride_ * srcH_ * rows_);
        if (bytes > len_[b.index]) {
            fprintf(stderr, "vp: raw input snapshot exceeds capture buffer\n");
        } else {
            FILE *f = fopen(inputSnapPath, "wb");
            if (!f) {
                fprintf(stderr, "vp: raw input snapshot open failed: %s\n",
                        strerror(errno));
            } else {
                const bool written = fwrite(ptr_[b.index], 1, bytes, f) == bytes;
                const bool closed = fclose(f) == 0;
                if (written && closed) {
                    fprintf(stderr,
                            "vp: raw input snapshot %dx%d stride=%d rows=%.1f "
                            "format=%s bytes=%zu -> %s (before rendering)\n",
                            srcW_, srcH_, stride_, rows_, pixel_format_name(fmt_),
                            bytes, inputSnapPath);
                } else {
                    fprintf(stderr, "vp: raw input snapshot write failed: %s\n",
                            inputSnapPath);
                }
            }
        }
    }

    const auto timestampUs =
        (std::int64_t)b.timestamp.tv_sec * 1000000 + b.timestamp.tv_usec;
    const bool estimateValid = dropEstimate_.observe(timestampUs, inputFps_);
    if (!estimateValid && !dropEstimateWarned_)
        fprintf(stderr, "vp: drop estimate unavailable: invalid capture "
                        "timestamp or source rate\n");
    dropEstimateWarned_ = !estimateValid;
    st_.drops = dropEstimate_.drops();

    // Everything from here is the shared renderer: unpack -> features -> AUTO
    // grade -> bars -> fused -> deband/MC -> NLS -> present.
    const auto renderStart = std::chrono::steady_clock::now();
    const bool rendered = zion_render_frame_r8_checked(
        zr_, tex_[b.index], kind_, stride_, srcW_, srcH_,
        panelW_, panelH_, vpX, vpY, vpW, vpH, 1) != 0;
    if (frames_ < 4)
        fprintf(stderr, "vp: initial render %lld took %.2f ms\n", frames_,
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - renderStart).count());
    if (!rendered) glFinish();

    if (ioctl(fd_, VIDIOC_QBUF, &b) < 0) {
        perror("vp: requeue captured frame");
        st_.ok = ready_ = false;
        sourceChanged_ = true;
        return false;
    }
    if (!rendered) {
        fprintf(stderr, "vp: captured frame was not presented; restarting capture\n");
        st_.ok = ready_ = false;
        sourceChanged_ = true;
        return false;
    }
    frames_++;
    st_.frames = frames_;

    // Snapshot one frame straight off the swapchain (the shell swaps after
    // tick(), so this is the frame that is about to be shown).
    if (snapPath_ && (int)frames_ == snapFrame_ && panelW_ > 0 && panelH_ > 0) {
        if (!snap_)
            snap_ = (unsigned char *)malloc((size_t)panelW_ * panelH_ * 4);
        if (snap_) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            glReadPixels(0, 0, panelW_, panelH_, GL_RGBA, GL_UNSIGNED_BYTE,
                         snap_);
        }
    }
    if (lastMs_ > 0.0 && nowMs > lastMs_) {
        const double dt = (nowMs - lastMs_) / 1000.0;
        if (dt > 0.0) st_.fps = st_.fps * 0.9 + (1.0 / dt) * 0.1;
    }
    lastMs_ = nowMs;

    // Status comes from the renderer, not from parsing its log.
    struct zion_status zs;
    zion_render_status(zr_, &zs);
    st_.nlsRatio[0] = zs.nlsRatio[0];
    st_.nlsRatio[1] = zs.nlsRatio[1];
    for (int i = 0; i < 4; i++) st_.active[i] = zs.active[i];
    st_.barsArmed = zs.barsArmed;
    for (int i = 0; i < 4; i++) st_.grade[i] = zs.grade[i];
    st_.gradeOn = zs.gradeOn;
    st_.gpuMs = zs.gpuMs;
    st_.gpuPct = (st_.fps > 1.0 && zs.gpuMs > 0.0f)
                     ? (int)(100.0f * zs.gpuMs * (float)st_.fps / 1000.0f)
                     : 0;
    // One line per 120 frames, all of it FROM the status struct — the number
    // the UI shows is the number this prints.
    if ((frames_ % 120) == 0) {
        fprintf(stderr,
                "vp: %.1f fps  gpu %.2f ms (%d%%)  %dx%d  nls=%d  "
                "ratio %.4f/%.4f  active b=%.3f t=%.3f  armed=%d\n",
                st_.fps, zs.gpuMs, st_.gpuPct, srcW_, srcH_, zs.nlsOn,
                zs.nlsRatio[0], zs.nlsRatio[1], zs.active[1], zs.active[3],
                zs.barsArmed);
    }
    return true;
}

bool VpEngine::validateCaptureTiming(const char *stage) {
    v4l2_dv_timings timings{};
    if (ioctl(fd_, VIDIOC_QUERY_DV_TIMINGS, &timings) < 0) {
        fprintf(stderr, "vp: cannot verify HDMI timing before %s: %s\n",
                stage, strerror(errno));
        return false;
    }
    if (!capture_timing_matches(timings, srcW_, srcH_)) {
        fprintf(stderr, "vp: capture %dx%d differs from HDMI %ux%u before %s\n",
                srcW_, srcH_, timings.bt.width, timings.bt.height, stage);
        return false;
    }
    return true;
}

bool VpEngine::startStreaming() {
    if (cardFd_ < 0) {
        fprintf(stderr, "vp: cannot stream without a DRM presenter\n");
        return false;
    }
    zion_present_cfg pc{};
    pc.cardFd = cardFd_;
    pc.depth = 10;
    pc.targetHz = presentHz_;
    pc.width = panelW_;
    pc.height = panelH_;
    pc.nbuf = 8;
    pc.colorspace = pc.quant = -1;
    if (!zion_render_present_init(zr_, &pc)) {
        fprintf(stderr, "vp: presenter preparation failed\n");
        return false;
    }
    if (router_) router_->bind(zr_);
    const auto warmStart = std::chrono::steady_clock::now();
    if (!zion_render_warm_r8(zr_, tex_[0], stride_, srcW_, srcH_)) {
        fprintf(stderr, "vp: capture GPU warmup failed\n");
        return false;
    }
    fprintf(stderr, "vp: GPU warmed before capture in %.2f ms\n",
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - warmStart).count());
    if (!zion_render_present_buffered(zr_, 4)) {
        fprintf(stderr, "vp: buffered presenter preparation failed\n");
        return false;
    }
    // init() allocates scanout buffers; only endFrame() takes the display.
    // Finish allocation/compilation before the receiver can exhaust its queue.
    glFinish();
    if (!validateCaptureTiming("streaming")) return false;
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    for (int i = 0; i < 10; ++i) {
        if (ioctl(fd_, VIDIOC_STREAMON, &type) == 0) {
            streaming_ = true;
            fprintf(stderr, "vp: streaming with %d capture buffers\n", nbuf_);
            return true;
        }
        if (errno != EBUSY) break;
        usleep(200 * 1000);
    }
    perror("vp: STREAMON");
    return false;
}

void VpEngine::closeDevice() {
    if (snap_ && snapPath_) {
        FILE *f = fopen(snapPath_, "wb");
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", panelW_, panelH_);
            unsigned char *row = (unsigned char *)malloc((size_t)panelW_ * 3);
            if (row) {
                // glReadPixels rows are bottom-up; PPM is top-down.
                for (int y = panelH_ - 1; y >= 0; y--) {
                    const unsigned char *src =
                        snap_ + (size_t)y * panelW_ * 4;
                    for (int x = 0; x < panelW_; x++) {
                        row[x * 3 + 0] = src[x * 4 + 0];
                        row[x * 3 + 1] = src[x * 4 + 1];
                        row[x * 3 + 2] = src[x * 4 + 2];
                    }
                    fwrite(row, 1, (size_t)panelW_ * 3, f);
                }
                free(row);
            }
            fclose(f);
            fprintf(stderr, "vp: snapshot %dx%d -> %s\n", panelW_, panelH_,
                    snapPath_);
        }
    }
    free(snap_);
    snap_ = nullptr;
    if (fd_ >= 0) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        ioctl(fd_, VIDIOC_STREAMOFF, &type);
        // Explicitly release the buffers: without this the driver keeps its
        // capture queue "busy" and refuses S_FMT on the next mode switch.
        v4l2_requestbuffers req;
        memset(&req, 0, sizeof req);
        req.count = 0;
        req.type = type;
        req.memory = V4L2_MEMORY_MMAP;
        ioctl(fd_, VIDIOC_REQBUFS, &req);
        close(fd_);
        fd_ = -1;
    }
}

void VpEngine::suspend() {
    if (streaming_ && fd_ >= 0) {
        enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        if (ioctl(fd_, VIDIOC_STREAMOFF, &type) < 0)
            perror("vp: STREAMOFF");
    }
    streaming_ = false;
    ready_ = false;
    if (zr_) zion_render_present_suspend(zr_);
}

void VpEngine::stop() {
    suspend();
    captureStatsWarned_ = false;
    // A RESTART builds a new renderer, so its presenter state is new too. These
    // flags describe the CURRENT renderer: leaving presentReady_ set meant the
    // lazy init never ran again after a stall restart, the plane lost its
    // buffer, and the panel stayed black while frames kept being drawn into a
    // surface nothing scanned.
    warmFrames_ = 0;
    lastLocked_ = false;
    sourceChanged_ = false;
    rateReady_ = false;
    inputFps_ = 0.0;
    nextLockCheckMs_ = 0.0;
    lostLockChecks_ = 0;
    // Order matters: GL textures -> EGL images -> dmabuf fds -> mappings ->
    // renderer -> device. The driver only frees its queue once the imported
    // images are gone.
    for (size_t i = 0; i < tex_.size(); i++)
        if (tex_[i]) glDeleteTextures(1, &tex_[i]);
    EGLDisplay dpy = eglGetCurrentDisplay();
    if (destroyImage_ && dpy != EGL_NO_DISPLAY)
        for (size_t i = 0; i < img_.size(); i++)
            if (img_[i] != EGL_NO_IMAGE_KHR) destroyImage_(dpy, img_[i]);
    for (size_t i = 0; i < dmafd_.size(); i++)
        if (dmafd_[i] >= 0) close(dmafd_[i]);
    for (size_t i = 0; i < ptr_.size(); i++)
        if (ptr_[i] && i < len_.size()) munmap(ptr_[i], len_[i]);
    if (zr_) {
        // Only shut a presenter down that was actually started (see tick).
        if (zion_render_present_active(zr_)) zion_render_present_shutdown(zr_);
        zion_render_free(zr_);
        zr_ = nullptr;
    }
    presentReady_ = false;
    closeDevice();
    tex_.clear();
    img_.clear();
    ptr_.clear();
    len_.clear();
    dmafd_.clear();
    ready_ = false;
    st_.ok = false;
}

}  // namespace uq




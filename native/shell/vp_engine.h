// VP backend: V4L2 capture (NV20/NV16/NV24/NV12) imported straight into GL.
//
// The engine owns ONLY the capture side: V4L2 buffers, their EGL import and
// the signal classification a capture can offer. Everything from the unpack
// onward — scene features, AUTO grade, bar policy, fused pass, deband/MC, NLS,
// present — is libzion_render through its C API, the SAME code the player
// runs. The shell owns the GL context and swap; tick() draws into the
// currently bound framebuffer.
#pragma once

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include <string>
#include <vector>

#include "engine.h"        // render_types.h only: GL-free
#include "capture_drop_estimate.h"
#include "zion_render.h"

class Router;

namespace uq {

class VpEngine : public Engine {
public:
    VpEngine() = default;
    ~VpEngine() override { stop(); }

    void setPanelSize(int w, int h) {
        panelW_ = w;
        panelH_ = h;
    }
    // The DRM fd the shell holds master on. The capture is imported into GL,
    // but the PANEL is presented by the library's own KMS presenter — the same
    // one vo=zion uses. Without it libzion_render draws to framebuffer 0 (the
    // SDL window surface, which is never presented), so VP flipped stale
    // library frames and black onto the panel instead of the capture.
    void setCardFd(int fd) { cardFd_ = fd; }
    void setTone(const struct zion_tone &t) { tone_ = t; }
    void setGrade(const struct zion_grade &g) { grade_ = g; }
    void setNls(const struct zion_nls &n) { nls_ = n; }
    // The settings router (the only consumer of setting keys). When set, the
    // renderer is driven by it — web/remote changes reach the picture.
    void setRouter(Router *r) { router_ = r; }
    struct zion_render *renderer() const { return zr_; }

    bool start() override;
    void suspend();
    void stop() override;
    bool tick(double nowMs) override;
    void onAction(const std::string &action) override { (void)action; }
    EngineStatus status() const override { return st_; }
    EngineKind kind() const override { return EngineKind::CaptureVp; }

    // What the signal turned out to be (for the UI / the log).
    int signal() const { return (int)signal_; }
    // The FULL label for the UI. Never shortened here — the compact status line
    // shortens "Dolby Vision …" itself, every other surface prints this.
    const char *signalLabel() const;
    bool eightBit() const { return eightBit_; }
    bool transferReported() const { return transferReported_; }

    // Drive the receiver's hot-plug line (rk_hdmirx vendor ioctl). The RX can
    // lose its link while the source is still sending — "port has no link",
    // then "timing is invalid" on every stream start — and a low->high HPD
    // makes the source re-handshake. This is the shell's stall self-heal.
    bool setHpd(int on);
    bool sourceChanged() const { return sourceChanged_; }
    bool inputRate(double *hz);
    void setPresentRate(double hz) { presentHz_ = hz; rateReady_ = true; }
    struct CaptureCounters {
        bool exact = false;
        long long starved = -1, dmaErrors = -1;
    };
    CaptureCounters captureCounters();

private:
    bool openDevice(const char *dev);
    bool importBuffers();
    bool startStreaming();
    void closeDevice();
    void pushSettings();

    int fd_ = -1;
    // PQ + BT.2020 with NO static metadata is a Dolby Vision signal from a
    // player that already applied the RPU — exactly the metadata-free case the
    // Windows renderer keys its ceiling fallback on. HDR10 is the same colours
    // WITH metadata; SDR is neither.
    enum class Signal { Unknown, Sdr, Hdr10, Dv };
    Signal signal_ = Signal::Unknown;
    bool eightBit_ = false;
    bool transferReported_ = false;
    int panelW_ = 0, panelH_ = 0;
    int cardFd_ = -1;            // DRM master fd for the library's presenter
    double presentHz_ = 0.0;
    bool rateReady_ = false;
    // Resources are prepared before STREAMON; the first accepted frame flips
    // from the shell's status screen to video.
    bool presentReady_ = false;
    bool streaming_ = false;
    bool sourceChanged_ = false;
    double nextLockCheckMs_ = 0.0;
    int lostLockChecks_ = 0;
    int warmFrames_ = 0;         // frames acquired before the panel changes hands
    bool lastLocked_ = false;    // the driver's timing-lock answer
    int srcW_ = 0, srcH_ = 0, stride_ = 0;
    InputDesc inputDesc_;
    float rows_ = 2.0f;          // R8 rows per frame for the EGL import
    int nbuf_ = 0;
    std::vector<unsigned char *> ptr_;
    std::vector<size_t> len_;
    std::vector<int> dmafd_;
    std::vector<GLuint> tex_;
    std::vector<EGLImageKHR> img_;
    PFNEGLDESTROYIMAGEKHRPROC destroyImage_ = nullptr;

    struct zion_render *zr_ = nullptr;   // the shared renderer
    Router *router_ = nullptr;           // settings source (may be null)
    int kind_ = 0;                       // 0 = 10-bit packed, 1 = 8-bit 4:2:2,
                                         // 2 = 8-bit 4:2:0
    struct zion_tone tone_ = {120.0f, 1.0f, 576.0f, 1.0f, 203.0f};
    struct zion_grade grade_ = {1.0f, 1.0f, 1.0f, 0.0f, 0.0f,
                                0.25f, 0.85f, 0.7649f, 0.0f, 0.0f};
    struct zion_nls nls_ = {1, 1, 0.5f, 1.0f, 0.45f, 1.2f, 1.4f, 1.0f, 0.0f,
                            0.0f};
    // SH_SNAP=<path> [+ SH_SNAP_FRAME=n]: keep the panel framebuffer of one
    // frame and write it as a PPM on stop — the bar test instrument.
    const char *snapPath_ = nullptr;
    int snapFrame_ = 240;
    unsigned char *snap_ = nullptr;
    bool inputSnapAttempted_ = false;
    PixelFormat fmt_ = PixelFormat::Unknown;
    bool ready_ = false;
    EngineStatus st_;
    long long frames_ = 0;
    double lastMs_ = 0.0;
    double inputFps_ = 0.0;
    CaptureDropEstimate dropEstimate_;
    bool dropEstimateWarned_ = false;
    bool captureStatsWarned_ = false;
};

}  // namespace uq
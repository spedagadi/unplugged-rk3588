// A KMS presenter the library owns, so 10-bit output does not depend on a
// window surface.
//
// The vendor EGL advertises no 10-bit window config and gbm refuses every 10-bit
// bo, so anything presenting through a swapchain (mpv's ra_ctx, SDL) is 8-bit
// for good. The proven way round it — measured on this board 2026-11-09 and
// recorded in native/hdmi/HANDOFF-colour-and-hdr.md §11 — is to skip the window
// surface:
//
//   CMA/dumb buffer, over-allocated 1.5x in height (AFBC headers and the
//   compressed body live after the visible rows)
//     -> AddFB2WithModifiers, fourcc XB30, modifier AFBC 16x16 (0x0800000000000001)
//     -> EGLImage AB30 with the same modifier (Mali's importer takes AB30 and
//        Y210, not XR30/XB30; AB30 and XB30 share the B/G/R field order)
//     -> render into it as an FBO
//     -> SetCrtc / PageFlip
//
// VOP2 rejects LINEAR 10-bit RGB outright, which is why the AFBC modifier is not
// optional. Connector color_depth/color_format/quant_range/Colorspace must be
// set BEFORE the modeset or the link stays 24-bit while the plane is 30-bit.
//
// The caller owns the DRM fd and must hold DRM master on it, and must have an
// EGL context current: the dma-buf import happens on that context, and the FBOs
// are used by the renderer's passes.
#pragma once

#include <xf86drmMode.h>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include "display_cadence.h"
#include "display_queue.h"

namespace uq {

struct KmsPresentCfg {
    int cardFd = -1;      // borrowed; the presenter never closes it
    int depth = 10;       // 10 = 30-bit deep colour; 8 = plain XR24
    // The vertical rate to drive, in Hz. 0 = the connector's preferred mode.
    //
    // Frame-rate matching is the point: a 23.976 fps source on a 50 Hz panel
    // gets 2.0854 vblanks per frame, so one frame is repeated roughly every 12
    // and the picture judders about twice a second. A rate that is an integer
    // multiple of the source (47.952, or 23.976 itself) removes that entirely.
    // If the EDID lists no such rate, a timing is SYNTHESISED from the closest
    // mode at the preferred resolution by scaling its pixel clock; if the sink
    // or driver refuses it, init falls back to the EDID mode.
    double targetHz = 0.0;
    int width = 0, height = 0;   // 0 = preferred
    int nbuf = 3;         // up to 8 for buffered presentation
    int colorspace = -1;  // -1 = leave alone; 9 = BT2020_RGB (HDR output)
    int quant = -1;       // -1 = leave alone; 2 = full range
};

class KmsPresent {
public:
    bool init(const KmsPresentCfg &cfg);
    bool enableBuffered(int prefill);
    void suspendBuffered();
    void shutdown();
    bool ready() const { return ready_; }

    // True while the CRTC is still scanning one of THIS presenter's buffers.
    // A film's presenter flips its own buffers over the same CRTC; once the
    // glass shows somebody else's framebuffer, ours can be freed — which is how
    // the shell gives its 2 x 47 MB back for the whole of playback instead of
    // holding them behind the player.
    bool onGlass() const;
    unsigned crtcId() const { return crtc_; }
    bool ownsFramebuffer(unsigned fb) const {
        if (!fb) return false;
        for (int i = 0; i < nbuf_; ++i)
            if (buf_[i].fb == fb) return true;
        return false;
    }

    // Bind the next scanout FBO (its texture is attached) and make it current.
    bool beginFrame();
    // The FBO the current frame is drawn into (0 when not ready).
    unsigned frameFbo() const { return ready_ ? buf_[cur_].fbo : 0u; }
    // Present what was drawn: SetCrtc the first time, PageFlip after. Waits for
    // the flip, so the buffer is not rewritten while it is on screen.
    bool endFrame();

    // Re-drive the panel at a new vertical rate WITHOUT touching the buffers:
    // the frame already on the glass stays there while the sink re-locks, so a
    // transition screen survives its own rate change. False when the new
    // timing would need a different size (then the caller must re-init).
    bool setRate(double hz);

    int width() const { return w_; }
    int height() const { return h_; }
    bool deep() const { return deep_; }
    DisplayCadence cadence() const {
        std::lock_guard<std::mutex> lock(statsMutex_);
        return cadence_;
    }
    long flipFailures() const { return flipFail_.load(); }
    long flipTimeouts() const { return flipTimeout_.load(); }
    const char *formatName() const { return name_; }

    // Live connector Colorspace: tells the sink which primaries the signal uses.
// The enum on this kernel is Default 0, BT709_YCC 2, opRGB 7, BT2020_RGB 9,
// DCI-P3_RGB_D65 11 (tools/dv-p7/dump_colorspace.c dumps it from the connector).
// A same-value write is skipped: this driver commits the connector on every
// write, and a colorimetry commit is a CRTC disable/enable (sink blank/re-sync).
// Returns false when the connector has no such property or the driver refuses
// the value; the caller logs and leaves the sink as it was.
    bool setColorspace(int v);

    // HDR static metadata for a PQ output. The source (and this board's vendor
    // registers) send nothing usable, so the block is synthesised: BT.2020/D65,
    // mastering 1000/0.0001. eotf=PQ is what puts the sink in HDR.
    bool setHdrMetadata(bool on, unsigned maxCll = 0, unsigned maxFall = 0);

    // CARD PLANE. The INFO card goes on a hardware overlay plane, so the VOP
    // composites it in the scanout pipeline and an on-screen card costs the
    // render path nothing per frame. (As a 4K RGBA texture it was a full-screen
    // GPU blend — ~1.6 GB/s of memory traffic — which is what made the picture
    // stutter while the card was up.) showCard() copies BGRA into the plane's
    // buffer and commits it; hideCard() disables the plane. Returns false when
    // the board offers no usable overlay plane; the caller then falls back to
    // the GPU overlay, which stays in the tree for exactly that reason.
    bool showCard(const void *bgra, int w, int h, int stride);
    // Partial update: copy one rectangle straight into the plane's live buffer.
    // ~1% of the card changes per tick, so this is what an update costs.
    bool cardPatch(int x, int y, int w, int h, const void *px, int stride);
    void hideCard();
    bool cardOnPlane() const { return cardOn_; }

private:
    struct CardBuf {
        unsigned handle = 0, pitch = 0, fb = 0;
        void *map = nullptr;
        size_t size = 0;
    };
    bool initCardPlane(int w, int h);
    bool initCardPlaneUnused(int w, int h);
    void clearStalePlanes();
    void clearStalePlanesUnused();
    bool commitCard(unsigned fb);
    // Set by showCard()/hideCard(), consumed at the next beginFrame() — the one
    // moment no video flip is in flight. Doing the atomic commit inline cost a
    // visible pause on every INFO press.
    unsigned cardPendingFb_ = 0;
    bool cardPending_ = false, cardHidePending_ = false;
    uint32_t ovlId_ = 0;
    uint32_t ovlPropCrtc_ = 0, ovlPropFb_ = 0, ovlPropX_ = 0, ovlPropY_ = 0,
             ovlPropW_ = 0, ovlPropH_ = 0, ovlPropSrcX_ = 0, ovlPropSrcY_ = 0,
             ovlPropSrcW_ = 0, ovlPropSrcH_ = 0, ovlPropZ_ = 0, ovlPropAlpha_ = 0;
    // Fade: the plane's global alpha is animated at frame boundaries, so a
    // fade costs no pixels and no frames — just one commit per step.
    int fadeAlpha_ = 65535, fadeDir_ = 0;
    CardBuf cardBuf_[2];
    int cardCur_ = -1, cardW_ = 0, cardH_ = 0;
    bool cardTried_ = false, cardReady_ = false, cardOn_ = false;

private:
    struct Buf {
        unsigned handle = 0, pitch = 0, fb = 0;
        int dmabuf = -1;
        unsigned tex = 0, fbo = 0;
    };
    bool findOutput(double targetHz, int wantW, int wantH);
    void setConnectorProps(const KmsPresentCfg &cfg);
    bool makeBuffers(int nbuf);
    bool waitFlip(int timeoutMs);
    int queueFlip(int index);
    bool presentBuffer(int index);
    void applyPending();
    void displayLoop();
    struct FlipEvent {
        std::atomic<bool> done{false};
        unsigned sequence = 0;
        double ms = 0.0;
    };
    static void onFlip(int, unsigned, unsigned, unsigned, void *);
    std::shared_ptr<FlipEvent> flipEvent_ = std::make_shared<FlipEvent>();
    mutable std::mutex statsMutex_;
    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::thread displayThread_;
    DisplayQueue queue_;
    bool buffered_ = false, queueStop_ = false, queueFailed_ = false;
    int savedFdFlags_ = -1;

    bool ready_ = false, deep_ = false, crtcSet_ = false, hdrOn_ = false;
    bool flipPending_ = false;  // one flip in flight; reaped in beginFrame
    // A synthesised timing is only a guess until the sink locks to it: keep the
    // EDID mode it came from so a failed SetCrtc can fall back.
    bool synth_ = false;
    double cfgHz_ = 0.0;        // the rate asked for, for the fallback log
    drmModeModeInfo edidMode_ = {};
    // Instrumentation: flip cadence and driver-side failures.
    double lastFlip_ = 0.0, sumMs_ = 0.0, maxMs_ = 0.0;
    long winN_ = 0, repN_ = 0;
    std::atomic<long> flipFail_{0}, flipTimeout_{0};
    DisplayCadence cadence_;
    double refreshFirstMs_ = 0.0;
    unsigned refreshSamples_ = 0, refreshFirstSeq_ = 0;
    int card_ = -1, crtc_ = 0, conn_ = 0, w_ = 0, h_ = 0, nbuf_ = 0, cur_ = 0;
    // The buffer most recently drawn and handed to the CRTC. cur_ advances past
    // it, so this is the only reliable "what is on the glass" when the CRTC
    // itself cannot be asked (it is disabled, or a flip was refused).
    int last_ = -1;
    // Colorspace property id and whether atomic commits are available. A
    // legacy (blocking) property write re-modes the CRTC on this driver and
    // costs ~250 ms; the non-blocking atomic path applies it at a vsync.
    uint32_t csProp_ = 0;
    bool atomicOk_ = false;
    int pendingCs_ = -1;   // staged Colorspace, applied between flips
    drmModeModeInfo mode_ = {};
    Buf buf_[DisplayQueue::capacity];
    const char *name_ = "none";
    unsigned hdrBlob_ = 0;
};

}  // namespace uq
// Backend interface for the Unplugged shell.
//
// One process, one DRM/EGL context. A backend owns a rendering path (VP fused
// chain, or libmpv player) and presents into the shared context. The shell
// owns the UI, input, settings and the mode switch; it never exits to switch.
#pragma once

#include <cstdint>
#include <string>

#include "../render/render_types.h"

namespace uq {

enum class EngineKind { CaptureVp, Player };

struct EngineStatus {
    bool ok = false;
    EngineKind kind = EngineKind::CaptureVp;
    std::string modeName;      // "VP" / "Player"
    InputDesc input;           // VP: capture format; Player: file/source
    double fps = 0.0;          // presented frames per second
    double gpuMs = 0.0;        // measured GPU busy per frame (0 = n/a)
    int gpuPct = 0;            // measured duty (gpuMs / frame period)
    long long frames = 0;
    long long gaps = 0;
    long long drops = -1;      // player: mpv frame drops (-1 unknown)
    float nlsRatio[2] = {1, 1};
    float active[4] = {0, 0, 1, 1};
    int barsArmed = 0;               // active[] is a detected rect, not the frame
    // The grade the renderer ACTUALLY applied (model output in Auto, the dials
    // in Manual). The page shows this, never the dial setting, so "what you
    // see" and "what it says" cannot drift apart.
    float grade[4] = {0, 0, 0, 0};   // g / R / toe / guard
    int gradeOn = 0;
};

class Engine {
public:
    virtual ~Engine() = default;

    // start() acquires whatever it needs but MUST NOT destroy the shared
    // DRM/EGL context. stop() releases buffers (and CMA) but keeps the
    // context alive so the next backend can start in-process.
    virtual bool start() = 0;
    virtual void stop() = 0;

    // Render one frame if due. Returns true when a new frame was drawn and the
    // shell should swap; false means keep the current presentation.
    virtual bool tick(double nowMs) = 0;

    // Called by the shell right after the swap. Backends that own their own
    // pacing (the mpv render API) report the swap here.
    virtual void afterSwap() {}

    // A mapped action from the input layer ("up", "ok", "back", ...).
    virtual void onAction(const std::string &action) = 0;

    virtual EngineStatus status() const = 0;
    virtual EngineKind kind() const = 0;
};

}  // namespace uq
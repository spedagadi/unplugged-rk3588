// Shell diagnostic overlay: input/output, frame rate, NLS state and hardware
// telemetry, drawn with Cairo and composited over the presented frame.
// 'i' toggles it in the shell; it is a diagnostic, not the product chrome.
#pragma once

#include <GLES3/gl3.h>

#include "../render/render_types.h"

struct cairo;
struct cairo_surface;

namespace uq {

// Device health, from the same sysfs nodes the overlay reads. One
// implementation: the TV panel and the web page must not disagree about the
// temperature of the board.
struct HwStats {
    double gpuTempC = -1.0;   // -1 = the sensor is absent
    double cpuTempC = -1.0;
    int gpuPct = 0;           // devfreq load
    int cpuPct = 0;           // /proc/stat utilisation, 1 s window
    long long gpuHz = 0;
    long long cpuHz = 0;      // fastest scaling_cur_freq
};
void hardware_stats(HwStats *out);

struct OsdData {
    const char *mode = "VP";
    int panelW = 0, panelH = 0;
    bool vp = false;                 // VP: input is the capture
    InputDesc input;                 // VP capture descriptor
    const char *file = nullptr;      // player: current file (optional)
    double fps = 0.0;
    long long frames = 0;
    long long drops = -1;            // player: mpv drops, -1 unknown
    int nlsOn = 0;
    float nlsRatio[2] = {1, 1};
    float active[4] = {0, 0, 1, 1};
    // The tuning values the router currently holds: shown so a demo can put the
    // phone and the TV in one frame and see cause and effect.
    int kvCount = 0;
    const char *kvLabel[10] = {nullptr};
    const char *kvValue[10] = {nullptr};
};

class InfoPanel {
public:
    bool init(int panelW, int panelH);
    // Composite into the caller's bound framebuffer, including KMS scanout.
    void draw(const OsdData &d);
    // Bottom-centre acknowledgement pill, the Windows toast shape: one line,
    // 36px high (scaled), radius 8, 0..1 alpha for the fade.
    void toast(const char *text, double alpha);
    void shutdown();

private:
    int panelW_ = 0, panelH_ = 0;
    GLuint tex_ = 0, prog_ = 0, vbo_ = 0;
    GLint t_ = -1;
    void *cr_ = nullptr;             // cairo_t*
    void *surf_ = nullptr;           // cairo_surface_t*
    unsigned char *rgba_ = nullptr;
    int w_ = 940, h_ = 400;

    // Toast: its own surface and quad, because it lives at the bottom of the
    // screen rather than inside the info card.
    GLuint toastTex_ = 0, toastVbo_ = 0;
    void *toastSurf_ = nullptr;      // cairo_surface_t*
    void *toastCr_ = nullptr;        // cairo_t*
    unsigned char *toastRgba_ = nullptr;
    int toastW_ = 0, toastH_ = 0;
    char toastText_[160] = {0};
};

}  // namespace uq
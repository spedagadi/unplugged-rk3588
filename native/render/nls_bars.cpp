#include "nls_bars.h"

namespace uq {
namespace {
int imin(int a, int b) { return a < b ? a : b; }
int imax(int a, int b) { return a > b ? a : b; }
}  // namespace

bool NlsBarGate::update(const MLBarBounds &b, float out[4]) {
    const bool blank = b.contentBottom < 0;
    if (!blank) {
        // Window union: the first reading of a window adopts outright, the rest
        // widen it toward the outermost content. A blank frame updates nothing
        // (a fade to black must not become a "no bars" verdict).
        if (age == 0) {
            cropTop = b.contentTop;
            cropBot = b.contentBottom;
            cropLeft = b.contentLeft;
            cropRight = b.contentRight;
        } else {
            cropTop = imin(cropTop, b.contentTop);
            cropBot = imax(cropBot, b.contentBottom);
            cropLeft = imin(cropLeft, b.contentLeft);
            cropRight = imax(cropRight, b.contentRight);
        }
    }
    if (++age >= kWindow) age = 0;

    const int barTop = cropTop;
    const int barBot = (ML_DOWNSAMPLE_H - 1) - cropBot;
    const int barLeft = cropLeft;
    const int barRight = (ML_DOWNSAMPLE_W - 1) - cropRight;
    // Either axis arming is enough: a pillarboxed source has no row bars.
    armed = !blank && (barTop >= kArmRows || barBot >= kArmRows ||
                       barLeft >= kArmRows || barRight >= kArmRows);

    if (!armed) {
        out[0] = 0.0f; out[1] = 0.0f; out[2] = 1.0f; out[3] = 1.0f;
        return false;
    }
    // Inclusive outward, then flip to bottom-up UV.
    const float l = (float)cropLeft / (float)ML_DOWNSAMPLE_W;
    const float r = (float)(cropRight + 1) / (float)ML_DOWNSAMPLE_W;
    const float tTop = (float)cropTop / (float)ML_DOWNSAMPLE_H;
    const float tBot = (float)(cropBot + 1) / (float)ML_DOWNSAMPLE_H;
    out[0] = l;
    out[1] = 1.0f - tBot;
    out[2] = r;
    out[3] = 1.0f - tTop;
    return true;
}

}  // namespace uq
#include "sub_place.h"

#include <cmath>

namespace {

// sub-pos that pins a bitmap part's bottom to the frame's bottom (mpv's
// maximum). Text parts default there already, so 100 is their anchor.
constexpr double kPinBitmap = 150.0;
constexpr double kDefaultText = 100.0;

// How far above the picture's bottom edge the block's bottom should sit when
// NLS is on: close enough to read as "at the bottom of the picture", far enough
// that the warped edge and the glyphs do not touch.
constexpr double kPictureMargin = 0.02;

double ClampPos(double v) { return v < 0.0 ? 0.0 : (v > 150.0 ? 150.0 : v); }

}  // namespace

SubPlaceOutput ComputeSubPlacement(const SubPlaceInput &in) {
    SubPlaceOutput out;
    out.pos = in.curPos;
    out.authoredBot = in.authoredBot;
    if (in.srcH <= 32) return out;

    const double H = (double)in.srcH;

    // (1) MEASURE the disc's own position. Valid only at sub-pos 100: anywhere
    // else the block has been shifted, and near the bottom mpv CLAMPS it, so the
    // row measured there is mpv's, not the disc's. And only from a frame that
    // really was rendered at 100 — see bandTrusted in the header.
    if (!in.haveAuthored && in.curPos == 100.0 && in.bandValid &&
        in.bandTrusted && in.subBot > 0) {
        out.authoredBot = in.subBot;
        out.learned = true;
    }

    if (!in.nlsOn) {
        // (2) Captions belong in the bar. A bitmap part is pinned there
        // absolutely; text is already laid out at the bottom of the frame.
        const double pos = in.bitmap ? kPinBitmap : kDefaultText;
        out.pos = pos;
        out.why = "into the bar";
        out.set = std::fabs(pos - in.curPos) >= 0.5;
        return out;
    }

    // (3) NLS on: the bars are gone, so a caption resting in one would be
    // cropped. It has to be raised — but only if the disc put it there.
    //
    // Sign: a LARGER sub-pos moves a caption DOWN (measured: 100 -> rows
    // 1742..1822, 120 -> 2046..2126, 150 -> pinned at the frame's bottom). So
    // raising the block means going BELOW 100.
    const int known = out.learned ? out.authoredBot : in.authoredBot;
    if (known > 0) {
        const int wantBot = in.picBot > 0
                                ? in.picBot - (int)(kPictureMargin * H + 0.5)
                                : (int)(H * (1.0 - kPictureMargin));
        const double pos = known > wantBot
                               ? ClampPos(100.0 - (double)(known - wantBot) *
                                                    100.0 / H)
                               : 100.0;
        out.pos = pos;
        out.why = known > wantBot ? "up into the picture" : "already inside";
        out.set = std::fabs(pos - in.curPos) >= 0.5;
        return out;
    }

    // Nothing known yet: sit at the disc's own position. That is the neutral
    // state — for a caption authored inside the picture it is already correct,
    // and for one authored in the bar it is what makes the block measurable.
    out.pos = 100.0;
    out.why = "at the disc's position (measuring)";
    out.set = std::fabs(out.pos - in.curPos) >= 0.5;
    return out;
}
#include "nls_geometry.h"

#include <algorithm>
#include <cmath>

namespace uq {
namespace {

double clampd(double v, double lo, double hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

}  // namespace

void NlsSplitFactors(double ratioAR, int axis, float split, float cap,
                     bool applyCap, double *sx, double *sy,
                     double *cx, double *cy) {
    if (!(ratioAR > 0.0)) ratioAR = 1.0;
    const double shareX = (axis == 2) ? 0.0
                        : (axis == 3) ? clampd(split, 0.0, 1.0)
                                      : 1.0;   // horizontal (and "auto")
    // sx = k^s, sy = k^(s-1):  sx/sy == k (the aspect correction) and
    // sx*sy == 1 at s = 0.5 (image area kept). s = 1 is horizontal-only.
    double fx = std::pow(ratioAR, shareX);
    double fy = std::pow(ratioAR, shareX - 1.0);
    // cap == 1.0 is a REAL budget (Max distortion 100 = crop baseline).
    if (applyCap && cap > 0.0) {
        fx = clampd(fx, 1.0 / (double)cap, (double)cap);
        fy = clampd(fy, 1.0 / (double)cap, (double)cap);
    }
    // What the cap refused has to go somewhere: zoom the unfilled axis until
    // the drawn picture covers the panel, cropping rather than distorting.
    const double residue = ratioAR * fy / std::max(fx, 0.001);
    double gx = 1.0, gy = 1.0;
    if (residue < 0.999)      gx = 1.0 / residue;   // still too wide: crop sides
    else if (residue > 1.001) gy = residue;         // still too tall: crop ends
    *sx = fx;
    *sy = fy;
    if (cx) *cx = gx;
    if (cy) *cy = gy;
}

void ComputeNlsGeometry(const NlsSettings &s, float outRect[4], float ratio[2],
                        const float active[4], int panelW, int panelH,
                        int srcW, int srcH) {
    const double wA = clampd((double)(active[2] - active[0]), 0.01, 1.0);
    const double hA = clampd((double)(active[3] - active[1]), 0.01, 1.0);
    if (panelW <= 0 || panelH <= 0 || srcW <= 0 || srcH <= 0) {
        outRect[0] = 0; outRect[1] = 0; outRect[2] = 1; outRect[3] = 1;
        ratio[0] = ratio[1] = 1.0f;
        return;
    }
    const double frameAR = (double)srcW / (double)srcH;
    const double clientAR = (double)panelW / (double)panelH;
    const double t = clampd(s.barFill, 0.0, 1.0);

    // NlsPartialFill: the FRAME's fit rect in the panel, grown toward the full
    // panel by barFill, divided back out by the active fractions so the
    // destination is expressed in frame pixels.
    double fitW = panelW, fitH = panelH;
    if (clientAR > frameAR)      fitW = panelH * frameAR;
    else if (clientAR < frameAR) fitH = panelW / frameAR;
    const double fitActiveW = wA * fitW;
    const double fitActiveH = hA * fitH;
    const double destW0 = (fitActiveW + t * ((double)panelW - fitActiveW)) / wA;
    const double destH0 = (fitActiveH + t * ((double)panelH - fitActiveH)) / hA;
    // The anisotropy actually drawn — derived from the rect, not assumed, so
    // t = 0 stays an honest fit.
    double aniso = (destW0 / std::max(destH0, 1.0)) / std::max(frameAR, 0.01);
    if (!(aniso > 0.0)) aniso = 1.0;

    double sx = 1.0, sy = 1.0, gx = 1.0, gy = 1.0;
    NlsSplitFactors(aniso, s.axis, s.split, s.maxStretch, true, &sx, &sy,
                    &gx, &gy);

    // Destination of the ACTIVE picture, in panel pixels. The non-linear
    // stretch (sx/sy) happens in the shader INSIDE this rect, so it does not
    // resize the rect; the residue zoom (gx/gy) does, by overdrawing.
    const double aw = wA * destW0 * gx;
    const double ah = hA * destH0 * gy;

    const double fw = aw / (double)panelW;
    const double fh = ah / (double)panelH;
    outRect[0] = (float)(0.5 - 0.5 * fw);
    outRect[2] = (float)(0.5 + 0.5 * fw);
    outRect[1] = (float)(0.5 - 0.5 * fh);
    outRect[3] = (float)(0.5 + 0.5 * fh);
    ratio[0] = (float)sx;
    ratio[1] = (float)sy;
}

}  // namespace uq
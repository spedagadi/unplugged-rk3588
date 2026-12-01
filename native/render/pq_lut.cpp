#include "pq_lut.h"

#include <cmath>

namespace uq {
namespace {

float lerpTable(const float *v, int n, float t) {
    float x = t * (float)(n - 1);   // matches the shader's texelFetch lerp
    if (x <= 0.0f) return v[0];
    if (x >= (float)(n - 1)) return v[n - 1];
    const int i0 = (int)x;
    const float f = x - (float)i0;
    return v[i0] * (1.0f - f) + v[i0 + 1] * f;
}

}  // namespace

float pqToNits(float pq) {
    if (pq <= 0.0f) return 0.0f;
    const float p = std::pow(pq, 1.0f / 78.84375f);
    const float num = p - 0.8359375f;
    if (num <= 0.0f) return 0.0f;
    const float den = 18.8515625f - 18.6875f * p;
    if (den <= 0.0f) return 10000.0f;
    return 10000.0f * std::pow(num / den, 1.0f / 0.1593017578125f);
}

float pqEnc(float nits) {
    const float n = std::fmin(std::fmax(nits / 10000.0f, 0.0f), 1.0f);
    const float m = std::pow(n, 0.1593017578125f);
    return std::pow((0.8359375f + 18.8515625f * m) / (1.0f + 18.6875f * m),
                    78.84375f);
}

void buildPqLuts(PqLuts *out) {
    const int NE = PqLuts::kEotfSize, NX = PqLuts::kOetfSize;
    for (int i = 0; i < NE; i++)
        out->eotf[i] = pqToNits((float)i / (NE - 1)) / 10000.0f;
    for (int i = 0; i < NX; i++) {
        const float t = (float)i / (NX - 1);
        out->oetf[i] = pqEnc(10000.0f * t * t);
    }
    float maxE = 0.0f, maxX = 0.0f;
    for (int k = 0; k <= 2000; k++) {
        const float code = (float)k / 2000.0f;
        const float got = lerpTable(out->eotf, NE, code);   // normalised nits
        maxE = std::fmax(maxE, std::fabs(code - pqEnc(got * 10000.0f)));
        const float nits = 10000.0f * (float)k / 2000.0f;
        const float t = std::sqrt(std::fmin(std::fmax(nits / 10000.0f, 0.0f),
                                            1.0f));
        maxX = std::fmax(maxX, std::fabs(pqEnc(nits) - lerpTable(out->oetf, NX, t)));
    }
    out->maxEotfErr = maxE;
    out->maxOetfErr = maxX;
}

}  // namespace uq
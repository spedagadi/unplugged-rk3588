// PQ LUTs for the fused pass (host side, GL-free).
//
// EOTF: uniform over the PQ code (perceptual), stores NORMALISED nits.
// OETF: uniform over sqrt(nits/10000) because linear nits are steep at black.
// The shader uses texelFetch + explicit lerp; Mali does not reliably filter
// R16F via texture().
#pragma once

namespace uq {

struct PqLuts {
    static constexpr int kEotfSize = 1024;
    static constexpr int kOetfSize = 4096;
    float eotf[kEotfSize];   // normalised nits (nits / 10000)
    float oetf[kOetfSize];   // PQ code
    float maxEotfErr = 0.0f;
    float maxOetfErr = 0.0f;
};

void buildPqLuts(PqLuts *out);
float pqToNits(float pq);      // exact PQ EOTF, nits
float pqEnc(float nits);       // exact PQ OETF, code

}  // namespace uq
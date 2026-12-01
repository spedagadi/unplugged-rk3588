// Per-frame scene statistics: a 256x144 luma tile, read back asynchronously and
// turned into the renderer's ML feature vector + bar bounds by the SAME
// BuildMLFeatures the VP harness and the Windows renderer use.
//
// This exists so the player can run the grade in AUTO (the three .plxgb models
// predict per scene from these features) instead of the frozen constants it
// shipped with, and so NLS gets its active-picture rect from the same pass
// rather than a detector of its own.
//
// Tile shader: faithful port of the renderer's ps_ml_luma.hlsl — 2x2 quadrant
// samples of the RGB converted from Y/UV, averaged, then BT.709 luma. Sampling
// the Y plane directly is a different statistic, so it is NOT a shortcut.
#pragma once

#include <GLES3/gl3.h>

#include <cstdint>

#include "../ml/ml_features.h"

namespace uq {

// ---- GPU aggregation (ES 3.1+) --------------------------------------------
//
// The tile pass produces a 256x144 PQ luma. A second pass over that tile
// accumulates everything BuildMLFeatures used to compute per pixel: the same
// 65536-bin histogram, 3x3/5x5 zone sums/maxes, row/column sums and lit counts,
// the active-cell map, and a content-rows anchor histogram. The CPU then only
// assembles the 88-entry vector.
//
// The layout is std430-compatible by construction: only uint32_t arrays.
constexpr int ML_AGG_HIST = 65536;
constexpr int ML_AGG_Z3 = 9;
constexpr int ML_AGG_Z5 = 25;
constexpr int ML_AGG_CELLS = 144;

struct MLGpuAgg {
    uint32_t hist[ML_AGG_HIST];
    uint32_t anchor[ML_AGG_HIST];
    // ---- everything the CPU needs, contiguous (copied as one block) ----
    uint32_t z3sum[ML_AGG_Z3], z3max[ML_AGG_Z3], z3cnt[ML_AGG_Z3];
    uint32_t z5sum[ML_AGG_Z5], z5max[ML_AGG_Z5], z5cnt[ML_AGG_Z5];
    uint32_t rowLit[ML_DOWNSAMPLE_H], rowSum[ML_DOWNSAMPLE_H],
        rowNits[ML_DOWNSAMPLE_H];
    uint32_t colLit[ML_DOWNSAMPLE_W], colSum[ML_DOWNSAMPLE_W];
    uint32_t cell[ML_AGG_CELLS];
    uint32_t g[8];   // 0 maxbin, 1 sumbin, 2 bright, 3 active, 4 anchor count
    // Percentile/quantile results: [0..5] hist p25..p99, [6] anchor peak,
    // [7..39] anchor quantiles. Resolved on the GPU by the quantile pass.
    float q[64];
    // ---- GPU only: 256-block sums for the two-level percentile search ----
    uint32_t histBlk[256], anchorBlk[256];
};

// The contiguous CPU-visible part of MLGpuAgg (must mirror the layout above).
struct MLSmall {
    uint32_t z3sum[ML_AGG_Z3], z3max[ML_AGG_Z3], z3cnt[ML_AGG_Z3];
    uint32_t z5sum[ML_AGG_Z5], z5max[ML_AGG_Z5], z5cnt[ML_AGG_Z5];
    uint32_t rowLit[ML_DOWNSAMPLE_H], rowSum[ML_DOWNSAMPLE_H],
        rowNits[ML_DOWNSAMPLE_H];
    uint32_t colLit[ML_DOWNSAMPLE_W], colSum[ML_DOWNSAMPLE_W];
    uint32_t cell[ML_AGG_CELLS];
    uint32_t g[8];
    float q[64];
};

struct SceneFeatures {
    float feat[ML_FEATURE_DIM] = {};
    MLBarBounds bars;
    // The subtitle block, in SOURCE rows, top-down, as EDGES (subTop = its
    // first row, subBot = one past its last). subTop < 0 = no block found.
    // picBot is the picture's bottom edge with that block excluded.
    //
    // mpv composites subtitles into the frame (--vf=sub), so a block is already
    // there when the statistics run. It is found by luminance alone: in a
    // letterbox bar it is the ONLY light in rows that are otherwise exactly
    // black (video black is code 64 and the shader subtracts it), so there is no
    // noise floor to threshold against and no hue or shape model is needed.
    //
    // Deliberately NOT folded into `bars`: the bar rect drives the NLS warp, and
    // a subtitle appearing in a bar must not resize the picture. Measured: with
    // a caption pinned into the bottom bar, the low-end bar count goes 18 -> 0,
    // i.e. the picture rect would grow to the whole frame.
    int subTop = -1, subBot = -1, picBot = -1;
    float peakP995 = 0.0f, activeFrac = 0.0f, meanNits = 0.0f;
    float quant[ML_QUANT_N] = {};   // content-rows quantile table (PQ)
    unsigned frames = 0;          // increments when a new vector is published
    bool valid = false;
};

// The DV mapping the FEATURE tile needs in order to measure what the models
// were trained on. HDR10 / DV P7 / DV P8 carry PQ codes in the base plane, so
// the ordinary tile decode is already correct. DV P5 stores IPTPQc2 instead:
// decoding it with the PQ matrix turns a well-lit white wall into a near-peak
// signal, the gamma model protects those highlights, and the picture darkens.
// For P5 the tile must compose the RPU first (same polynomials, matrices and
// PQ transfer as the fused pass) and measure THAT.
struct DvTile {
    float codeScale;
    int pivN[3];
    float piv[3][9];
    float pivLo[3], pivHi[3];
    float poly[3][8][3];
    float ycc[9], lms[9], yccOff[3];
};

class FeaturePass {
public:
    // uintPlanes: integer P010 planes (the upload path). The zero-copy path
    // feeds the unpacked float planes instead.
    bool init(bool uintPlanes);
    void shutdown();
    bool ready() const { return prog_ != 0; }
    // Execute GPU variants without publishing a scene or retaining readbacks.
    void warmup(GLuint yTex, GLuint uvTex, int srcW, int srcH);

    // Queue this frame's tile render and an asynchronous readback. flipY mirrors
    // the fused pass's source orientation so "top" in the tile is "top" on
    // screen — the bar bounds are meaningless otherwise.
    // srcW/srcH are the SOURCE plane size: the integer variant fetches texels by
    // source coordinate and cannot infer it from the texture.
    void submit(GLuint yTex, GLuint uvTex, int flipY, MLLumaDomain domain,
                int srcW, int srcH, const struct DvTile *dv = nullptr);

    // Harvest a completed readback (one frame late, by design — the transfer is
    // queued, not waited on). Returns true when `out` was refreshed.
    bool poll(SceneFeatures &out);

private:
    bool harvestCpu(SceneFeatures &out, bool publish);
    bool harvestGpu(SceneFeatures &out);

    GLuint prog_ = 0, tex_ = 0, fbo_ = 0, vbo_ = 0, pbo_[2] = {0, 0};
    // GPU aggregation path
    GLuint progAgg_ = 0, texDummy_ = 0, fboAgg_ = 0;
    GLuint progQuant_ = 0, texQuant_ = 0, fboQuant_ = 0;
    GLuint ssbo_[2] = {0, 0};
    GLsync aggSync_[2] = {nullptr, nullptr};
    int aggIdx_ = 0;
    bool gpuAgg_ = false, cpuOnly_ = false, check_ = false;
    MLLumaDomain domain_ = MLLumaDomain::PQ;
    int anchorY0_ = 0, anchorY1_ = ML_DOWNSAMPLE_H;
    MLGpuAgg *agg_ = nullptr;       // scratch for the CPU-clear fallback
    MLSmall small_{};               // CPU-visible slice (a few KB)
    bool timeOn_ = false;
    int statN_ = 0;
    double mapMs_ = 0.0, asmMs_ = 0.0;
    // Fence per PBO: mapping a buffer whose readback is still pending BLOCKS
    // (measured: the player fell to 5.6 Hz when it did). Poll the fence instead
    // and skip the frame if the transfer is not done.
    GLsync sync_[2] = {nullptr, nullptr};
    GLint lY_ = -1, lUV_ = -1, lOut_ = -1, lFlip_ = -1, lSrc_ = -1;
    // DV compose uniforms (P5 only; uDvOnF is 0 on every other source).
    GLint lDvOnF_ = -1, lDvCodeScaleF_ = -1, lDvYccOffF_ = -1, lDvYccF_ = -1,
          lDvLmsF_ = -1, lDvPivLoF_ = -1, lDvPivHiF_ = -1;
    GLint lDvNF_[3] = {-1, -1, -1}, lDvPivF_[3] = {-1, -1, -1},
          lDvCF_[3] = {-1, -1, -1};
    int pboIdx_ = 0;
    float tile_[ML_DOWNSAMPLE_W * ML_DOWNSAMPLE_H] = {};
    uint16_t l16_[ML_DOWNSAMPLE_W * ML_DOWNSAMPLE_H] = {};
    bool uintPlanes_ = false;
    // Orientation and geometry of the last submit. The shader's uFlip decides
    // which end of the readback is the frame's bottom — measured on this box:
    // with uFlip=0, readback row 0 is the frame's BOTTOM row (proved by pinning
    // a caption into the bottom bar and watching the low-index bar count go
    // 18 -> 0). Everything that reasons about "the bottom of the picture" needs
    // this, so it is recorded rather than assumed.
    int flipY_ = 0, srcH_ = 0;
    unsigned frames_ = 0;
};

}  // namespace uq
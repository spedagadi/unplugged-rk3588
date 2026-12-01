#include "scene_features.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <EGL/egl.h>

#include "../ml/tone_spline.h"

// SSBO entry points are core in ES 3.1; keep the constants local so this file
// still compiles against an ES 3.0 header.
#ifndef GL_SHADER_STORAGE_BUFFER
#define GL_SHADER_STORAGE_BUFFER 0x90D2
#endif
#ifndef GL_SHADER_STORAGE_BARRIER_BIT
#define GL_SHADER_STORAGE_BARRIER_BIT 0x00002000
#endif

namespace uq {
namespace {

// ES 3.0 headers do not declare these even though the 3.2 runtime provides
// them; resolve them the same way the EGL image entry points are resolved.
typedef void (*PFN_CLEAR_BUFFER_DATA)(GLenum, GLenum, GLenum, GLenum,
                                      const void *);
typedef void (*PFN_MEMORY_BARRIER)(GLbitfield);
PFN_CLEAR_BUFFER_DATA g_clearBufData = nullptr;
PFN_MEMORY_BARRIER g_memBarrier = nullptr;

const char *kVs =
    "#version 300 es\n"
    "in vec2 pos; in vec2 uv; out vec2 v_uv;\n"
    "void main(){ v_uv = uv; gl_Position = vec4(pos,0.0,1.0); }\n";

// A program's shaders must all declare the same version; the aggregate pass
// needs 310 for the SSBO, so it gets its own vertex shader.
const char *kVs310 =
    "#version 310 es\n"
    "in vec2 pos; in vec2 uv; out vec2 v_uv;\n"
    "void main(){ v_uv = uv; gl_Position = vec4(pos,0.0,1.0); }\n";

// DV P5 FEATURE COMPOSE. The grade models are trained on the DV-COMPOSED PQ
// image. HDR10, P7 and P8 carry PQ codes in the base plane, so the ordinary
// decode below is already that image; P5 stores IPTPQc2, where a well-lit white
// wall reads near peak PQ and the gamma model protects it by darkening the
// whole picture. These functions are the fused pass's own polynomials,
// matrices and PQ transfer (fused_shader.h), applied to the tile so the model
// measures the picture the grade will actually see.
const char *kDvTileFns =
    "uniform float uDvOnF, uDvCodeScaleF;\n"
    "uniform vec3 uDvYccOffF;\n"
    "uniform mat3 uDvYccF, uDvLmsF;\n"
    "uniform vec3 uDvPivLoF, uDvPivHiF;\n"
    "uniform int uDvN0F, uDvN1F, uDvN2F;\n"
    "uniform float uDvPiv0F[9], uDvPiv1F[9], uDvPiv2F[9];\n"
    "uniform vec3 uDvC0F[8], uDvC1F[8], uDvC2F[8];\n"
    "const mat3 DOVI_LMS2RGB_F = mat3(3.06441879, -0.65612108, 0.01736321,\n"
    "                                 -2.16597676, 1.78554118, -0.04725154,\n"
    "                                 0.10155818, -0.12943749, 1.03004253);\n"
    "float pqEotfF(float n){\n"
    "  const float m1 = 0.1593017578125, m2 = 78.84375;\n"
    "  const float c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;\n"
    "  float p = pow(clamp(n, 0.0, 1.0), 1.0 / m2);\n"
    "  float num = max(p - c1, 0.0);\n"
    "  float den = max(c2 - c3 * p, 1e-6);\n"
    "  return pow(num / den, 1.0 / m1);\n"
    "}\n"
    "float pqEncF(float l){\n"
    "  const float m1 = 0.1593017578125, m2 = 78.84375;\n"
    "  const float c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;\n"
    "  float p = pow(max(l, 0.0), m1);\n"
    "  return pow((c1 + c2 * p) / (1.0 + c3 * p), m2);\n"
    "}\n"
    "float dvReshapeF(int c, float s, int n, float piv[9], vec3 co[8]){\n"
    "  int idx = 0;\n"
    "  if (n > 2) { for (int k = 1; k < 8; k++)\n"
    "    if (k < n - 1 && s >= piv[k]) idx = k; }\n"
    "  vec3 pc = co[0];\n"
    "  if (n > 2) { for (int k = 1; k < 8; k++) if (k == idx) pc = co[k]; }\n"
    "  return clamp((pc.z * s + pc.y) * s + pc.x, 0.0, 1.0);\n"
    "}\n"
    "vec3 dvLuma(float Y, vec2 uv){\n"
    // Y/uv are 10-bit codes; the fused pass takes code/1023 * codeScale.
    "  vec3 sigc = clamp(vec3(Y, uv.r, uv.g) * (1.0 / 1023.0) * uDvCodeScaleF,\n"
    "                    uDvPivLoF, uDvPivHiF);\n"
    "  vec3 sig;\n"
    "  sig.x = dvReshapeF(0, sigc.x, uDvN0F, uDvPiv0F, uDvC0F);\n"
    "  sig.y = dvReshapeF(1, sigc.y, uDvN1F, uDvPiv1F, uDvC1F);\n"
    "  sig.z = dvReshapeF(2, sigc.z, uDvN2F, uDvPiv2F, uDvC2F);\n"
    "  vec3 dvc = uDvYccF * (sig - uDvYccOffF);\n"
    "  vec3 nits = DOVI_LMS2RGB_F * (uDvLmsF *\n"
    "      vec3(pqEotfF(dvc.r), pqEotfF(dvc.g), pqEotfF(dvc.b))) * 10000.0;\n"
    "  float luma = dot(max(nits, 0.0),\n"
    "                   vec3(0.2126, 0.7152, 0.0722)) / 10000.0;\n"
    "  return vec3(pqEncF(clamp(luma, 0.0, 1.0)));\n"
    "}\n";

// ps_ml_luma.hlsl, ported: four quadrant samples of the RGB decoded from Y/UV,
// averaged, BT.709 luma. uFlip matches the fused pass's source orientation.
// The #version/precision prelude is added in init() so the shared DV block can
// sit between it and the body.
const char *kFsF =
    "uniform sampler2D uY; uniform sampler2D uUV;\n"
    "uniform vec2 outSize; uniform int uFlip;\n"
    "in vec2 v_uv; out vec4 frag;\n"
    "vec3 rgbFrom(vec2 s){\n"
    "  float Y = texture(uY, s).r * 1023.0;\n"
    "  vec2 uv = texture(uUV, s).rg * 1023.0;\n"
    "  if (uDvOnF > 0.5)\n"
    "    return dvLuma(Y, uv);\n"
    "  float yl = (Y - 64.0) / 876.0;\n"
    "  float cb = (uv.r - 512.0) / 896.0;\n"
    "  float cr = (uv.g - 512.0) / 896.0;\n"
    "  return vec3(yl + 1.4746 * cr, yl - 0.16455 * cb - 0.57135 * cr,\n"
    "              yl + 1.8814 * cb);\n"
    "}\n"
    "void main(){\n"
    "  vec2 c = vec2(v_uv.x, (uFlip != 0) ? 1.0 - v_uv.y : v_uv.y);\n"
    "  vec2 texel = 1.0 / outSize;\n"
    "  vec2 base = c - texel * 0.25;\n"
    "  vec2 st = texel * 0.5;\n"
    "  vec3 acc = vec3(0.0);\n"
    "  for (int dy = 0; dy < 2; dy++)\n"
    "    for (int dx = 0; dx < 2; dx++) {\n"
    "      vec2 s = base + vec2(float(dx), float(dy)) * st;\n"
    "      acc += rgbFrom(s);\n"
    "    }\n"
    "  acc *= 0.25;\n"
    "  frag = vec4(dot(clamp(acc, 0.0, 1.0),\n"
    "                  vec3(0.2126, 0.7152, 0.0722)), 0.0, 0.0, 1.0);\n"
    "}\n";

// Same statistic, reading the upload path's integer P010 planes.
const char *kFsI =
    "uniform highp usampler2D uY; uniform highp usampler2D uUV;\n"
    "uniform vec2 outSize; uniform vec2 srcSize; uniform int uFlip;\n"
    "in vec2 v_uv; out vec4 frag;\n"
    "vec3 rgbFrom(vec2 s){\n"
    // texelFetch takes SOURCE pixels, not tile pixels: sampling [0,1] against the
    // tile size read the top-left 256x144 corner of a 4K frame instead of the
    // whole picture - which for letterboxed content is pure bar, so every
    // statistic came out zero and the bar detector never armed.
    "  ivec2 p = ivec2(clamp(floor(s * srcSize), vec2(0.0), srcSize - 1.0));\n"
    "  float Y = float(texelFetch(uY, p, 0).r >> 6);\n"
    "  uvec2 q = texelFetch(uUV, ivec2(p.x >> 1, p.y >> 1), 0).rg;\n"
    "  if (uDvOnF > 0.5)\n"
    "    return dvLuma(Y, vec2(float(q.r >> 6), float(q.g >> 6)));\n"
    "  float yl = (Y - 64.0) / 876.0;\n"
    "  float cb = (float(q.r >> 6) - 512.0) / 896.0;\n"
    "  float cr = (float(q.g >> 6) - 512.0) / 896.0;\n"
    "  return vec3(yl + 1.4746 * cr, yl - 0.16455 * cb - 0.57135 * cr,\n"
    "              yl + 1.8814 * cb);\n"
    "}\n"
    "void main(){\n"
    "  vec2 c = vec2(v_uv.x, (uFlip != 0) ? 1.0 - v_uv.y : v_uv.y);\n"
    "  vec2 texel = 1.0 / outSize;\n"
    "  vec2 base = c - texel * 0.25;\n"
    "  vec2 st = texel * 0.5;\n"
    "  vec3 acc = vec3(0.0);\n"
    "  for (int dy = 0; dy < 2; dy++)\n"
    "    for (int dx = 0; dx < 2; dx++) {\n"
    "      vec2 s = base + vec2(float(dx), float(dy)) * st;\n"
    "      acc += rgbFrom(s);\n"
    "    }\n"
    "  acc *= 0.25;\n"
    "  frag = vec4(dot(clamp(acc, 0.0, 1.0),\n"
    "                  vec3(0.2126, 0.7152, 0.0722)), 0.0, 0.0, 1.0);\n"
    "}\n";

// ---- GPU aggregation (ES 3.1+) --------------------------------------------
//
// The CPU version of BuildMLFeatures spends 5.8-8.9 ms per frame on the submit
// thread (measured, 4K DV P7, 2026-11-16). This pass moves the per-pixel work
// to the GPU and leaves the CPU only the cheap assembly over the aggregates.
//
// It is deliberately a SEPARATE pass over the finished 256x144 tile rather than
// atomics inside the tile shader: the tile's four-quadrant sampling is a
// verified contract, and leaving it untouched means the aggregate sees exactly
// the texels the CPU path sees.
//
// Bins match BuildMLFeatures exactly: bin = round(clamp(v,0,1) * 65535). The
// crop threshold kCrop16 = 655 and the bright threshold 32767/32768 come from
// the same integer code domain, so content bounds and active cells agree.
const char *kFsAgg =
    "#version 310 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "uniform highp sampler2D uTile;\n"
    "uniform int uY0; uniform int uY1; uniform int uSdr;\n"
    "layout(std430, binding=0) buffer Agg {\n"
    "  uint hist[65536];\n"
    "  uint anchor[65536];\n"
    "  uint z3sum[9]; uint z3max[9]; uint z3cnt[9];\n"
    "  uint z5sum[25]; uint z5max[25]; uint z5cnt[25];\n"
    "  uint rowLit[144]; uint rowSum[144]; uint rowNits[144];\n"
    "  uint colLit[256]; uint colSum[256];\n"
    "  uint cell[144];\n"
    "  uint g[8];\n"
    "  float q[64];\n"
    "  uint histBlk[256]; uint anchorBlk[256];\n"
    "};\n"
    "out vec4 frag;\n"
    "float sdrNitsToPq(float nits){\n"
    "  if (nits <= 0.0) return 0.0;\n"
    "  float n = clamp(nits / 10000.0, 1e-6, 1.0);\n"
    "  float m = pow(n, 0.1593017578125);\n"
    "  return pow((0.8359375 + 18.8515625*m) / (1.0 + 18.6875*m), 78.84375);\n"
    "}\n"
    "float pqToNits(float q){\n"
    "  if (q <= 0.0) return 0.0;\n"
    "  float p = pow(q, 1.0 / 78.84375);\n"
    "  float num = p - 0.8359375;\n"
    "  if (num <= 0.0) return 0.0;\n"
    "  float den = 18.8515625 - 18.6875 * p;\n"
    "  if (den <= 0.0) return 10000.0;\n"
    "  return 10000.0 * pow(num / den, 1.0 / 0.1593017578125);\n"
    "}\n"
    "int zoneOf(int v, int n, int grid){\n"
    "  int r = 0;\n"
    "  for (int i = 1; i < grid; i++) if (v >= (i * n) / grid) r = i;\n"
    "  return r;\n"
    "}\n"
    "void main(){\n"
    "  ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "  float v = texelFetch(uTile, p, 0).r;\n"
    "  if (uSdr != 0) v = sdrNitsToPq(100.0 * pow(clamp(v, 0.0, 1.0), 2.2));\n"
    "  v = clamp(v, 0.0, 1.0);\n"
    "  uint bin = uint(v * 65535.0 + 0.5);\n"
    "  int x = p.x, y = p.y;\n"
    "  atomicAdd(hist[bin], 1u);\n"
    "  atomicAdd(histBlk[bin >> 8], 1u);\n"
    "  atomicAdd(g[1], bin);\n"
    "  atomicMax(g[0], bin);\n"
    "  if (bin >= 32768u) atomicAdd(g[2], 1u);\n"
    "  atomicAdd(rowSum[y], bin);\n"
    "  atomicAdd(colSum[x], bin);\n"
    "  atomicAdd(rowNits[y], uint(pqToNits(float(bin) / 65535.0) * 16.0 + 0.5));\n"
    "  if (bin >= 655u) {\n"
    "    atomicAdd(rowLit[y], 1u);\n"
    "    atomicAdd(colLit[x], 1u);\n"
    "    atomicAdd(g[3], 1u);\n"
    "    atomicAdd(cell[(y / 16) * 16 + (x / 16)], 1u);\n"
    "  }\n"
    "  int r3 = zoneOf(y, 144, 3), c3 = zoneOf(x, 256, 3);\n"
    "  int z3 = r3 * 3 + c3;\n"
    "  atomicAdd(z3sum[z3], bin); atomicMax(z3max[z3], bin);\n"
    "  atomicAdd(z3cnt[z3], 1u);\n"
    "  int r5 = zoneOf(y, 144, 5), c5 = zoneOf(x, 256, 5);\n"
    "  int z5 = r5 * 5 + c5;\n"
    "  atomicAdd(z5sum[z5], bin); atomicMax(z5max[z5], bin);\n"
    "  atomicAdd(z5cnt[z5], 1u);\n"
    "  if (y >= uY0 && y < uY1) {\n"
    "    atomicAdd(anchor[bin], 1u);\n"
    "    atomicAdd(anchorBlk[bin >> 8], 1u);\n"
    "    atomicAdd(g[4], 1u);\n"
    "  }\n"
    "  frag = vec4(0.0);\n"
    "}\n";

// ---- GPU percentile / quantile solve --------------------------------------
//
// 40 fragments. Indices 0-5 are the trained percentiles over the full
// histogram; 6 is the content-rows anchor peak (99.5); 7-39 are the 33-point
// quantile table over the anchor histogram. A two-level search (256 block
// sums, then 256 bins) finds the exact bin the CPU walk would have found, so
// the 88-dim contract does not move.
const char *kFsQuant =
    "#version 310 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    "layout(std430, binding=0) buffer Agg {\n"
    "  uint hist[65536];\n"
    "  uint anchor[65536];\n"
    "  uint z3sum[9]; uint z3max[9]; uint z3cnt[9];\n"
    "  uint z5sum[25]; uint z5max[25]; uint z5cnt[25];\n"
    "  uint rowLit[144]; uint rowSum[144]; uint rowNits[144];\n"
    "  uint colLit[256]; uint colSum[256];\n"
    "  uint cell[144];\n"
    "  uint g[8];\n"
    "  float q[64];\n"
    "  uint histBlk[256]; uint anchorBlk[256];\n"
    "};\n"
    "out vec4 frag;\n"
    "uint findHist(uint want, bool strict){\n"
    "  uint seen = 0u; int blk = 0;\n"
    "  for (; blk < 256; blk++) {\n"
    "    uint next = seen + histBlk[blk];\n"
    "    if (strict ? (want < next) : (want <= next)) break;\n"
    "    seen = next;\n"
    "  }\n"
    "  if (blk >= 256) return 65535u;\n"
    "  uint base = uint(blk) * 256u;\n"
    "  for (uint i = 0u; i < 256u; i++) {\n"
    "    uint next = seen + hist[base + i];\n"
    "    if (strict ? (want < next) : (want <= next)) return base + i;\n"
    "    seen = next;\n"
    "  }\n"
    "  return 65535u;\n"
    "}\n"
    "uint findAnchor(uint want, bool strict){\n"
    "  uint seen = 0u; int blk = 0;\n"
    "  for (; blk < 256; blk++) {\n"
    "    uint next = seen + anchorBlk[blk];\n"
    "    if (strict ? (want < next) : (want <= next)) break;\n"
    "    seen = next;\n"
    "  }\n"
    "  if (blk >= 256) return 65535u;\n"
    "  uint base = uint(blk) * 256u;\n"
    "  for (uint i = 0u; i < 256u; i++) {\n"
    "    uint next = seen + anchor[base + i];\n"
    "    if (strict ? (want < next) : (want <= next)) return base + i;\n"
    "    seen = next;\n"
    "  }\n"
    "  return 65535u;\n"
    "}\n"
    "void main(){\n"
    "  int i = int(gl_FragCoord.x);\n"
    "  if (i < 6) {\n"
    "    float t = (i == 0) ? 0.25 : (i == 1) ? 0.50 : (i == 2) ? 0.75 :\n"
    "              (i == 3) ? 0.90 : (i == 4) ? 0.95 : 0.99;\n"
    "    float posf = t * 36863.0;\n"
    "    uint lower = uint(posf);\n"
    "    uint lb = findHist(lower, true);\n"
    "    uint ub = findHist(lower + 1u, true);\n"
    "    float frac = posf - float(lower);\n"
    "    q[i] = (float(lb) * (1.0 - frac) + float(ub) * frac) / 65535.0;\n"
    "  } else if (i == 6) {\n"
    // Content-rows histogram, falling back to the full histogram when the
    // anchor is empty (exactly what the CPU does).
    "    bool useH = (g[4] == 0u);\n"
    "    uint count = useH ? 36864u : g[4];\n"
    "    float posf = 0.995 * float(count - 1u);\n"
    "    uint lower = uint(posf);\n"
    "    uint lb = useH ? findHist(lower, true)\n"
    "                   : findAnchor(lower, true);\n"
    "    uint ub = useH ? findHist(lower + 1u, true)\n"
    "                   : findAnchor(lower + 1u, true);\n"
    "    float frac = posf - float(lower);\n"
    "    q[i] = (float(lb) * (1.0 - frac) + float(ub) * frac) / 65535.0;\n"
    "  } else {\n"
    "    bool useH = (g[4] == 0u);\n"
    "    uint count = useH ? 36864u : g[4];\n"
    "    float t = float(i - 7) / 32.0;\n"
    "    float wantf = t * float(count);\n"
    "    uint want = uint(ceil(wantf));\n"
    "    uint b = useH ? findHist(want, false) : findAnchor(want, false);\n"
    "    q[i] = float(b) / 65535.0;\n"
    "  }\n"
    "  frag = vec4(0.0);\n"
    "}\n";

// ---- the subtitle block ----------------------------------------------------
//
// A caption in a letterbox bar is the only light in rows that are otherwise
// EXACTLY black: video black is code 64 and the tile shader subtracts it, so a
// bar reads as PQ 0.00 with no noise floor to threshold against. Luminance alone
// finds the block — colour-blind, no shape model, no per-title tuning.
namespace {

constexpr int kLitCount = 2;       // of 256 samples: a stray code is not a block
constexpr int kMaxBandRows = 20;   // 20/144 of the frame: a 4-line block at 4K
constexpr int kCrop16 = 655;       // kCropLimit (0.01 PQ) of a 16-bit readback

void FindSubBandFromRows(const int *litRows, int srcH, SceneFeatures &out) {
    out.subTop = out.subBot = out.picBot = -1;

    // litRows[] is already in FRAME order, index 0 = the frame's top row.
    const int *litB = litRows;

    const int s = srcH > 0 ? srcH : ML_DOWNSAMPLE_H;
    auto edge = [&](int tRow) { return (tRow + 1) * s / ML_DOWNSAMPLE_H; };
    auto topEdge = [&](int tRow) { return tRow * s / ML_DOWNSAMPLE_H; };

    // The lowest lit run. A picture whose bottom rows are lit is CONTIGUOUS
    // with the picture above it, which is what rules it out as a block.
    int lo = ML_DOWNSAMPLE_H - 1;
    while (lo >= 0 && !litB[lo]) lo--;
    if (lo < 0) return;                              // nothing lit at all
    // Provisional: with no block below it, the picture's bottom edge IS the
    // last lit row. That is the normal case and the one that matters when no
    // caption is on screen at all.
    out.picBot = edge(lo);
    int top = lo;
    while (top > 0 && litB[top - 1]) top--;
    if (lo - top + 1 > kMaxBandRows) return;         // tall: that is the picture
    int above = top - 1;
    while (above >= 0 && !litB[above]) above--;
    if (above < 0) return;                           // no picture above the run
    out.picBot = edge(above);
    if (above != top - 1) {
        // Empty rows separate it from the picture: a caption in the bar.
        out.subTop = topEdge(top);
        out.subBot = edge(lo);
    }
    // Otherwise it touches the picture: captions authored INSIDE the picture.
    // No band then — the caller wants "unknown", not a wrong number.
    //
    // out.bars is deliberately NOT touched. It drives the NLS warp, and the warp
    // geometry is a verified thing: a caption appearing must never resize the
    // picture.
}

// The CPU path's lit-row extraction (from the readback), kept for the A/B.
void FindSubBand(const uint16_t *l16, int topDown, int srcH, SceneFeatures &out) {
    int litB[ML_DOWNSAMPLE_H] = {};
    for (int t = 0; t < ML_DOWNSAMPLE_H; t++) {
        const int tIdx = topDown ? t : (ML_DOWNSAMPLE_H - 1 - t);
        const uint16_t *row = l16 + (size_t)tIdx * ML_DOWNSAMPLE_W;
        int n = 0;
        for (int x = 0; x < ML_DOWNSAMPLE_W && n < kLitCount; x++)
            if (row[x] >= kCrop16) n++;
        litB[t] = n;
    }
    FindSubBandFromRows(litB, srcH, out);
}

// ---- assembly from the GPU aggregates --------------------------------------
//
// This is the CPU half of BuildMLFeatures, with every per-pixel loop replaced by
// an accumulator. Percentiles are one cumulative walk over the 65536-bin
// histogram, not one walk per percentile.

constexpr float kCropLimit = 0.01f;

// The percentile and quantile walks live on the GPU now (kFsQuant); the CPU
// only assembles scalars from MLSmall.

void BuildFromAgg(const MLSmall &a, SceneFeatures &out, int topDown, int srcH) {
    const int w = ML_DOWNSAMPLE_W, h = ML_DOWNSAMPLE_H, total = w * h;
    float *f = out.feat;

    // [0..8] global luma statistics. The six percentiles were resolved on the
    // GPU by the quantile pass (q[0..5]) against the same 65536 bins.
    f[0] = (float)a.g[0] / 65535.0f;
    f[1] = (float)((double)a.g[1] / (65535.0 * total));
    f[2] = (float)a.g[2] / (float)total;
    for (int i = 0; i < 6; i++) f[3 + i] = a.q[i];

    // row/col means
    float rowMean[ML_DOWNSAMPLE_H];
    float colMean[ML_DOWNSAMPLE_W];
    for (int y = 0; y < h; y++)
        rowMean[y] = (float)((double)a.rowSum[y] / (65535.0 * w));
    for (int x = 0; x < w; x++)
        colMean[x] = (float)((double)a.colSum[x] / (65535.0 * h));

    // [9..76] zones
    for (int z = 0; z < 9; z++) {
        const uint32_t cnt = a.z3cnt[z];
        f[9 + z] = cnt ? (float)((double)a.z3sum[z] / (65535.0 * cnt)) : 0.0f;
        f[18 + z] = (float)a.z3max[z] / 65535.0f;
    }
    for (int z = 0; z < 25; z++) {
        const uint32_t cnt = a.z5cnt[z];
        f[27 + z] = cnt ? (float)((double)a.z5sum[z] / (65535.0 * cnt)) : 0.0f;
        f[52 + z] = (float)a.z5max[z] / 65535.0f;
    }

    // [85]/[86] letterbox rows
    const float bar_threshold = 0.002f;
    int top_bars = 0, bottom_bars = 0;
    for (int y = 0; y < h; y++) {
        if (rowMean[y] < bar_threshold) top_bars = y + 1;
        else break;
    }
    for (int y = h - 1; y >= 0; y--) {
        if (rowMean[y] < bar_threshold) bottom_bars = h - y;
        else break;
    }
    f[85] = (float)top_bars / h;
    f[86] = (float)bottom_bars / h;

    // pillarbox columns (MLBarBounds only, never the trained slots)
    int left_bars = 0, right_bars = 0;
    for (int x = 0; x < w; x++) {
        if (colMean[x] < bar_threshold) left_bars = x + 1;
        else break;
    }
    for (int x = w - 1; x >= 0; x--) {
        if (colMean[x] < bar_threshold) right_bars = w - x;
        else break;
    }
    const int contentLeft = left_bars;
    const int contentRight = w - 1 - right_bars;

    // content rows from the kCrop lit counts (same rule as the CPU path)
    int contentTop = h, contentBottom = -1;
    for (int y = 0; y < h; y++)
        if (a.rowLit[y]) { if (contentTop == h) contentTop = y; contentBottom = y; }

    // [77..84] spline knots
    float spline_lut[256];
    BuildToneMapSplineLUT(f[0], f[1], spline_lut);
    const int knot_indices[8] = {0, 36, 73, 109, 146, 182, 219, 255};
    for (int i = 0; i < 8; i++) f[77 + i] = spline_lut[knot_indices[i]];

    // [87] compression strength
    const float f0_den = std::min(0.90f, std::max(f[0], 1e-6f));
    f[87] = 0.5444f / f0_den;

    // Anchor peak and quantile table: resolved on the GPU (q[6], q[7..39]) from
    // the content-rows histogram, including the empty-anchor fallback.
    out.peakP995 = a.q[6];
    for (int i = 0; i < ML_QUANT_N; i++) out.quant[i] = a.q[7 + i];

    // active cell fraction
    int cellsOn = 0;
    for (int i = 0; i < 144; i++)
        if (a.cell[i]) cellsOn++;
    out.activeFrac = (float)cellsOn / 144.0f;

    // mean luminance in nits over the content rows
    if (contentBottom >= contentTop) {
        double acc = 0.0;
        long long cnt = 0;
        for (int y = contentTop; y <= contentBottom; y++) {
            acc += (double)a.rowNits[y] / 16.0;
            cnt += w;
        }
        out.meanNits = cnt ? (float)(acc / (double)cnt) : 0.0f;
    } else {
        out.meanNits = 0.0f;
    }

    out.bars = MLBarBounds();
    out.bars.contentTop = contentTop;
    out.bars.contentBottom = contentBottom;
    out.bars.contentLeft = (contentRight >= contentLeft) ? contentLeft : 0;
    out.bars.contentRight = (contentRight >= contentLeft) ? contentRight : -1;
    out.bars.threshold = kCropLimit;

    // Subtitle band: lit rows in FRAME order.
    int litB[ML_DOWNSAMPLE_H] = {};
    for (int t = 0; t < ML_DOWNSAMPLE_H; t++) {
        const int tIdx = topDown ? t : (ML_DOWNSAMPLE_H - 1 - t);
        litB[t] = a.rowLit[tIdx] ? kLitCount : 0;
    }
    FindSubBandFromRows(litB, srcH, out);
}

}  // namespace

GLuint compile(GLenum type, const char *src) {
    GLuint id = glCreateShader(type);
    glShaderSource(id, 1, &src, nullptr);
    glCompileShader(id);
    GLint ok = 0;
    glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(id, sizeof log, nullptr, log);
        fprintf(stderr, "features shader: %s\n", log);
    }
    return id;
}

}  // namespace

bool FeaturePass::init(bool uintPlanes) {
    uintPlanes_ = uintPlanes;
    fprintf(stderr, "features: GL %s | GLSL %s\n",
            (const char *)glGetString(GL_VERSION),
            (const char *)glGetString(GL_SHADING_LANGUAGE_VERSION));

    // ZION_FEAT_CPU=1 keeps the original per-pixel CPU path (A/B).
    {
        const char *e = getenv("ZION_FEAT_CPU");
        cpuOnly_ = e && e[0] != '0';
        check_ = getenv("ZION_FEAT_CHECK") != nullptr;
        if (cpuOnly_) check_ = false;
    }
    gpuAgg_ = !cpuOnly_;
    timeOn_ = getenv("ZION_FEAT_TIME") != nullptr;

    glGenTextures(1, &tex_);
    glBindTexture(GL_TEXTURE_2D, tex_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, ML_DOWNSAMPLE_W, ML_DOWNSAMPLE_H,
                 0, GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, tex_, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "features: tile FBO incomplete (cannot read statistics)\n");
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        shutdown();
        return false;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    prog_ = glCreateProgram();
    glAttachShader(prog_, compile(GL_VERTEX_SHADER, kVs));
    // The prelude is assembled here so the shared DV block can precede the
    // body (GLSL needs functions declared before use).
    std::string fsSrc = std::string("#version 300 es\nprecision highp float;\n");
    if (uintPlanes) fsSrc += "precision highp int;\n";
    fsSrc += kDvTileFns;
    fsSrc += uintPlanes ? kFsI : kFsF;
    glAttachShader(prog_, compile(GL_FRAGMENT_SHADER, fsSrc.c_str()));
    glLinkProgram(prog_);
    GLint ok = 0;
    glGetProgramiv(prog_, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetProgramInfoLog(prog_, sizeof log, nullptr, log);
        fprintf(stderr, "features link: %s\n", log);
        shutdown();
        return false;
    }
    lY_ = glGetUniformLocation(prog_, "uY");
    lUV_ = glGetUniformLocation(prog_, "uUV");
    lOut_ = glGetUniformLocation(prog_, "outSize");
    lSrc_ = glGetUniformLocation(prog_, "srcSize");
    lFlip_ = glGetUniformLocation(prog_, "uFlip");
    lDvOnF_ = glGetUniformLocation(prog_, "uDvOnF");
    lDvCodeScaleF_ = glGetUniformLocation(prog_, "uDvCodeScaleF");
    lDvYccOffF_ = glGetUniformLocation(prog_, "uDvYccOffF");
    lDvYccF_ = glGetUniformLocation(prog_, "uDvYccF");
    lDvLmsF_ = glGetUniformLocation(prog_, "uDvLmsF");
    lDvPivLoF_ = glGetUniformLocation(prog_, "uDvPivLoF");
    lDvPivHiF_ = glGetUniformLocation(prog_, "uDvPivHiF");
    {
        const char *nN[3] = {"uDvN0F", "uDvN1F", "uDvN2F"};
        const char *nP[3] = {"uDvPiv0F", "uDvPiv1F", "uDvPiv2F"};
        const char *nC[3] = {"uDvC0F", "uDvC1F", "uDvC2F"};
        for (int c = 0; c < 3; c++) {
            lDvNF_[c] = glGetUniformLocation(prog_, nN[c]);
            lDvPivF_[c] = glGetUniformLocation(prog_, nP[c]);
            lDvCF_[c] = glGetUniformLocation(prog_, nC[c]);
        }
    }
    glUseProgram(prog_);
    glUniform1i(lY_, 0);
    glUniform1i(lUV_, 1);
    glUniform2f(lOut_, (float)ML_DOWNSAMPLE_W, (float)ML_DOWNSAMPLE_H);
    glUniform1f(lDvOnF_, 0.0f);

    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    const float quad[] = {-1, -1, 0, 1, 1, -1, 1, 1, 1, 1, 1, 0,
                          -1, -1, 0, 1, 1, 1,  1, 0, -1, 1, 0, 0};
    glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);

    glGenBuffers(2, pbo_);
    for (int i = 0; i < 2; i++) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo_[i]);
        glBufferData(GL_PIXEL_PACK_BUFFER, sizeof(tile_), nullptr,
                     GL_STREAM_READ);
    }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    pboIdx_ = 0;

    // ---- GPU aggregation objects ----
    if (gpuAgg_) {
        g_clearBufData = (PFN_CLEAR_BUFFER_DATA)eglGetProcAddress(
            "glClearBufferData");
        g_memBarrier = (PFN_MEMORY_BARRIER)eglGetProcAddress("glMemoryBarrier");
        // A 256x144 R8 dummy target: the aggregate shader has no colour
        // output, and rasterisation is clipped to the framebuffer, so the
        // target must be the tile's size.
        glGenTextures(1, &texDummy_);
        glBindTexture(GL_TEXTURE_2D, texDummy_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, ML_DOWNSAMPLE_W, ML_DOWNSAMPLE_H,
                     0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glGenFramebuffers(1, &fboAgg_);
        glBindFramebuffer(GL_FRAMEBUFFER, fboAgg_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, texDummy_, 0);
        const bool aggOk =
            glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);

        progAgg_ = glCreateProgram();
        glAttachShader(progAgg_, compile(GL_VERTEX_SHADER, kVs310));
        GLuint fs = compile(GL_FRAGMENT_SHADER, kFsAgg);
        glAttachShader(progAgg_, fs);
        glLinkProgram(progAgg_);
        GLint lok = 0;
        glGetProgramiv(progAgg_, GL_LINK_STATUS, &lok);
        if (!lok) {
            char log[2048];
            glGetProgramInfoLog(progAgg_, sizeof log, nullptr, log);
            fprintf(stderr, "features aggregate link: %s\n", log);
        }
        // The quantile pass: 64 fragments, 40 used.
        glGenTextures(1, &texQuant_);
        glBindTexture(GL_TEXTURE_2D, texQuant_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, 64, 1, 0, GL_RED,
                     GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glGenFramebuffers(1, &fboQuant_);
        glBindFramebuffer(GL_FRAMEBUFFER, fboQuant_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                               GL_TEXTURE_2D, texQuant_, 0);
        const bool qOk =
            glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        progQuant_ = glCreateProgram();
        glAttachShader(progQuant_, compile(GL_VERTEX_SHADER, kVs310));
        glAttachShader(progQuant_, compile(GL_FRAGMENT_SHADER, kFsQuant));
        glLinkProgram(progQuant_);
        GLint qlok = 0;
        glGetProgramiv(progQuant_, GL_LINK_STATUS, &qlok);
        if (!qlok) {
            char log[2048];
            glGetProgramInfoLog(progQuant_, sizeof log, nullptr, log);
            fprintf(stderr, "features quantile link: %s\n", log);
        }
        if (!aggOk || !lok || !qOk || !qlok) {
            fprintf(stderr,
                    "features: GPU aggregation unavailable — using the CPU "
                    "path\n");
            gpuAgg_ = false;
        } else {
            for (int i = 0; i < 2; i++) {
                glGenBuffers(1, &ssbo_[i]);
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_[i]);
                glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(MLGpuAgg),
                             nullptr, GL_DYNAMIC_COPY);
            }
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
            agg_ = new MLGpuAgg();
        }
    }

    fprintf(stderr, "features: tile ready (%dx%d, %s planes, %s)\n",
            ML_DOWNSAMPLE_W, ML_DOWNSAMPLE_H, uintPlanes ? "integer" : "float",
            gpuAgg_ ? "GPU aggregation" : "CPU statistics");
    return true;
}

void FeaturePass::shutdown() {
    if (prog_) glDeleteProgram(prog_);
    if (progAgg_) glDeleteProgram(progAgg_);
    if (progQuant_) glDeleteProgram(progQuant_);
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (pbo_[0]) glDeleteBuffers(2, pbo_);
    if (ssbo_[0]) glDeleteBuffers(2, ssbo_);
    for (int i = 0; i < 2; i++)
        if (sync_[i]) { glDeleteSync(sync_[i]); sync_[i] = nullptr; }
    for (int i = 0; i < 2; i++)
        if (aggSync_[i]) { glDeleteSync(aggSync_[i]); aggSync_[i] = nullptr; }
    if (fbo_) glDeleteFramebuffers(1, &fbo_);
    if (fboAgg_) glDeleteFramebuffers(1, &fboAgg_);
    if (fboQuant_) glDeleteFramebuffers(1, &fboQuant_);
    if (tex_) glDeleteTextures(1, &tex_);
    if (texDummy_) glDeleteTextures(1, &texDummy_);
    if (texQuant_) glDeleteTextures(1, &texQuant_);
    delete agg_;
    agg_ = nullptr;
    prog_ = progAgg_ = progQuant_ = vbo_ = fbo_ = fboAgg_ = fboQuant_ = 0;
    tex_ = texDummy_ = texQuant_ = 0;
    pbo_[0] = pbo_[1] = 0;
    ssbo_[0] = ssbo_[1] = 0;
}

void FeaturePass::warmup(GLuint yTex, GLuint uvTex, int srcW, int srcH) {
    submit(yTex, uvTex, 1, MLLumaDomain::PQ, srcW, srcH);
    glFinish();
    for (int i = 0; i < 2; ++i) {
        if (sync_[i]) { glDeleteSync(sync_[i]); sync_[i] = nullptr; }
        if (aggSync_[i]) { glDeleteSync(aggSync_[i]); aggSync_[i] = nullptr; }
    }
    pboIdx_ = aggIdx_ = 0;
}

void FeaturePass::submit(GLuint yTex, GLuint uvTex, int flipY,
                         MLLumaDomain domain, int srcW, int srcH,
                         const DvTile *dv) {
    if (!prog_ || !yTex) return;
    domain_ = domain;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, ML_DOWNSAMPLE_W, ML_DOWNSAMPLE_H);
    glUseProgram(prog_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, yTex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, uvTex);
    glUniform1i(lFlip_, flipY ? 1 : 0);
    glUniform2f(lSrc_, (float)srcW, (float)srcH);
    // DV P5: compose the RPU in the tile so the models see the same PQ image
    // the fused pass will grade. Every other source leaves this at 0.
    if (dv) {
        glUniform1f(lDvOnF_, 1.0f);
        glUniform1f(lDvCodeScaleF_, dv->codeScale);
        glUniform3fv(lDvYccOffF_, 1, dv->yccOff);
        glUniformMatrix3fv(lDvYccF_, 1, GL_TRUE, dv->ycc);
        glUniformMatrix3fv(lDvLmsF_, 1, GL_TRUE, dv->lms);
        glUniform3fv(lDvPivLoF_, 1, dv->pivLo);
        glUniform3fv(lDvPivHiF_, 1, dv->pivHi);
        for (int c = 0; c < 3; c++) {
            if (lDvNF_[c] < 0) continue;
            glUniform1i(lDvNF_[c], dv->pivN[c]);
            glUniform1fv(lDvPivF_[c], 9, dv->piv[c]);
            glUniform3fv(lDvCF_[c], 8, &dv->poly[c][0][0]);
        }
    } else {
        glUniform1f(lDvOnF_, 0.0f);
    }
    flipY_ = flipY ? 1 : 0;
    srcH_ = srcH;
    const GLint p = glGetAttribLocation(prog_, "pos");
    const GLint u = glGetAttribLocation(prog_, "uv");
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    if (p >= 0) {
        glEnableVertexAttribArray(p);
        glVertexAttribPointer(p, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
    }
    if (u >= 0) {
        glEnableVertexAttribArray(u);
        glVertexAttribPointer(u, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
    }
    glDrawArrays(GL_TRIANGLES, 0, 6);

    // CPU path (A/B or validation): queued, not waited on.
    if (!gpuAgg_ || check_) {
        glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo_[pboIdx_]);
        glReadPixels(0, 0, ML_DOWNSAMPLE_W, ML_DOWNSAMPLE_H, GL_RED, GL_FLOAT, 0);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        if (sync_[pboIdx_]) glDeleteSync(sync_[pboIdx_]);
        sync_[pboIdx_] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        pboIdx_ ^= 1;
    }

    // GPU aggregation into the buffer NOT being harvested this frame.
    if (gpuAgg_) {
        const int i = aggIdx_;
        // If the slot's fence from two frames ago was never harvested, do not
        // overwrite it: skip this frame's aggregate rather than block.
        if (aggSync_[i]) {
            GLenum r = glClientWaitSync(aggSync_[i], 0, 0);
            if (r == GL_TIMEOUT_EXPIRED) {
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                return;
            }
            glDeleteSync(aggSync_[i]);
            aggSync_[i] = nullptr;
        }
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_[i]);
        if (g_clearBufData) {
            g_clearBufData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, GL_RED_INTEGER,
                           GL_UNSIGNED_INT, nullptr);
        } else {
            // Fallback: zero on the CPU and upload. One 528 KB copy, still
            // far cheaper than the per-pixel statistics this replaces.
            memset(agg_, 0, sizeof(MLGpuAgg));
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(MLGpuAgg),
                            agg_);
        }
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, ssbo_[i]);
        glBindFramebuffer(GL_FRAMEBUFFER, fboAgg_);
        glViewport(0, 0, ML_DOWNSAMPLE_W, ML_DOWNSAMPLE_H);
        glUseProgram(progAgg_);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex_);
        glUniform1i(glGetUniformLocation(progAgg_, "uTile"), 0);
        // The anchor histogram needs the PICTURE rows, which are only known
        // after this frame's row means are read. Use the previous frame's bar
        // rows: the feature vector is already published one frame late.
        glUniform1i(glGetUniformLocation(progAgg_, "uY0"), anchorY0_);
        glUniform1i(glGetUniformLocation(progAgg_, "uY1"), anchorY1_);
        glUniform1i(glGetUniformLocation(progAgg_, "uSdr"),
                    domain_ == MLLumaDomain::SDRGamma22 ? 1 : 0);
        const GLint ap = glGetAttribLocation(progAgg_, "pos");
        const GLint au = glGetAttribLocation(progAgg_, "uv");
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        if (ap >= 0) {
            glEnableVertexAttribArray(ap);
            glVertexAttribPointer(ap, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
        }
        if (au >= 0) {
            glEnableVertexAttribArray(au);
            glVertexAttribPointer(au, 2, GL_FLOAT, GL_FALSE, 16, (void *)8);
        }
        glDrawArrays(GL_TRIANGLES, 0, 6);
        if (g_memBarrier) g_memBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

        // Percentile/quantile solve over the aggregates just written.
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, ssbo_[i]);
        glBindFramebuffer(GL_FRAMEBUFFER, fboQuant_);
        glViewport(0, 0, 64, 1);
        glUseProgram(progQuant_);
        const GLint qp = glGetAttribLocation(progQuant_, "pos");
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        if (qp >= 0) {
            glEnableVertexAttribArray(qp);
            glVertexAttribPointer(qp, 2, GL_FLOAT, GL_FALSE, 16, (void *)0);
        }
        glDrawArrays(GL_TRIANGLES, 0, 6);
        if (g_memBarrier) g_memBarrier(GL_SHADER_STORAGE_BARRIER_BIT);

        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        aggSync_[i] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        aggIdx_ ^= 1;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

bool FeaturePass::harvestCpu(SceneFeatures &out, bool publish) {
    static bool primed = false;
    bool got = primed;
    const int idx = pboIdx_;
    if (got && !sync_[idx]) got = false;
    if (got) {
        GLenum r = glClientWaitSync(sync_[idx], 0, 0);
        if (r == GL_TIMEOUT_EXPIRED) {
            got = false;
        } else {
            glDeleteSync(sync_[idx]);
            sync_[idx] = nullptr;
            glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo_[idx]);
            void *ptr = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, sizeof(tile_),
                                         GL_MAP_READ_BIT);
            if (ptr) {
                memcpy(tile_, ptr, sizeof(tile_));
                glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
            } else {
                got = false;
            }
            glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        }
    }
    primed = true;
    if (!got) return false;

    for (int i = 0; i < ML_DOWNSAMPLE_W * ML_DOWNSAMPLE_H; i++)
        l16_[i] = (uint16_t)(tile_[i] * 65535.0f + 0.5f);
    SceneFeatures tmp;
    tmp.bars = MLBarBounds();
    BuildMLFeatures(l16_, ML_DOWNSAMPLE_W, tmp.feat, MLLumaDomain::PQ,
                    &tmp.bars, nullptr, &tmp.peakP995, &tmp.activeFrac,
                    &tmp.meanNits);
    FindSubBand(l16_, flipY_, srcH_, tmp);
    out = tmp;
    if (publish) {
        out.frames = ++frames_;
        out.valid = true;
    }
    return true;
}

bool FeaturePass::harvestGpu(SceneFeatures &out) {
    const int idx = aggIdx_;   // submit() flipped it: this is the previous frame
    if (!aggSync_[idx]) return false;
    GLenum r = glClientWaitSync(aggSync_[idx], 0, 0);
    if (r == GL_TIMEOUT_EXPIRED) return false;
    glDeleteSync(aggSync_[idx]);
    aggSync_[idx] = nullptr;
    using clk = std::chrono::steady_clock;
    auto now = [] {
        return std::chrono::duration<double, std::milli>(
                   clk::now().time_since_epoch())
            .count();
    };
    const double t0 = now();
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, ssbo_[idx]);
    void *ptr = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, sizeof(MLGpuAgg),
                                 GL_MAP_READ_BIT);
    if (!ptr) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        return false;
    }
    const double t1 = now();
    // Only the CPU-visible slice leaves the GPU: the two 65536-bin histograms
    // stay behind (the percentile solve already ran on the GPU), so this is
    // ~4.6 KB, not 528 KB. Reading the big buffer here cost 3.5 ms.
    static_assert(sizeof(MLSmall) ==
                      offsetof(MLGpuAgg, histBlk) - offsetof(MLGpuAgg, z3sum),
                  "MLSmall must mirror the contiguous CPU-visible region");
    memcpy(&small_, (const char *)ptr + offsetof(MLGpuAgg, z3sum),
           sizeof(MLSmall));
    glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    const double t1b = now();
    BuildFromAgg(small_, out, flipY_, srcH_);
    const double t2 = now();
    mapMs_ += t1b - t0;
    asmMs_ += t2 - t1b;
    if (timeOn_ && ++statN_ % 120 == 0) {
        fprintf(stderr,
                "feat: map %.2f ms  assemble %.2f ms  (per frame, n=120)\n",
                mapMs_ / 120.0, asmMs_ / 120.0);
        mapMs_ = asmMs_ = 0.0;
    }
    out.frames = ++frames_;
    out.valid = true;
    return true;
}

bool FeaturePass::poll(SceneFeatures &out) {
    if (!prog_) return false;
    if (!agg_) {
        // CPU-only path: the original behaviour.
        return harvestCpu(out, true);
    }

    bool got = harvestGpu(out);
    if (check_) {
        SceneFeatures cpu;
        const bool gotCpu = harvestCpu(cpu, false);
        if (got && gotCpu) {
            float maxd = 0.0f;
            int at = 0;
            for (int i = 0; i < ML_FEATURE_DIM; i++) {
                const float d = fabsf(cpu.feat[i] - out.feat[i]);
                if (d > maxd) { maxd = d; at = i; }
            }
            static int logs = 0;
            if (logs++ < 40)
                fprintf(stderr,
                        "featcheck: max|d|=%.6f at f[%d] cpu=%.6f gpu=%.6f  "
                        "peak cpu=%.5f gpu=%.5f  nits cpu=%.1f gpu=%.1f  "
                        "active cpu=%.4f gpu=%.4f\n",
                        maxd, at, cpu.feat[at], out.feat[at], cpu.peakP995,
                        out.peakP995, cpu.meanNits, out.meanNits,
                        cpu.activeFrac, out.activeFrac);
        } else if (!got && gotCpu) {
            // GPU not ready this frame: publish the CPU result so the picture
            // never starves during the check.
            out = cpu;
            out.frames = ++frames_;
            out.valid = true;
            got = true;
        }
    }
    if (got) {
        // Bar rows for the next frame's anchor histogram. features[85]/[86] are
        // the top/bottom bar heights as fractions; the content band is
        // [top_bars, h - bottom_bars).
        const int y0 = (int)(out.feat[85] * ML_DOWNSAMPLE_H + 0.5f);
        const int y1 = ML_DOWNSAMPLE_H -
                       (int)(out.feat[86] * ML_DOWNSAMPLE_H + 0.5f);
        anchorY0_ = std::min(std::max(y0, 0), ML_DOWNSAMPLE_H);
        anchorY1_ = std::min(std::max(y1, anchorY0_ + 1), ML_DOWNSAMPLE_H);
    }
    return got;
}

}  // namespace uq
// Input stage: capture layout -> planar R16F/RG16F code-space textures.
//
// Owns the unpack program and the two plane textures. The fused pass samples
// these; the VP backend feeds it an R8 view of the capture buffer. Only the
// packed 10-bit 4:2:2 layout (NV20) is supported here; the 8-bit SDR layouts
// are handled by the direct-view path until they are folded into the post
// chain.
#pragma once

#include <GLES3/gl3.h>

namespace uq {

class YuvInput {
public:
    bool init(int width, int height);
    void shutdown();

    // 4:2:2 (NV20, VP ingest) is the default; 4:2:0 (NV15, MPP decode) carries
    // half as many chroma rows, so the UV plane is allocated at h/2 and the
    // fused pass indexes it with (luma row >> 1). Call this BEFORE init().
    // Duplicating the rows instead doubled the chroma unpack for nothing: the
    // UV pass then cost as much as the whole 4K luma pass.
    void setChroma420(bool on) { chroma420_ = on; }

    // 8-bit 4:2:2/4:2:0 (NV16/NV12): one byte per sample, so the packed-bit
    // reader is not used at all. The HDMI RX drops to NV16 when a Dolby Vision
    // source is connected, so a DV capture arrives on this path. Call BEFORE
    // init() â€” it selects the unpack shader.
    void setEightBit(bool on) { eightBit_ = on; }

    // 4:4:4 (NV24): full-width chroma, two bytes per pixel after the luma
    // plane (the RX delivers this for ordinary SDR input). Call BEFORE init().
    void setChroma444(bool on) { chroma444_ = on; }

    // Runs the unpack passes for one frame from an R8 capture texture whose
    // rows are `captureW` texels wide. Plane starts are texture row offsets;
    // by default Y starts at 0 and UV immediately after the visible height.
    void unpack(GLuint captureR8, int captureW = 0,
                int chromaRow = -1, int lumaRow = 0);

    GLuint yTexture() const { return texY_; }
    GLuint uvTexture() const { return texUV_; }
    int width() const { return w_; }
    int height() const { return h_; }

private:
    int w_ = 0, h_ = 0;
    GLuint prog_ = 0, texY_ = 0, fboY_ = 0, texUV_ = 0, fboUV_ = 0, vbo_ = 0;
    GLint locMode_ = -1, locTex_ = -1, locSrc_ = -1, locPlaneH_ = -1;
    GLint locPlaneY_ = -1;
    bool chroma420_ = false;
    bool eightBit_ = false;
    bool chroma444_ = false;
};

}  // namespace uq


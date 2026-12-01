// Blended overlays over the delivered frame — subtitles, and anything else the
// VO wants drawn on top.
//
// Why this exists: --vf=sub burns subtitles into the video frame, which needs a
// writable CPU frame, which is exactly what zero-copy does not have. The VO
// instead asks mpv for the OSD bitmaps (osd_draw with a formats array converts
// PGS and text alike to premultiplied BGRA) and hands them to this pass, which
// blends them into the panel target after the video — same buffer, same flip,
// video never leaves the GPU.
//
// The bitmap is premultiplied and top-down; the panel target is a GL FBO, so the
// destination rect is converted from a top-left origin on the way in.
#pragma once

#include <GLES3/gl3.h>

namespace uq {

class OverlayPass {
public:
    bool init();
    void shutdown();
    bool ready() const { return prog_ != 0; }

    // Drop last frame's list and recycle its textures.
    void reset();

    // Upload one bitmap and return a handle for add(). fmt bits: 1 = RGBA byte
    // order (else BGRA), 2 = the bitmap is in the video's colour space (PQ for an
    // HDR source) and needs the PQ -> SDR mapping. GL_RGBA is the internal format
    // either way; the shader swizzles.
    unsigned upload(const void *px, int w, int h, int stride, int fmt);

    // Upload a LONG-LIVED bitmap into a slot of its own. The per-frame
    // ring below restarts at slot 0 each frame, so a subtitle bitmap would
    // reallocate the card's texture and the card would vanish until the next
    // key press. Slot kMaxTex-1 is never handed out by upload().
    unsigned upload_static(const void *px, int w, int h, int stride, int fmt);
    bool update_static(int x, int y, int w, int h, const void *px, int stride);

    // Drop the long-lived texture when its owner shuts down.
    void release_static();

    // Queue a handle to be drawn at a rect in PANEL pixels, top-left origin.
    void add(unsigned tex, int fmt, int x, int y, int w, int h, float alpha = 1.0f);

    // Draw everything queued over whatever is already in the bound target.
// topDown: the target's memory row 0 is the display's TOP (a KMS scanout
// buffer). A GL FBO's y-axis then runs opposite to a top-left rect, so the quad
// is mirrored for it — the same compensation the video path makes with srcFlip.
// refWhite: the SDR reference white the tone map uses, in nits.
    void draw(int panelW, int panelH, int topDown, float refWhite);

    int count() const { return n_; }

private:
    unsigned upload_into(int slot, const void *px, int w, int h, int stride,
                         int fmt);
    struct Item {
        unsigned tex;
        int fmt, x, y, w, h;
        float alpha;
    };
    static const int kMaxTex = 8, kMaxItems = 16;
    GLuint prog_ = 0, vbo_ = 0;
    GLint locTex_ = -1, locBgra_ = -1, locHdr_ = -1, locRefW_ = -1, locAlpha_ = -1;
    GLuint tex_[kMaxTex] = {0};
    int texW_[kMaxTex] = {0}, texH_[kMaxTex] = {0}, nextTex_ = 0;
    int imageW_[kMaxTex] = {0}, imageH_[kMaxTex] = {0};
    Item items_[kMaxItems];
    int n_ = 0;
};

}  // namespace uq
// Subtitle lift: put subtitles back on the picture AFTER the NLS warp.
//
// With NLS on, the active picture is stretched to the panel and the black bars
// are discarded — so anything rendered in a bar (mpv's default subtitle
// position, and many discs) disappears, and anything left inside the picture
// is stretched with it.
//
// The trick this relies on: push the subtitles INTO the bar first (mpv's
// sub-pos does that, even for bitmap subtitles), where the background is
// guaranteed black. Extraction is then a luminance key — any subtitle colour,
// no hue whitelist — and the patch is composited after the warp, so the
// glyphs keep their shape while the picture around them gets stretched.
#pragma once

#include <GLES3/gl3.h>

namespace uq {

class SubLift {
public:
    bool init();
    void shutdown();
    bool ready() const { return prog_ != 0; }

    // srcTex   : the frame the warp read from (post-deband, source resolution)
    // bandTopV : bottom-up UV of the top of the bar band (the active rect's
    //            bottom edge) — the band is v in [0, bandTopV]
    // srcW/srcH: source pixels, for sizing the patch like the un-stretched
    //            picture would have been
    // outW/outH: panel
    // lo/hi    : luminance key thresholds (0..1)
    // margin   : distance of the patch's bottom edge from the panel's bottom,
    //            as a fraction of the panel height
    // bandAtTop: where the bar lives in the source texture — false means the
    //             texture is bottom-up (v=0 is the frame's bottom row).
    void draw(GLuint srcTex, float bandTopV, int srcW, int srcH, int outW,
              int outH, float lo, float hi, float margin, bool bandAtTop);

private:
    GLuint prog_ = 0, vbo_ = 0;
    GLint locTex_ = -1, locBand_ = -1, locLo_ = -1, locHi_ = -1;
};

}  // namespace uq
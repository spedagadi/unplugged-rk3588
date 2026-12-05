#pragma once

#include <linux/videodev2.h>

namespace uq {

inline bool capture_timing_matches(const v4l2_dv_timings &timings,
                                   int width, int height) {
    return width > 0 && height > 0 &&
           timings.type == V4L2_DV_BT_656_1120 &&
           timings.bt.width == static_cast<unsigned>(width) &&
           timings.bt.height == static_cast<unsigned>(height);
}

}  // namespace uq

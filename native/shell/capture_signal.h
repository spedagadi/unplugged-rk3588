#pragma once

#include <linux/videodev2.h>

namespace uq {

enum class CaptureSignal { Unknown, Sdr, Hdr10, Dv };

inline bool capture_transfer_reported(unsigned transfer) {
    return transfer == V4L2_XFER_FUNC_SMPTE2084 ||
           transfer == V4L2_XFER_FUNC_SRGB ||
           transfer == V4L2_XFER_FUNC_709;
}

inline CaptureSignal classify_capture_signal(unsigned colorspace,
                                              unsigned transfer,
                                              bool eightBit) {
    const bool wideGamut = colorspace == V4L2_COLORSPACE_BT2020;
    if (transfer == V4L2_XFER_FUNC_SMPTE2084) return CaptureSignal::Hdr10;
    if (wideGamut) {
        return !capture_transfer_reported(transfer) && !eightBit
                   ? CaptureSignal::Hdr10 : CaptureSignal::Dv;
    }
    if (colorspace == V4L2_COLORSPACE_SRGB ||
        colorspace == V4L2_COLORSPACE_REC709 ||
        colorspace == V4L2_COLORSPACE_SMPTE170M ||
        colorspace == V4L2_COLORSPACE_470_SYSTEM_BG ||
        colorspace == V4L2_COLORSPACE_470_SYSTEM_M ||
        colorspace == V4L2_COLORSPACE_JPEG)
        return CaptureSignal::Sdr;
    return CaptureSignal::Unknown;
}

}  // namespace uq

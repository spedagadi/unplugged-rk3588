#include "../../render/render_types.h"
#include "../capture_timing.h"
#include "../capture_signal.h"

#include <cassert>
#include <linux/videodev2.h>

#ifndef V4L2_PIX_FMT_NV15
#define V4L2_PIX_FMT_NV15 v4l2_fourcc('N', 'V', '1', '5')
#endif
#ifndef V4L2_PIX_FMT_NV20
#define V4L2_PIX_FMT_NV20 v4l2_fourcc('N', 'V', '2', '0')
#endif

int main() {
    assert(uq::classify_capture_signal(V4L2_COLORSPACE_REC709,
                                      V4L2_XFER_FUNC_DEFAULT, true) ==
           uq::CaptureSignal::Sdr);
    assert(uq::classify_capture_signal(V4L2_COLORSPACE_BT2020, 32, true) ==
           uq::CaptureSignal::Dv);
    assert(uq::classify_capture_signal(V4L2_COLORSPACE_BT2020, 32, false) ==
           uq::CaptureSignal::Hdr10);
    assert(uq::classify_capture_signal(V4L2_COLORSPACE_REC709,
                                      V4L2_XFER_FUNC_SMPTE2084, false) ==
           uq::CaptureSignal::Hdr10);
    assert(uq::classify_capture_signal(V4L2_COLORSPACE_DEFAULT, 32, true) ==
           uq::CaptureSignal::Unknown);
    uq::InputDesc input;
    assert(uq::input_desc_from_v4l2(V4L2_PIX_FMT_NV16, V4L2_COLORSPACE_REC709,
                                    V4L2_XFER_FUNC_709,
                                    V4L2_QUANTIZATION_LIM_RANGE, 3840, 2160,
                                    &input));
    assert(input.matrix == uq::Matrix::BT709);
    assert(input.transfer == uq::Transfer::BT709);
    assert(!input.hdr());
    assert(uq::input_desc_from_v4l2(V4L2_PIX_FMT_NV15, V4L2_COLORSPACE_BT2020,
                                    V4L2_XFER_FUNC_DEFAULT,
                                    V4L2_QUANTIZATION_LIM_RANGE, 3840, 2160,
                                    &input));
    assert(input.format == uq::PixelFormat::NV15_10_420);
    assert(input.matrix == uq::Matrix::BT2020_NCL);
    assert(input.transfer == uq::Transfer::PQ);
    assert(input.hdr());
    assert(uq::input_desc_from_v4l2(V4L2_PIX_FMT_NV20, V4L2_COLORSPACE_BT2020,
                                    V4L2_XFER_FUNC_SMPTE2084,
                                    V4L2_QUANTIZATION_LIM_RANGE, 3840, 2160,
                                    &input));
    assert(input.format == uq::PixelFormat::NV20_10_422);
    assert(input.hdr());

    v4l2_dv_timings timings{};
    timings.type = V4L2_DV_BT_656_1120;
    timings.bt.width = 3840;
    timings.bt.height = 2160;
    assert(uq::capture_timing_matches(timings, 3840, 2160));
    assert(!uq::capture_timing_matches(timings, 640, 480));
    assert(!uq::capture_timing_matches(timings, 3840, 1080));
    assert(!uq::capture_timing_matches(timings, 0, 2160));
    timings.type = V4L2_DV_BT_656_1120 + 1;
    assert(!uq::capture_timing_matches(timings, 3840, 2160));
}

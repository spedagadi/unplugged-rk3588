#include "render_types.h"

#include <cstdio>
#include <linux/videodev2.h>

// Vendor format (packed 10-bit 4:2:2), not in the mainline header.
#ifndef V4L2_PIX_FMT_NV20
#define V4L2_PIX_FMT_NV20 v4l2_fourcc('N', 'V', '2', '0')
#endif
#ifndef V4L2_PIX_FMT_NV15
#define V4L2_PIX_FMT_NV15 v4l2_fourcc('N', 'V', '1', '5')
#endif

namespace uq {

const char *pixel_format_name(PixelFormat f) {
    switch (f) {
        case PixelFormat::NV20_10_422: return "NV20 10-bit 4:2:2";
        case PixelFormat::NV16_8_422: return "NV16 8-bit 4:2:2";
        case PixelFormat::NV24_8_444: return "NV24 8-bit 4:4:4";
        case PixelFormat::NV12_8_420: return "NV12 8-bit 4:2:0";
        case PixelFormat::NV15_10_420: return "NV15 10-bit 4:2:0";
        default: return "unknown format";
    }
}
const char *matrix_name(Matrix m) {
    switch (m) {
        case Matrix::BT2020_NCL: return "BT.2020";
        case Matrix::BT709: return "BT.709";
        default: return "unknown matrix";
    }
}
const char *transfer_name(Transfer t) {
    switch (t) {
        case Transfer::PQ: return "PQ (ST2084)";
        case Transfer::GAMMA22: return "gamma 2.2";
        case Transfer::BT709: return "BT.709";
        default: return "unknown transfer";
    }
}
const char *range_name(Range r) {
    switch (r) {
        case Range::LIMITED: return "limited";
        case Range::FULL: return "full";
        default: return "unknown range";
    }
}

std::string InputDesc::describe() const {
    char b[192];
    snprintf(b, sizeof b, "%dx%d %s · %s · %s · %s range", width, height,
             pixel_format_name(format), matrix_name(matrix),
             transfer_name(transfer), range_name(range));
    return std::string(b);
}

bool input_desc_from_v4l2(uint32_t pixfmt, uint32_t colorspace,
                          uint32_t xfer_func, uint32_t quantization, int w,
                          int h, InputDesc *out) {
    InputDesc d;
    d.width = w;
    d.height = h;

    switch (pixfmt) {
        case V4L2_PIX_FMT_NV20: d.format = PixelFormat::NV20_10_422; break;
        case V4L2_PIX_FMT_NV16: d.format = PixelFormat::NV16_8_422; break;
        case V4L2_PIX_FMT_NV24: d.format = PixelFormat::NV24_8_444; break;
        case V4L2_PIX_FMT_NV12: d.format = PixelFormat::NV12_8_420; break;
        case V4L2_PIX_FMT_NV15: d.format = PixelFormat::NV15_10_420; break;
        default: out->format = PixelFormat::Unknown; return false;
    }

    switch (colorspace) {
        case V4L2_COLORSPACE_BT2020: d.matrix = Matrix::BT2020_NCL; break;
        case V4L2_COLORSPACE_REC709:
        case V4L2_COLORSPACE_SRGB: d.matrix = Matrix::BT709; break;
        default: d.matrix = Matrix::Unknown; break;
    }

    // The rk_hdmirx driver does not populate xfer_func (it reads 0x78, not an
    // enum), so the transfer is inferred from the colour family: BT.2020 here
    // is an HDR10 feed (PQ); BT.709 is SDR. A valid xfer_func always wins.
    switch (xfer_func) {
        case V4L2_XFER_FUNC_SMPTE2084: d.transfer = Transfer::PQ; break;
        case V4L2_XFER_FUNC_SRGB: d.transfer = Transfer::GAMMA22; break;
        case V4L2_XFER_FUNC_709: d.transfer = Transfer::BT709; break;
        default:
            d.transfer = (d.matrix == Matrix::BT2020_NCL) ? Transfer::PQ
                                                          : Transfer::BT709;
            break;
    }

    switch (quantization) {
        case V4L2_QUANTIZATION_FULL_RANGE: d.range = Range::FULL; break;
        case V4L2_QUANTIZATION_LIM_RANGE: d.range = Range::LIMITED; break;
        default: d.range = Range::LIMITED; break;
    }

    *out = d;
    return true;
}

}  // namespace uq
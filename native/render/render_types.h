// Shared renderer contract.
//
// This header is deliberately free of GL/DRM/V4L2 headers: it is what the VP
// ingest and the player backend both speak to the renderer. The renderer picks
// its decode + colour path from InputDesc; nothing downstream may assume
// NV20/PQ once this is in use.
#pragma once

#include <cstdint>
#include <string>

namespace uq {

enum class PixelFormat : uint8_t {
    NV20_10_422,   // packed 10-bit YCbCr 4:2:2 (HDR10)
    NV16_8_422,    // 8-bit YCbCr 4:2:2
    NV24_8_444,    // 8-bit YCbCr 4:4:4
    NV12_8_420,    // 8-bit YCbCr 4:2:0
    NV15_10_420,   // packed 10-bit YCbCr 4:2:0
    Unknown,
};

enum class Matrix : uint8_t { BT2020_NCL, BT709, Unknown };
enum class Transfer : uint8_t { PQ, GAMMA22, BT709, Unknown };
enum class Range : uint8_t { LIMITED, FULL, Unknown };

struct InputDesc {
    PixelFormat format = PixelFormat::Unknown;
    Matrix matrix = Matrix::Unknown;
    Transfer transfer = Transfer::Unknown;
    Range range = Range::Unknown;
    int width = 0, height = 0;

    bool hdr() const { return transfer == Transfer::PQ; }
    bool valid() const { return format != PixelFormat::Unknown && width > 0; }
    std::string describe() const;
};

const char *pixel_format_name(PixelFormat f);
const char *matrix_name(Matrix m);
const char *transfer_name(Transfer t);
const char *range_name(Range r);

// Map the raw V4L2 ids (passed as uint32_t so this header stays Linux-free)
// to the renderer contract. Returns false when the format is not one the
// renderer knows yet.
bool input_desc_from_v4l2(uint32_t pixfmt, uint32_t colorspace,
                          uint32_t xfer_func, uint32_t quantization, int w,
                          int h, InputDesc *out);

}  // namespace uq
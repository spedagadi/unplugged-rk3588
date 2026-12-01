#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace uq {

struct SignalInfo {
    int width = 0, height = 0, bitDepth = 0;
    double frameRate = 0, refreshRate = 0;
    std::string transport, container, codec, hdr, primaries, matrix, transfer;
    std::string pixelFormat, chroma, range, note;
};

inline void signal_pixel_format(SignalInfo &s, const std::string &format) {
    s.pixelFormat = format;
    s.bitDepth = 0;
    s.chroma.clear();
    if (format == "nv15" || format == "p010le" || format == "p010" ||
        format == "yuv420p10le") {
        s.bitDepth = 10; s.chroma = "4:2:0";
    } else if (format == "nv20" || format == "p210le" ||
               format == "yuv422p10le") {
        s.bitDepth = 10; s.chroma = "4:2:2";
    } else if (format == "nv12" || format == "yuv420p") {
        s.bitDepth = 8; s.chroma = "4:2:0";
    } else if (format == "nv16" || format == "yuv422p") {
        s.bitDepth = 8; s.chroma = "4:2:2";
    } else if (format == "nv24" || format == "yuv444p") {
        s.bitDepth = 8; s.chroma = "4:4:4";
    } else if (format == "yuv444p10le") {
        s.bitDepth = 10; s.chroma = "4:4:4";
    }
}

inline std::string signal_dv_name(int profile, bool el, bool residual) {
    if (profile == 5) return "DV P5";
    if (profile == 8) return "DV P8";
    if (profile == 7)
        return el ? (residual ? "DV P7 FEL" : "DV P7 MEL") : "DV P7";
    // The supported HEVC dual-layer decoder pairs P7's enhancement layer.
    if (el) return residual ? "DV P7 FEL" : "DV P7 MEL";
    return "Dolby Vision (profile unknown)";
}

inline std::string signal_output_transfer(int target, bool sdr,
                                          const std::string &source) {
    switch (target) {
        case 0: return "Gamma 2.2";
        case 1: return "Gamma 2.4";
        case 2: return "BT.1886";
        case 3: return "sRGB";
        case 4: return "Gamma 2.0";
        case 5: return sdr ? source : "Gamma 2.2";
        default: return "";
    }
}

// Inspect only registered SEI messages, not matching bytes in picture data.
inline bool hevc_hdr10plus_sei(const std::vector<uint8_t> &data) {
    auto start = [&](size_t i) -> size_t {
        if (i + 3 <= data.size() && data[i] == 0 && data[i + 1] == 0) {
            if (data[i + 2] == 1) return 3;
            if (i + 4 <= data.size() && data[i + 2] == 0 &&
                data[i + 3] == 1) return 4;
        }
        return 0;
    };
    for (size_t i = 0; i < data.size();) {
        const size_t prefix = start(i);
        if (!prefix) { ++i; continue; }
        const size_t begin = i + prefix;
        size_t end = begin;
        while (end < data.size() && !start(end)) ++end;
        i = end;
        if (end - begin < 2) continue;
        const unsigned type = (data[begin] >> 1) & 63;
        if (type != 39 && type != 40) continue;
        std::vector<uint8_t> rbsp;
        for (size_t j = begin + 2; j < end; ++j) {
            if (j >= begin + 4 && data[j] == 3 && data[j - 1] == 0 &&
                data[j - 2] == 0 && j + 1 < end && data[j + 1] <= 3)
                continue;
            rbsp.push_back(data[j]);
        }
        for (size_t p = 0; p + 1 < rbsp.size();) {
            size_t payloadType = 0, length = 0;
            while (p < rbsp.size() && rbsp[p] == 255) {
                payloadType += 255; ++p;
            }
            if (p == rbsp.size()) break;
            payloadType += rbsp[p++];
            while (p < rbsp.size() && rbsp[p] == 255) {
                length += 255; ++p;
            }
            if (p == rbsp.size()) break;
            length += rbsp[p++];
            if (length > rbsp.size() - p) break;
            if (payloadType == 4 && length >= 8 && rbsp[p] == 0xb5 &&
                rbsp[p + 1] == 0 && rbsp[p + 2] == 0x3c &&
                rbsp[p + 3] == 0 && rbsp[p + 4] == 1 &&
                rbsp[p + 5] == 4)
                return true;
            p += length;
        }
    }
    return false;
}

} // namespace uq

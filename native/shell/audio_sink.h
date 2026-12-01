#pragma once

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>

namespace uq {

struct SinkAudioCaps {
    unsigned formats = 0;
    unsigned pcmChannels = 2;
    bool valid = false;
};

inline SinkAudioCaps parse_sink_audio(const unsigned char *edid, size_t size) {
    static const unsigned char header[] = {0, 255, 255, 255, 255, 255, 255, 0};
    SinkAudioCaps caps;
    if (!edid || size < 128 || std::memcmp(edid, header, sizeof header))
        return caps;
    const size_t blocks = 1u + edid[126];
    if (size / 128 < blocks) return caps;
    for (size_t block = 0; block < blocks; ++block) {
        unsigned sum = 0;
        for (size_t i = 0; i < 128; ++i) sum += edid[block * 128 + i];
        if (sum & 255) return caps;
    }

    for (size_t block = 1; block < blocks; ++block) {
        const unsigned char *b = edid + block * 128;
        if (b[0] != 0x02) continue;
        const size_t end = b[2] ? b[2] : 4;
        if (end < 4 || end > 127) return {};
        for (size_t i = 4; i < end;) {
            const unsigned tag = b[i] >> 5, len = b[i] & 31;
            if (i + 1 + len > end) return {};
            if (tag == 1) {
                if (len % 3) return {};
                for (size_t j = i + 1; j < i + 1 + len; j += 3) {
                    const unsigned fmt = (b[j] >> 3) & 15;
                    if (fmt == 1 && (b[j + 1] & 127) && (b[j + 2] & 7))
                        caps.pcmChannels =
                            std::max(caps.pcmChannels, 1u + (b[j] & 7));
                    if (fmt == 2 || fmt == 7 || fmt == 10 ||
                        fmt == 11 || fmt == 12)
                        caps.formats |= 1u << fmt;
                }
            }
            i += 1 + len;
        }
    }
    caps.valid = true;
    return caps;
}

inline std::string sink_pcm_layouts(unsigned channels,
                                    const char *overrideChannels = nullptr) {
    if (overrideChannels && *overrideChannels) return overrideChannels;
    struct Layout { unsigned channels; const char *name; };
    static const Layout layouts[] = {
        {8, "7.1"}, {8, "7.1(wide)"}, {8, "7.1(wide-side)"},
        {7, "7.0"}, {7, "7.0(front)"}, {7, "6.1"}, {7, "6.1(back)"},
        {6, "5.1"}, {6, "5.1(side)"}, {6, "6.0"}, {6, "hexagonal"},
        {5, "5.0"}, {5, "5.0(side)"}, {5, "4.1"},
        {4, "quad"}, {4, "quad(side)"}, {4, "4.0"}, {4, "3.1"},
        {3, "3.0"}, {3, "2.1"}, {2, "stereo"}
    };
    std::string result;
    for (const auto &layout : layouts) {
        if (layout.channels > std::max(2u, channels)) continue;
        if (!result.empty()) result += ',';
        result += layout.name;
    }
    return result;
}

} // namespace uq

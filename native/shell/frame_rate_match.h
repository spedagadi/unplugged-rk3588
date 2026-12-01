#pragma once

#include <cmath>
#include <vector>

namespace uq {

struct DisplayRate {
    int width;
    int height;
    double hz;
    bool progressive;
};

inline double matching_display_rate(const std::vector<DisplayRate> &modes,
                                    int width, int height, double sourceHz) {
    if (!std::isfinite(sourceHz) || sourceHz <= 1.0) return 0.0;
    double best = 0.0;
    double error = 0.005;
    for (const DisplayRate &mode : modes) {
        if (!mode.progressive || mode.width != width || mode.height != height ||
            !std::isfinite(mode.hz)) continue;
        const double difference = std::fabs(mode.hz - sourceHz);
        if (difference < error) {
            error = difference;
            best = mode.hz;
        }
    }
    return best;
}

}  // namespace uq

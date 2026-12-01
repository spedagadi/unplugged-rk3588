#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace uq {

class CaptureDropEstimate {
public:
    void reset() {
        firstUs_ = lastUs_ = intervals_ = 0;
        rate_ = 0;
        drops_ = -1;
    }

    bool observe(std::int64_t timestampUs, double sourceFps) {
        if (timestampUs <= 0 || !std::isfinite(sourceFps) || sourceFps <= 0 ||
            (lastUs_ > 0 && timestampUs <= lastUs_)) {
            reset();
            return false;
        }
        if (sourceFps != rate_) reset();
        rate_ = sourceFps;
        if (!firstUs_) {
            firstUs_ = timestampUs;
            drops_ = 0;
        } else {
            ++intervals_;
            // Use capture-completion timestamps, not dequeue times: queued
            // buffers can be consumed in bursts without dropping any input.
            const auto expected = std::llround(
                double(timestampUs - firstUs_) * sourceFps / 1000000.0);
            drops_ = std::max(0LL, expected - intervals_);
        }
        lastUs_ = timestampUs;
        return true;
    }

    long long drops() const { return drops_; }

private:
    std::int64_t firstUs_ = 0, lastUs_ = 0;
    long long intervals_ = 0, drops_ = -1;
    double rate_ = 0;
};

}  // namespace uq

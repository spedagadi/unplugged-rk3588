#pragma once

#include <cstdint>

namespace uq {

class DisplayCadence {
public:
    void reset() { *this = DisplayCadence(); }

    bool observe(std::uint32_t sequence) {
        if (valid_) {
            const std::uint32_t delta = sequence - last_;
            if (delta == 0 || delta >= 0x80000000u) return false;
            repeats_ += delta - 1;
        }
        last_ = sequence;
        valid_ = true;
        ++frames_;
        return true;
    }

    std::uint64_t frames() const { return frames_; }
    std::uint64_t repeats() const { return repeats_; }

private:
    bool valid_ = false;
    std::uint32_t last_ = 0;
    std::uint64_t frames_ = 0, repeats_ = 0;
};

} // namespace uq

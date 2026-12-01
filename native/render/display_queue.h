#pragma once

#include <array>
#include <deque>

namespace uq {

// Ownership changes only under the presenter's queue mutex. A completed flip,
// not the render thread, releases the previously scanned buffer.
class DisplayQueue {
public:
    static constexpr int capacity = 8;

    void reset(int count, int prefill) {
        count_ = count;
        prefill_ = prefill;
        started_ = false;
        pending_ = scanning_ = -1;
        state_.fill(Free);
        ready_.clear();
    }

    bool hasFree() const {
        for (int i = 0; i < count_; ++i)
            if (state_[i] == Free) return true;
        return false;
    }

    int acquire() {
        for (int i = 0; i < count_; ++i) {
            if (state_[i] == Free) {
                state_[i] = Drawing;
                return i;
            }
        }
        return -1;
    }

    bool publish(int index) {
        if (index < 0 || index >= count_ || state_[index] != Drawing)
            return false;
        state_[index] = Ready;
        ready_.push_back(index);
        return true;
    }

    bool canPresent() const {
        return pending_ < 0 && !ready_.empty() &&
               (started_ || (int)ready_.size() >= prefill_);
    }

    int next() {
        if (!canPresent()) return -1;
        started_ = true;
        pending_ = ready_.front();
        ready_.pop_front();
        state_[pending_] = Pending;
        return pending_;
    }

    bool complete(int index) {
        if (index < 0 || index != pending_) return false;
        if (scanning_ >= 0) state_[scanning_] = Free;
        scanning_ = index;
        state_[index] = Scanning;
        pending_ = -1;
        return true;
    }

private:
    enum State { Free, Drawing, Ready, Pending, Scanning };
    std::array<State, capacity> state_{};
    std::deque<int> ready_;
    int count_ = 0, prefill_ = 0, pending_ = -1, scanning_ = -1;
    bool started_ = false;
};

}  // namespace uq

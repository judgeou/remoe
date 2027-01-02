#pragma once

#include <chrono>

namespace remoe {

// A failed DD acquire already drops the invalid duplication or scaler. Reuse
// the device and encoder on the next paced tick before a full output rebuild.
// Limit probes even when an unstable monitor alternates good and bad frames.
class CaptureFastRetry {
public:
    using Clock = std::chrono::steady_clock;

    bool try_next_frame(Clock::time_point now, bool unchanged_geometry,
                        bool rebuilding, bool retryable) noexcept {
        if (!unchanged_geometry || rebuilding || !retryable) return false;
        if (now >= refill_) {
            remaining_ = 2;
            refill_ = now + std::chrono::milliseconds(1500);
        }
        if (remaining_ == 0) return false;
        --remaining_;
        return true;
    }

private:
    unsigned remaining_ = 0;
    Clock::time_point refill_ = Clock::time_point::min();
};

} // namespace remoe

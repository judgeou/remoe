#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>

namespace remoe {

// Per paired-v12 stream. CCLK already echoes the sequence and client timestamp.
// An ordinary clock client increments its sequence; it cannot opt in by sending
// a single matching number. Only the new mobile client echoes the ARM tag after
// seeing a successful HELLO reply. These are not new message types or flags.
class PairedLinkLiveness {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::uint32_t hello = 0x524D4801u;
    static constexpr std::uint32_t arm = 0x524D48F1u;

    // Called after the existing CCLK request validator, never for a v11 peer.
    void clock_request(std::uint32_t sequence, std::uint64_t stamp, Clock::time_point now) {
        if (sequence != hello && sequence != arm) return;
        std::lock_guard lock(mutex_);
        if (armed_) {
            // A stable 500 ms stream opts in without changing the CCLK wire format.
            // Check both clocks: a burst of delayed packets is not a healthy cadence.
            const auto gap = now - probe_time_;
            const auto delta = stamp - probe_stamp_;
            if (sequence == arm && stamp > probe_stamp_ && delta >= 350000 && delta <= 750000 &&
                gap >= std::chrono::milliseconds(300) && gap <= std::chrono::milliseconds(800)) {
                if (steady_ < 5) ++steady_;
            } else {
                steady_ = 0;
            }
            probe_time_ = now;
            probe_stamp_ = stamp;
            return;
        }
        if (sequence == hello) {
            pending_ = true;
            hello_time_ = now;
            hello_stamp_ = stamp;
        } else if (pending_) {
            pending_ = false;
            if (stamp <= hello_stamp_ || now - hello_time_ > std::chrono::seconds(4)) return;
            armed_ = true;
            probe_stamp_ = stamp;
            probe_time_ = now;
            last_ = now;
        }
    }

    // Only received control/file data and receiver feedback count, never local sends.
    void received(Clock::time_point now) {
        std::lock_guard lock(mutex_);
        if (!armed_) return;
        if (now > last_) last_ = now;
        checking_ = false;
    }

    // Confirm silence on another capture tick. A long host scheduling pause or
    // sleep/resume must not cause an immediate disconnect on the first tick back.
    bool expired(Clock::time_point now) {
        std::lock_guard lock(mutex_);
        if (!armed_) return false;
        // If control probes stalled while other traffic continued, use the normal grace.
        const bool fast = steady_ == 5 && last_ - probe_time_ <= std::chrono::seconds(1);
        const auto grace = std::chrono::milliseconds(fast ? 3500 : 6000);
        if (now - last_ < grace) return false;
        if (!checking_ || now - check_start_ > std::chrono::seconds(3)) {
            checking_ = true;
            check_start_ = now;
            return false;
        }
        return now - check_start_ >= std::chrono::milliseconds(500);
    }

private:
    std::mutex mutex_;
    Clock::time_point last_{}, hello_time_{}, check_start_{};
    std::uint64_t hello_stamp_ = 0;
    Clock::time_point probe_time_{};
    std::uint64_t probe_stamp_ = 0;
    unsigned steady_ = 0;
    bool pending_ = false;
    bool armed_ = false;
    bool checking_ = false;
};

} // namespace remoe

#pragma once

#include "paired_wire.h"
#include <chrono>
#include <mutex>
#include <optional>

namespace remoe::paired_hdr10 {

// Keep SDR playable under persistent packet loss. A successful run or a new monitor
// restores the retry budget. Never retry at the frame rate. Capture thread only.
class Recovery {
    using Clock = std::chrono::steady_clock;
    Clock::time_point due_{}, last_{};
    unsigned attempts_ = 0;
public:
    void reset() { *this = {}; }
    void schedule(Clock::time_point now) {
        if (now - last_ >= std::chrono::seconds(30)) attempts_ = 0;
        last_ = now;
        if (attempts_ < 2) due_ = now + std::chrono::seconds(++attempts_);
    }
    bool take(Clock::time_point now) {
        if (due_ == Clock::time_point{} || now < due_) return false;
        due_ = {};
        return true;
    }
};

// Only the capture thread re-arms offers after a display switch.
// Ordered control callbacks may answer or revoke their own round only.
class Upgrade {
public:
    void replace_display() {
        std::lock_guard lock(mutex_);
        state_ = State::Idle;
        selected_ = 0;
        retry_ = false;
    }

    bool offer(paired_wire::HdrMessage message) {
        std::lock_guard lock(mutex_);
        if (state_ != State::Idle || !message.codecs) return false;
        offer_ = message;
        state_ = State::Offered;
        return true;
    }

    void reply(const paired_wire::HdrMessage& message) {
        std::lock_guard lock(mutex_);
        if (state_ != State::Offered && state_ != State::Selected) return;
        if (paired_wire::hdr_round(message.codecs) != paired_wire::hdr_round(offer_.codecs)) return;
        const auto codec = message.codecs & paired_wire::kHdrMask;
        if (codec == paired_wire::kHdrPause && paired_wire::hdr_round(message.codecs)) {
            state_ = State::Stopped;
            retry_ = true;
            return;
        }
        if (state_ != State::Offered || message.width != offer_.width || message.height != offer_.height ||
            (codec != protocol::kCodecBitAv1 && codec != protocol::kCodecBitH265) ||
            !(codec & offer_.codecs)) {
            state_ = State::Stopped;
            return;
        }
        selected_ = codec;
        state_ = State::Selected;
    }

    // Zero means waiting for the client. A revoked or stale offer requires a
    // stop notification even if the encoder has not yet been constructed.
    std::optional<std::uint32_t> selection(std::uint32_t width, std::uint32_t height) {
        std::lock_guard lock(mutex_);
        if (state_ == State::Stopped || width != offer_.width || height != offer_.height) return std::nullopt;
        return selected_;
    }

    bool retry_requested() {
        std::lock_guard lock(mutex_);
        return retry_;
    }

private:
    enum class State { Idle, Offered, Selected, Stopped };
    std::mutex mutex_;
    bool retry_ = false;
    State state_ = State::Idle;
    paired_wire::HdrMessage offer_;
    std::uint32_t selected_ = 0;
};

} // namespace remoe::paired_hdr10

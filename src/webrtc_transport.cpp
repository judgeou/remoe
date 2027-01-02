#include "webrtc_transport.h"
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER && REMOE_ENABLE_SYSTEM_AUDIO
#include "paired_audio_receive.h"
#endif
#include "opus_bitrate.h"
#include "paired_wire.h"
#include "weak_video.h"

#include <rtc/rtc.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <exception>
#include <limits>
#include <mutex>
#include <queue>
#include <random>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#ifndef REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
#define REMOE_ENABLE_NATIVE_VIDEO_RECEIVER 0
#endif

#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
#include "av1_rtp_receiver.h"
#endif

#ifdef _WIN32
#include <Windows.h>
#include <mmsystem.h>
#endif

namespace remoe {
namespace {

WebRtcTransport::State to_public_state(rtc::PeerConnection::State state) noexcept {
    switch (state) {
    case rtc::PeerConnection::State::New: return WebRtcTransport::State::New;
    case rtc::PeerConnection::State::Connecting: return WebRtcTransport::State::Connecting;
    case rtc::PeerConnection::State::Connected: return WebRtcTransport::State::Connected;
    case rtc::PeerConnection::State::Disconnected: return WebRtcTransport::State::Disconnected;
    case rtc::PeerConnection::State::Failed: return WebRtcTransport::State::Failed;
    case rtc::PeerConnection::State::Closed: return WebRtcTransport::State::Closed;
    }
    return WebRtcTransport::State::Failed;
}

WebRtcTransport::IceState to_public_ice_state(rtc::PeerConnection::IceState state) noexcept {
    switch (state) {
    case rtc::PeerConnection::IceState::New: return WebRtcTransport::IceState::New;
    case rtc::PeerConnection::IceState::Checking: return WebRtcTransport::IceState::Checking;
    case rtc::PeerConnection::IceState::Connected: return WebRtcTransport::IceState::Connected;
    case rtc::PeerConnection::IceState::Completed: return WebRtcTransport::IceState::Completed;
    case rtc::PeerConnection::IceState::Failed: return WebRtcTransport::IceState::Failed;
    case rtc::PeerConnection::IceState::Disconnected: return WebRtcTransport::IceState::Disconnected;
    case rtc::PeerConnection::IceState::Closed: return WebRtcTransport::IceState::Closed;
    }
    return WebRtcTransport::IceState::Failed;
}

WebRtcTransport::GatheringState to_public_gathering_state(
    rtc::PeerConnection::GatheringState state) noexcept {
    switch (state) {
    case rtc::PeerConnection::GatheringState::New: return WebRtcTransport::GatheringState::New;
    case rtc::PeerConnection::GatheringState::InProgress:
        return WebRtcTransport::GatheringState::InProgress;
    case rtc::PeerConnection::GatheringState::Complete:
        return WebRtcTransport::GatheringState::Complete;
    }
    return WebRtcTransport::GatheringState::New;
}

WebRtcTransport::IceCandidate to_public_candidate(const rtc::Candidate& candidate) {
    return {std::string(candidate), candidate.mid()};
}

std::string upper_ascii(std::string value) {
    for (char& character : value) {
        character = static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
    }
    return value;
}

std::optional<std::uint8_t> find_payload_type(
    const rtc::Description::Media& media, WebRtcTransport::VideoCodec codec) {
    // ★ Unqualified `codec_name` deliberately resolves to `remoe::codec_name` from video_encoder.h.
    // The transport used to carry its own copy, which is exactly how the two codec notions drifted
    // apart; there is now one enum and one spelling of each name.
    const std::string expected(codec_name(codec));
    for (const int payload_type : media.payloadTypes()) {
        const auto* map = media.rtpMap(payload_type);
        if (map && upper_ascii(map->format) == expected && payload_type >= 0 &&
            payload_type <= (std::numeric_limits<std::uint8_t>::max)()) {
            return static_cast<std::uint8_t>(payload_type);
        }
    }
    return std::nullopt;
}

/**
 * ★ The codec a session will use: the peer's offer decides, our preference order breaks ties.
 *
 * `offer` is the peer's description, so every codec listed in it is one the peer said it can decode
 * — that is what an SDP offer means. `preference` is what *this* build can encode, in order (built
 * from the encoder probe). Intersecting the two means the choice is simultaneously decodable over
 * there and producible here, and no compile-time constant gets to overrule either side.
 *
 * Returns nullopt only when the sets do not overlap. That is a real negotiation failure, and it is
 * reported as one rather than papered over with a codec nobody agreed on.
 */
std::optional<WebRtcTransport::VideoCodec> pick_video_codec(
    const std::vector<WebRtcTransport::VideoCodec>& preference,
    const rtc::Description::Media& offer) {
    for (const auto codec : preference) {
        if (find_payload_type(offer, codec)) return codec;
    }
    return std::nullopt;
}

/** The peer's offered codec names — so a failure can say what was actually on the table. */
std::string offered_codec_summary(const rtc::Description::Media& offer) {
    std::string summary;
    for (const int payload_type : offer.payloadTypes()) {
        const auto* map = offer.rtpMap(payload_type);
        if (!map) continue;
        if (!summary.empty()) summary += '|';
        summary += map->format;
    }
    return summary.empty() ? std::string("(none)") : summary;
}

/** The other half of the failure message: what this build could have produced. */
std::string codec_list_summary(const std::vector<WebRtcTransport::VideoCodec>& codecs) {
    if (codecs.empty()) return "(none)";
    std::string summary;
    for (const auto codec : codecs) {
        if (!summary.empty()) summary += '|';
        summary += codec_name(codec);
    }
    return summary;
}

std::uint32_t random_ssrc() {
    std::random_device random;
    std::uint32_t value = 0;
    while (value == 0) {
        value = (static_cast<std::uint32_t>(random()) << 16) ^
                static_cast<std::uint32_t>(random());
    }
    return value;
}

#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
bool h264_is_key_frame(std::span<const std::uint8_t> frame) noexcept {
    for (std::size_t index = 0; index + 4 < frame.size(); ++index) {
        std::size_t header = std::string_view::npos;
        if (frame[index] == 0 && frame[index + 1] == 0 && frame[index + 2] == 1) {
            header = index + 3;
        } else if (index + 4 < frame.size() && frame[index] == 0 &&
                   frame[index + 1] == 0 && frame[index + 2] == 0 &&
                   frame[index + 3] == 1) {
            header = index + 4;
        }
        if (header != std::string_view::npos && header < frame.size() &&
            (frame[header] & 0x1fu) == 5) return true;
    }
    return false;
}

bool av1_has_sequence_header(std::span<const std::uint8_t> frame) noexcept {
    std::size_t offset = 0;
    while (offset < frame.size()) {
        const std::uint8_t header = frame[offset++];
        if ((header & 0x81u) != 0) return false;
        const std::uint8_t type = (header >> 3) & 0x0fu;
        if ((header & 0x04u) != 0 && offset++ >= frame.size()) return false;
        if ((header & 0x02u) == 0) return false;
        std::size_t payload_size = 0;
        unsigned shift = 0;
        bool complete = false;
        for (unsigned index = 0; index < 8 && offset < frame.size(); ++index) {
            const std::uint8_t current = frame[offset++];
            if (shift < sizeof(std::size_t) * 8) {
                payload_size |= static_cast<std::size_t>(current & 0x7fu) << shift;
            }
            if ((current & 0x80u) == 0) {
                complete = true;
                break;
            }
            shift += 7;
        }
        if (!complete || payload_size > frame.size() - offset) return false;
        if (type == 1) return true;
        offset += payload_size;
    }
    return false;
}

bool encoded_key_frame(WebRtcTransport::VideoCodec codec,
                       std::span<const std::uint8_t> frame) noexcept {
    switch (codec) {
    case WebRtcTransport::VideoCodec::H264: return h264_is_key_frame(frame);
    case WebRtcTransport::VideoCodec::Av1: return av1_has_sequence_header(frame);
    // ★ H.265 cannot arrive here: the only receiver in this build is the native Windows client,
    // which refuses anything but AV1 (client_main.cpp). Spelled out as a case anyway, so adding a
    // real H.265 receiver is a compile-time prompt rather than silently applying the AV1 test to
    // HEVC bytes.
    case WebRtcTransport::VideoCodec::H265: return false;
    }
    return false;
}

// libdatachannel 0.24 has an AV1 RTP packetizer but no matching depacketizer.
// This implements the AOMedia AV1 RTP Payload Format v1.0 aggregation/fragment
// reassembly and restores the
// OBU size fields expected by the existing oneVPL decoder.
class Av1RtpDepacketizer final : public rtc::VideoRtpDepacketizer {
public:
    Av1RtpDepacketizer(std::function<void()> request_keyframe,
                       std::function<void(std::string)> diagnostic,
                       std::function<std::chrono::steady_clock::time_point()> now)
        : request_keyframe_(std::move(request_keyframe)),
          diagnostic_(std::move(diagnostic)), now_(std::move(now)) {}

private:
    struct BufferedFrame {
        message_buffer packets;
        std::optional<std::uint16_t> first_sequence;
        std::optional<std::uint16_t> last_sequence;
        std::chrono::steady_clock::time_point first_seen;
        std::chrono::steady_clock::time_point last_nack{};
        unsigned nack_rounds = 0;
        std::uint32_t ssrc = 0;
        bool key_frame = false;
        bool invalid_key_frame = false;
    };

    static constexpr std::size_t kMaxBufferedFrames = 12;
    static constexpr auto kMaxReorderDelay = std::chrono::milliseconds(300);
    static constexpr auto kNackInterval = std::chrono::milliseconds(30);
    static constexpr unsigned kMaxNackRounds = 4;
    static constexpr std::size_t kMaxRetransmitsPerRound = 64;
    static constexpr auto kPliInterval = std::chrono::milliseconds(500);
    static constexpr auto kLossDiagnosticInterval = std::chrono::seconds(1);
    static constexpr auto kMaxRetiredAge = std::chrono::seconds(10);
    static constexpr std::size_t kMaxNackSequenceSpan = 8192;

    static bool read_leb128(std::span<const rtc::byte> bytes, std::size_t& offset,
                            std::size_t& value) {
        value = 0;
        for (unsigned index = 0; index < 8 && offset < bytes.size(); ++index) {
            const auto current = std::to_integer<std::uint8_t>(bytes[offset++]);
            if (index >= sizeof(std::size_t) && (current & 0x7fu) != 0) return false;
            if (index * 7 < sizeof(std::size_t) * 8) {
                value |= static_cast<std::size_t>(current & 0x7fu) << (index * 7);
            }
            if ((current & 0x80u) == 0) return true;
        }
        return false;
    }

    static void append_leb128(rtc::binary& output, std::size_t value) {
        do {
            std::uint8_t current = static_cast<std::uint8_t>(value & 0x7fu);
            value >>= 7;
            if (value != 0) current |= 0x80u;
            output.push_back(static_cast<rtc::byte>(current));
        } while (value != 0);
    }

    static bool append_obu_with_size(rtc::binary& frame, const rtc::binary& obu) {
        if (obu.empty()) return false;
        const auto header = std::to_integer<std::uint8_t>(obu.front());
        const std::size_t header_size = (header & 0x04u) != 0 ? 2 : 1;
        if (obu.size() < header_size) return false;
        frame.push_back(static_cast<rtc::byte>(header | 0x02u));
        if (header_size == 2) frame.push_back(obu[1]);
        append_leb128(frame, obu.size() - header_size);
        frame.insert(frame.end(), obu.begin() + static_cast<std::ptrdiff_t>(header_size),
                     obu.end());
        return true;
    }

    static bool packet_payload(const rtc::message_ptr& packet,
                               const rtc::RtpHeader*& rtp,
                               std::span<const rtc::byte>& payload) {
        if (!packet || packet->size() < sizeof(rtc::RtpHeader)) return false;
        rtp = reinterpret_cast<const rtc::RtpHeader*>(packet->data());
        const auto base_header_size = rtp->getSize();
        if (rtp->version() != 2 || base_header_size > packet->size() ||
            (rtp->extension() && packet->size() - base_header_size < sizeof(rtc::RtpExtensionHeader))) {
            return false;
        }
        const auto header_size = base_header_size + rtp->getExtensionHeaderSize();
        const std::size_t padding_size = rtp->padding()
            ? std::to_integer<std::uint8_t>(packet->back()) : 0;
        if (packet->size() <= header_size + padding_size) return false;
        payload = std::span<const rtc::byte>(
            packet->data() + header_size,
            packet->size() - header_size - padding_size);
        return !payload.empty();
    }

    static bool complete(const BufferedFrame& frame) {
        if (!frame.first_sequence || !frame.last_sequence) return false;
        const std::size_t expected =
            static_cast<std::uint16_t>(*frame.last_sequence - *frame.first_sequence) + 1u;
        if (frame.packets.size() != expected) return false;
        std::uint16_t sequence = *frame.first_sequence;
        for (const auto& packet : frame.packets) {
            const auto* rtp = reinterpret_cast<const rtc::RtpHeader*>(packet->data());
            if (rtp->seqNumber() != sequence++) return false;
        }
        return true;
    }

    void request_recovery() {
        waiting_for_key_frame_ = true;
        const auto now = now_();
        if (last_pli_ != std::chrono::steady_clock::time_point{} &&
            now - last_pli_ < kPliInterval) return;
        last_pli_ = now;
        diagnose("AV1 recovery requested: sending RTCP PLI");
        if (request_keyframe_) request_keyframe_();
    }

    void diagnose(std::string message) const noexcept {
        if (!diagnostic_) return;
        try {
            diagnostic_(std::move(message));
        } catch (...) {
        }
    }

    void diagnose_packet_loss(std::string message) {
        const auto now = now_();
        if (last_loss_diagnostic_ != std::chrono::steady_clock::time_point{} &&
            now - last_loss_diagnostic_ < kLossDiagnosticInterval) {
            ++suppressed_loss_diagnostics_;
            return;
        }
        if (suppressed_loss_diagnostics_ != 0) {
            message += "; suppressed_events=" +
                std::to_string(suppressed_loss_diagnostics_);
            suppressed_loss_diagnostics_ = 0;
        }
        last_loss_diagnostic_ = now;
        diagnose(std::move(message));
    }

    void retire_front(bool lost) {
        if (frame_order_.empty()) return;
        const std::uint32_t timestamp = frame_order_.front();
        frame_order_.pop_front();
        if (const auto found = frames_.find(timestamp); found != frames_.end()) {
            if (lost) {
                const auto age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    now_() - found->second.first_seen).count();
                diagnose_packet_loss("Dropping incomplete AV1 RTP frame: timestamp=" +
                    std::to_string(timestamp) + ", packets=" +
                    std::to_string(found->second.packets.size()) + ", age_ms=" +
                    std::to_string(age_ms) + ", first=" +
                    (found->second.first_sequence
                        ? std::to_string(*found->second.first_sequence) : "unknown") +
                    ", last=" + (found->second.last_sequence
                        ? std::to_string(*found->second.last_sequence) : "unknown"));
            }
            if (found->second.last_sequence) {
                next_frame_sequence_ = static_cast<std::uint16_t>(
                    *found->second.last_sequence + 1u);
            } else {
                next_frame_sequence_.reset();
            }
            frames_.erase(found);
        }
        last_retired_timestamp_ = timestamp;
        last_retired_at_ = now_();
        if (lost) request_recovery();
    }

    void send_missing_nacks(BufferedFrame& frame,
                            const rtc::message_callback& send) {
        if (!send || !frame.first_sequence || frame.nack_rounds >= kMaxNackRounds) return;
        auto end = frame.last_sequence;
        // A later timestamp bounds the missing tail, but only a real RTP
        // marker permits the temporal unit to be emitted.
        if (!end && frame_order_.size() > 1) {
            const auto& next = frames_.at(frame_order_[1]);
            if (next.ssrc == frame.ssrc) {
                const auto* header = reinterpret_cast<const rtc::RtpHeader*>(
                    (*next.packets.begin())->data());
                end = static_cast<std::uint16_t>(header->seqNumber() - 1u);
            }
        }
        if (!end) return;
        const auto now = now_();
        if (frame.last_nack != std::chrono::steady_clock::time_point{} &&
            now - frame.last_nack < kNackInterval * frame.nack_rounds) return;

        std::unordered_set<std::uint16_t> received;
        received.reserve(frame.packets.size());
        for (const auto& packet : frame.packets) {
            const auto* rtp = reinterpret_cast<const rtc::RtpHeader*>(packet->data());
            received.insert(rtp->seqNumber());
        }
        std::uint16_t sequence = *frame.first_sequence;
        const std::size_t expected =
            static_cast<std::uint16_t>(*end - sequence) + 1u;
        if (expected > kMaxNackSequenceSpan) {
            diagnose_packet_loss("Ignoring implausible AV1 RTP sequence span: packets=" +
                std::to_string(frame.packets.size()) + ", span=" +
                std::to_string(expected));
            request_recovery();
            return;
        }
        // RFC 4585: each PID describes a missing packet and BLP covers the
        // next 16. Bound the number of packets the sender may retransmit.
        struct Gap { std::uint16_t pid, mask; };
        std::vector<Gap> gaps;
        std::size_t missing = 0;
        for (std::size_t index = 0; index < expected && missing < kMaxRetransmitsPerRound;
             ++index, ++sequence) {
            if (received.contains(sequence)) continue;
            ++missing;
            const auto distance = gaps.empty() ? 0u :
                static_cast<std::uint16_t>(sequence - gaps.back().pid);
            if (!distance || distance > 16) gaps.push_back({sequence, 0});
            else gaps.back().mask |= static_cast<std::uint16_t>(1u << (distance - 1));
        }
        if (gaps.empty()) return;
        ++frame.nack_rounds;
        frame.last_nack = now;
        diagnose_packet_loss("AV1 RTP gap: timestamp=" + std::to_string(
            reinterpret_cast<const rtc::RtpHeader*>((*frame.packets.begin())->data())->timestamp()) +
            ", received=" + std::to_string(frame.packets.size()) +
            ", requested=" + std::to_string(missing) + ", sending NACK");

        const auto count = static_cast<unsigned int>(gaps.size());
        auto message = rtc::make_message(rtc::RtcpNack::Size(count), rtc::Message::Control);
        auto* nack = reinterpret_cast<rtc::RtcpNack*>(message->data());
        nack->preparePacket(frame.ssrc, count);
        for (unsigned int index = 0; index < count; ++index) {
            nack->parts[index].setPid(gaps[index].pid);
            nack->parts[index].setBlp(gaps[index].mask);
        }
        send(std::move(message));
    }

    rtc::message_ptr assemble(BufferedFrame& frame) {
        if (frame.invalid_key_frame) return nullptr;
        auto message = reassemble(frame.packets);
        // Do not discard repairable history merely because N was set. The
        // complete temporal unit must parse and contain a sequence header.
        if (frame.key_frame && (!message || !av1_has_sequence_header({
                reinterpret_cast<const std::uint8_t*>(message->data()), message->size()}))) {
            frame.invalid_key_frame = true;
            return nullptr;
        }
        return message;
    }

    void emit_frame(rtc::message_vector& output, rtc::message_ptr message,
                    const BufferedFrame& frame) {
        if (frame.key_frame) {
            std::size_t packet_bytes = 0;
            for (const auto& packet : frame.packets) packet_bytes += packet->size();
            diagnose("Complete AV1 key frame: packets=" +
                std::to_string(frame.packets.size()) + ", rtp_bytes=" +
                std::to_string(packet_bytes) + ", suppressed_delta_frames=" +
                std::to_string(suppressed_frames_));
            suppressed_frames_ = 0;
            waiting_for_key_frame_ = false;
        }
        output.push_back(std::move(message));
        retire_front(false);
    }

    bool recover_from_queued_key_frame(rtc::message_vector& output) {
        for (std::size_t index = 1; index < frame_order_.size(); ++index) {
            const auto timestamp = frame_order_[index];
            auto& candidate = frames_.at(timestamp);
            if (!candidate.key_frame || !complete(candidate)) continue;
            auto message = assemble(candidate);
            if (!message) continue;
            while (frame_order_.front() != timestamp) retire_front(false);
            emit_frame(output, std::move(message), candidate);
            return true;
        }
        return false;
    }

    void drain_ready(rtc::message_vector& output,
                     const rtc::message_callback& send) {
        const auto now = now_();
        while (!frame_order_.empty()) {
            auto found = frames_.find(frame_order_.front());
            if (found == frames_.end()) {
                frame_order_.pop_front();
                continue;
            }
            BufferedFrame& frame = found->second;
            // Only the queue head can inherit the last retired marker. A
            // successor queued during repair gets its own boundary later.
            if (!frame.key_frame && next_frame_sequence_) frame.first_sequence = next_frame_sequence_;
            if (!complete(frame)) {
                if (recover_from_queued_key_frame(output)) continue;
                if (frames_.size() <= kMaxBufferedFrames &&
                    now - frame.first_seen <= kMaxReorderDelay) {
                    send_missing_nacks(frame, send);
                    break;
                }
                retire_front(true);
                continue;
            }

            if (waiting_for_key_frame_ && !frame.key_frame) {
                ++suppressed_frames_;
                retire_front(false);
                continue;
            }
            auto message = assemble(frame);
            if (!message) {
                if (recover_from_queued_key_frame(output)) continue;
                retire_front(true);
                continue;
            }
            emit_frame(output, std::move(message), frame);
        }
    }

    void incoming(rtc::message_vector& messages,
                  const rtc::message_callback& send) override {
        // libdatachannel may dispatch packets belonging to one track from
        // several receive threads. This handler owns mutable frame assembly
        // state, so preserve packet callback order and prevent container races.
        std::lock_guard incoming_lock(incoming_mutex_);
        rtc::message_vector output;
        for (auto& message : messages) {
            if (!message) continue;
            if (message->type == rtc::Message::Control) {
                output.push_back(std::move(message));
                continue;
            }

            const rtc::RtpHeader* rtp = nullptr;
            std::span<const rtc::byte> payload;
            if (!packet_payload(message, rtp, payload)) {
                request_recovery();
                continue;
            }
            const std::uint32_t timestamp = rtp->timestamp();
            const auto now = now_();
            // Discard late history even if it was never seen before a key
            // frame overtook it. Limit the modular comparison horizon for
            // desktops idle longer than half of the 90 kHz timestamp space.
            if (last_retired_timestamp_ && now - last_retired_at_ < kMaxRetiredAge &&
                static_cast<std::int32_t>(timestamp - *last_retired_timestamp_) <= 0) continue;

            auto [found, inserted] = frames_.try_emplace(timestamp);
            BufferedFrame& frame = found->second;
            if (inserted) {
                frame.first_seen = now;
                frame.ssrc = rtp->ssrc();
                const auto position = std::find_if(frame_order_.begin(), frame_order_.end(),
                    [timestamp](std::uint32_t other) {
                        return static_cast<std::int32_t>(timestamp - other) < 0;
                    });
                frame_order_.insert(position, timestamp);
            }
            const std::uint8_t aggregation = std::to_integer<std::uint8_t>(payload.front());
            const bool starts_obu = (aggregation & 0x80u) == 0;
            const bool starts_sequence = (aggregation & 0x08u) != 0;
            // Z=0 means "not a continuation of the previous OBU", not
            // "first packet of the temporal unit". A temporal unit may contain
            // several OBUs, so never overwrite an established frame boundary.
            if (starts_sequence || (!frame.first_sequence && starts_obu)) {
                frame.first_sequence = rtp->seqNumber();
            }
            if (starts_sequence) frame.key_frame = true;
            if (rtp->marker()) frame.last_sequence = rtp->seqNumber();
            frame.packets.insert(std::move(message));
        }
        drain_ready(output, send);
        messages.swap(output);
    }

    rtc::message_ptr reassemble(message_buffer& buffer) override {
        if (buffer.empty()) return nullptr;
        const auto first = *buffer.begin();
        const auto* first_header = reinterpret_cast<const rtc::RtpHeader*>(first->data());
        const std::uint8_t payload_type = first_header->payloadType();
        const std::uint32_t timestamp = first_header->timestamp();
        std::uint16_t expected_sequence = first_header->seqNumber();
        // The AOMedia AV1 RTP payload format requires Temporal Delimiter OBUs
        // to be removed before RTP
        // packetization. Restore one at the start of every reassembled temporal
        // unit: the native oneVPL decoder consumes low-overhead AV1 bitstreams
        // and relies on this boundary when complete frames are submitted.
        rtc::binary frame = {
            static_cast<rtc::byte>(0x12),
            static_cast<rtc::byte>(0x00),
        };
        rtc::binary partial_obu;
        bool has_partial_obu = false;

        for (const auto& packet : buffer) {
            const rtc::RtpHeader* rtp = nullptr;
            std::span<const rtc::byte> payload;
            if (!packet_payload(packet, rtp, payload)) return nullptr;
            if (rtp->seqNumber() != expected_sequence++) return nullptr;
            const std::uint8_t aggregation = std::to_integer<std::uint8_t>(payload[0]);
            const bool continues_previous = (aggregation & 0x80u) != 0;
            const bool continues_next = (aggregation & 0x40u) != 0;
            const unsigned obu_count = (aggregation >> 4) & 0x03u;
            std::size_t offset = 1;
            std::vector<std::span<const rtc::byte>> elements;

            if (obu_count == 0) {
                while (offset < payload.size()) {
                    std::size_t length = 0;
                    if (!read_leb128(payload, offset, length) ||
                        length > payload.size() - offset) return nullptr;
                    elements.emplace_back(payload.data() + offset, length);
                    offset += length;
                }
            } else {
                elements.reserve(obu_count);
                for (unsigned index = 0; index < obu_count; ++index) {
                    std::size_t length = payload.size() - offset;
                    if (index + 1 < obu_count &&
                        (!read_leb128(payload, offset, length) ||
                         length > payload.size() - offset)) return nullptr;
                    elements.emplace_back(payload.data() + offset, length);
                    offset += length;
                }
                if (offset != payload.size()) return nullptr;
            }
            if (elements.empty()) return nullptr;

            for (std::size_t index = 0; index < elements.size(); ++index) {
                const bool continuation = index == 0 && continues_previous;
                const bool fragmented = index + 1 == elements.size() && continues_next;
                const auto element = elements[index];
                if (continuation) {
                    if (!has_partial_obu) return nullptr;
                    partial_obu.insert(partial_obu.end(), element.begin(), element.end());
                } else {
                    if (has_partial_obu) return nullptr;
                    partial_obu.assign(element.begin(), element.end());
                }
                has_partial_obu = fragmented;
                if (!fragmented) {
                    if (!append_obu_with_size(frame, partial_obu)) return nullptr;
                    partial_obu.clear();
                }
            }
        }
        if (has_partial_obu || frame.size() == 2) return nullptr;
        return rtc::make_message(std::move(frame), createFrameInfo(timestamp, payload_type));
    }

    std::function<void()> request_keyframe_;
    std::function<void(std::string)> diagnostic_;
    std::function<std::chrono::steady_clock::time_point()> now_;
    std::mutex incoming_mutex_;
    std::unordered_map<std::uint32_t, BufferedFrame> frames_;
    std::deque<std::uint32_t> frame_order_;
    std::optional<std::uint16_t> next_frame_sequence_;
    std::optional<std::uint32_t> last_retired_timestamp_;
    std::chrono::steady_clock::time_point last_retired_at_{};
    std::chrono::steady_clock::time_point last_pli_{};
    std::chrono::steady_clock::time_point last_loss_diagnostic_{};
    bool waiting_for_key_frame_ = false;
    std::size_t suppressed_frames_ = 0;
    std::size_t suppressed_loss_diagnostics_ = 0;
};
#endif

template <typename Callback, typename... Args>
void invoke_callback(const Callback& callback, Args&&... args) noexcept {
    if (!callback) return;
    try {
        callback(std::forward<Args>(args)...);
    } catch (...) {
        // Never allow application exceptions to cross a libdatachannel thread.
    }
}

class RtcpFeedbackObserver final : public rtc::MediaHandler {
public:
    explicit RtcpFeedbackObserver(
        std::function<void(WebRtcTransport::VideoFeedback)> callback)
        : callback_(std::move(callback)) {}

    void incoming(rtc::message_vector& messages,
                  const rtc::message_callback&) override {
        for (const auto& message : messages) {
            if (!message || message->type != rtc::Message::Control) continue;
            WebRtcTransport::VideoFeedback feedback;
            bool has_feedback = false;
            std::size_t offset = 0;
            while (offset + sizeof(rtc::RtcpHeader) <= message->size()) {
                const auto* header = reinterpret_cast<const rtc::RtcpHeader*>(
                    message->data() + offset);
                const std::size_t length = header->lengthInBytes();
                if (length < sizeof(rtc::RtcpHeader) ||
                    offset + length > message->size()) break;

                if (header->payloadType() == 201 &&
                    length >= rtc::RtcpRr::SizeWithReportBlocks(0)) {
                    feedback.receiver_report = true;
                    const auto* report = reinterpret_cast<const rtc::RtcpRr*>(header);
                    for (int index = 0; index < header->reportCount(); ++index) {
                        if (const auto* block = report->getReportBlock(index)) {
                            // libdatachannel 0.24.5 masks one too few bits in
                            // getFractionLost(). The network-order field always
                            // stores the fraction in its first wire byte.
                            const auto* packed_loss = reinterpret_cast<const std::uint8_t*>(
                                &block->_fractionLostAndPacketsLost);
                            feedback.loss_fraction = (std::max)(
                                feedback.loss_fraction,
                                static_cast<double>(packed_loss[0]) / 256.0);
                            feedback.cumulative_packets_lost = (std::max)(
                                feedback.cumulative_packets_lost,
                                block->getPacketsLostCount());
                            feedback.jitter = (std::max)(feedback.jitter, block->jitter());
                            has_feedback = true;
                        }
                    }
                } else if (header->payloadType() == 205 &&
                           header->reportCount() == 1 &&
                           length >= rtc::RtcpNack::Size(1)) {
                    auto* nack = reinterpret_cast<rtc::RtcpNack*>(
                        const_cast<rtc::RtcpHeader*>(header));
                    const unsigned count = nack->getSeqNoCount();
                    for (unsigned index = 0; index < count; ++index) {
                        feedback.nack_packets += 1u +
                            static_cast<std::uint32_t>(std::popcount(nack->parts[index].blp()));
                    }
                    has_feedback = true;
                }
                offset += length;
            }
            if (has_feedback) invoke_callback(callback_, feedback);
        }
    }

private:
    std::function<void(WebRtcTransport::VideoFeedback)> callback_;
};

struct RepairLink {
    std::atomic<std::shared_ptr<rtc::DataChannel>> channel;
    std::atomic<std::int64_t> protect_until{0}, suppress_until{0};
    std::atomic<std::uint64_t> sent{0}, received{0};
    std::atomic<unsigned> group{12};
    weak::ParitySender parity;

    static std::int64_t now_ms() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    void observe(const WebRtcTransport::VideoFeedback& feedback) {
        if (feedback.delay_overuse || feedback.loss_fraction >= 0.05 || feedback.nack_packets >= 8) {
            suppress_until = now_ms() + 2000;
        } else if (feedback.loss_fraction >= 0.003 || feedback.nack_packets) {
            group = feedback.loss_fraction >= 0.015 || feedback.nack_packets >= 3 ? 8u : 12u;
            protect_until = now_ms() + 5000;
        }
    }

    std::size_t protect(const rtc::Message& packet) noexcept {
        try {
            const auto now = now_ms();
            if (now >= protect_until || now < suppress_until) return 0;
            const auto link = channel.load();
            if (!link || !link->isOpen() || link->bufferedAmount() > 8192) return 0;
            auto data = parity.push(packet, group.load());
            const auto size = data.size();
            if (size) {
                (void)link->send(std::move(data));
                ++sent;
            }
            return size;
        } catch (...) { return 0; }
    }
};

class AdaptivePacingHandler final : public rtc::MediaHandler {
public:
    AdaptivePacingHandler(std::uint64_t bitrate_bps,
                          std::chrono::milliseconds interval,
                          std::shared_ptr<RepairLink> repair, std::function<void()> overflow_callback)
        : bitrate_bps_(bitrate_bps), interval_(sanitize_interval(interval)),
          repair_(std::move(repair)), overflow_callback_(std::move(overflow_callback)),
          last_budget_update_(std::chrono::steady_clock::now()),
          timer_resolution_acquired_(timeBeginPeriod(1) == TIMERR_NOERROR),
          worker_([this] { run(); }) {}

    ~AdaptivePacingHandler() override {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        changed_.notify_all();
        if (worker_.joinable()) worker_.join();
        if (timer_resolution_acquired_) timeEndPeriod(1);
    }

    void outgoing(rtc::message_vector& messages,
                  const rtc::message_callback& send) override {
        rtc::message_vector control;
        std::vector<QueuedPacket> incoming;
        std::size_t incoming_bytes = 0;
        const auto now = std::chrono::steady_clock::now();
        for (auto& message : messages) {
            if (!message) continue;
            if (message->type == rtc::Message::Control) {
                control.push_back(std::move(message));
            } else {
                incoming_bytes += message->size();
                incoming.push_back({std::move(message), now});
            }
        }
        messages.clear();

        bool overflow = false;
        {
            std::lock_guard lock(mutex_);
            send_ = send;
            const std::size_t limit = queue_limit_bytes_locked();
            // A fixed-quality AV1 access unit can legitimately be larger than
            // the nominal 100 ms queue budget. Always admit one complete frame
            // into an empty queue; rejecting it guarantees a sequence gap and
            // often starts a PLI/IDR feedback loop.
            if (!incoming.empty() && !queue_.empty() &&
                queued_bytes_ + incoming_bytes > limit) {
                ++dropped_batches_;
                dropped_packets_ += incoming.size();
                overflow = true;
            } else {
                for (auto& packet : incoming) queue_.push(std::move(packet));
                queued_bytes_ += incoming_bytes;
            }
        }
        changed_.notify_all();
        for (auto& message : control) {
            try {
                send(message);
            } catch (...) {
                // The track may close between handler dispatch and transportSend().
            }
        }
        if (overflow) invoke_callback(overflow_callback_);
    }

    void update(std::uint64_t bitrate_bps, std::chrono::milliseconds interval) {
        if (bitrate_bps == 0) return;
        {
            std::lock_guard lock(mutex_);
            bitrate_bps_ = bitrate_bps;
            interval_ = sanitize_interval(interval);
            // Do not carry a large budget from an earlier, faster setting.
            budget_bytes_ = (std::min)(budget_bytes_, maximum_batch_bytes_locked());
        }
        changed_.notify_all();
    }

    [[nodiscard]] WebRtcTransport::VideoPacingStatistics statistics() const {
        std::lock_guard lock(mutex_);
        WebRtcTransport::VideoPacingStatistics result;
        result.pacing_bitrate_bps = bitrate_bps_;
        result.pacing_interval = interval_;
        result.queued_bytes = queued_bytes_;
        result.queued_packets = queue_.size();
        result.queue_delay_ms = queue_.empty() ? 0.0 :
            (std::max)(0.0, std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - queue_.front().queued_at).count());
        result.scheduler_lateness_ms = scheduler_lateness_ms_;
        result.dropped_batches = dropped_batches_;
        result.dropped_packets = dropped_packets_;
        return result;
    }

private:
    struct QueuedPacket {
        rtc::message_ptr message;
        std::chrono::steady_clock::time_point queued_at;
    };

    static std::chrono::milliseconds sanitize_interval(
        std::chrono::milliseconds interval) {
        if (interval <= std::chrono::milliseconds(2)) return std::chrono::milliseconds(2);
        if (interval <= std::chrono::milliseconds(3)) return std::chrono::milliseconds(3);
        return std::chrono::milliseconds(5);
    }

    [[nodiscard]] double bytes_per_second_locked() const {
        return static_cast<double>(bitrate_bps_) / 8.0;
    }

    [[nodiscard]] double maximum_batch_bytes_locked() const {
        // One interval of media plus one IPv6-safe RTP packet. This keeps the
        // burst proportional to the selected interval instead of silently
        // imposing a 16 Mbps ceiling when the interval is 5 ms.
        const double interval_bytes = bytes_per_second_locked() *
            std::chrono::duration<double>(interval_).count();
        return (std::clamp)(interval_bytes + 1'280.0,
                            2.0 * 1'280.0, 32.0 * 1'280.0);
    }

    [[nodiscard]] double maximum_budget_bytes_locked() const {
        // Preserve credit across a short scheduler stall, then drain it using
        // small catch-up batches rather than losing effective throughput.
        return (std::max)(maximum_batch_bytes_locked() * 2.0,
                          bytes_per_second_locked() * 0.05);
    }

    [[nodiscard]] std::size_t queue_limit_bytes_locked() const {
        const auto one_hundred_ms = static_cast<std::size_t>(
            bytes_per_second_locked() * 0.1);
        return (std::clamp)(one_hundred_ms,
                            std::size_t{64 * 1024}, std::size_t{2 * 1024 * 1024});
    }

    void run() {
        std::unique_lock lock(mutex_);
        auto deadline = std::chrono::steady_clock::now() + interval_;
        while (!stopping_) {
            if (queue_.empty() || !send_) {
                changed_.wait(lock, [&] { return stopping_ || (!queue_.empty() && send_); });
                if (stopping_) break;
                // Do not impose a full pacer tick before every new frame. Give
                // the frame one bounded interval of credit, send that small
                // first batch immediately, then resume normal leaky-bucket
                // pacing for the rest of the access unit.
                const auto now = std::chrono::steady_clock::now();
                deadline = now;
                last_budget_update_ = now;
                budget_bytes_ = (std::max)(budget_bytes_, maximum_batch_bytes_locked());
            }

            changed_.wait_until(lock, deadline, [&] { return stopping_; });
            if (stopping_) break;
            const auto now = std::chrono::steady_clock::now();
            const double lateness = (std::max)(0.0,
                std::chrono::duration<double, std::milli>(now - deadline).count());
            scheduler_lateness_ms_ = scheduler_lateness_ms_ == 0.0
                ? lateness : scheduler_lateness_ms_ * 0.9 + lateness * 0.1;

            const double elapsed = std::chrono::duration<double>(
                now - last_budget_update_).count();
            last_budget_update_ = now;
            budget_bytes_ = (std::min)(
                budget_bytes_ + elapsed * bytes_per_second_locked(),
                maximum_budget_bytes_locked());

            rtc::message_vector batch;
            std::size_t batch_bytes = 0;
            constexpr std::size_t maximum_packets = 32;
            while (!queue_.empty() && batch.size() < maximum_packets &&
                   budget_bytes_ > 0.0) {
                const std::size_t size = queue_.front().message->size();
                if (!batch.empty() &&
                    static_cast<double>(batch_bytes + size) > maximum_batch_bytes_locked()) break;
                batch_bytes += size;
                queued_bytes_ -= size;
                batch.push_back(std::move(queue_.front().message));
                queue_.pop();
                budget_bytes_ -= static_cast<double>(size);
            }
            const auto send = send_;
            const bool catch_up = !queue_.empty() && budget_bytes_ > 0.0;
            const auto next_delay = catch_up ? std::chrono::milliseconds(1) : interval_;
            deadline = now + next_delay;

            lock.unlock();
            std::size_t parity_bytes = 0;
            for (auto& message : batch) {
                try {
                    if (repair_) parity_bytes += repair_->protect(*message);
                    send(std::move(message));
                } catch (...) {
                    // Closing a PeerConnection must not terminate the pacer thread.
                }
            }
            lock.lock();
            budget_bytes_ -= static_cast<double>(parity_bytes);
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::queue<QueuedPacket> queue_;
    rtc::message_callback send_;
    std::shared_ptr<RepairLink> repair_;
    std::function<void()> overflow_callback_;
    std::uint64_t bitrate_bps_ = 0;
    std::chrono::milliseconds interval_{2};
    std::size_t queued_bytes_ = 0;
    double budget_bytes_ = 0.0;
    double scheduler_lateness_ms_ = 0.0;
    std::uint64_t dropped_batches_ = 0;
    std::uint64_t dropped_packets_ = 0;
    std::chrono::steady_clock::time_point last_budget_update_;
    bool stopping_ = false;
    bool timer_resolution_acquired_ = false;
    std::thread worker_;
};

} // namespace

#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
std::shared_ptr<rtc::MediaHandler> make_av1_rtp_receiver(
    std::function<void()> request_keyframe, std::function<void(std::string)> diagnostic,
    std::function<std::chrono::steady_clock::time_point()> now) {
    return std::make_shared<Av1RtpDepacketizer>(
        std::move(request_keyframe), std::move(diagnostic), std::move(now));
}
#endif

struct WebRtcTransport::Impl : std::enable_shared_from_this<WebRtcTransport::Impl> {
    Configuration configuration;
    Callbacks callbacks;
    std::shared_ptr<rtc::PeerConnection> peer_connection;
    std::shared_ptr<rtc::DataChannel> data_channel;
    std::shared_ptr<rtc::DataChannel> video_data_channel;
    std::shared_ptr<rtc::Track> video_track;
    std::shared_ptr<rtc::Track> audio_track;
    std::atomic_uint32_t audio_send_bitrate{0};
    std::atomic_bool audio_open{false};
    std::shared_ptr<rtc::MediaHandler> video_sender_handler;
    std::shared_ptr<AdaptivePacingHandler> video_pacer;
    const std::shared_ptr<RepairLink> repair = std::make_shared<RepairLink>();
    std::atomic_bool repair_agreed{false};
    /**
     * The codec the video track settled on, written once from the peer's offer.
     *
     * ★ Read by the caller for the encoder and for `StreamHeader.codec`. Kept here rather than
     * recomputed because recomputing is how the two ends end up disagreeing.
     */
    std::atomic<VideoCodec> negotiated_codec{VideoCodec::Av1};
    mutable std::mutex channel_mutex;
    std::mutex video_pacing_mutex;
    bool video_pacing_configured = false;
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
    std::atomic<std::shared_ptr<weak::Receiver>> protected_receiver;
    std::mutex video_timestamp_mutex;
    std::uint32_t last_video_timestamp = 0;
    std::uint64_t video_timestamp_wraps = 0;
    bool have_video_timestamp = false;
#endif
    std::atomic<State> connection_state{State::New};
    std::atomic<IceState> current_ice_state{IceState::New};
    std::atomic<GatheringState> current_gathering_state{GatheringState::New};
    std::atomic_bool started{false};
    std::atomic_bool open{false};
    std::atomic_bool video_open{false};
    std::atomic_bool video_data_open{false};
    std::atomic_bool closing{false};
    std::atomic_bool closed_notified{false};
    paired_wire::HostControl paired_control;
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER && REMOE_ENABLE_SYSTEM_AUDIO
    std::unique_ptr<PairedAudioReceive> audio_receiver;
#endif

    Impl(Configuration config, Callbacks callback_set)
        : configuration(std::move(config)), callbacks(std::move(callback_set)),
          paired_control(configuration.paired_control, configuration.paired_file,
                         configuration.enable_video_data_channel, configuration.paired_hdr10) {}

    void initialize() {
        if (configuration.paired_control && configuration.role != Role::Answerer) {
            throw std::invalid_argument("Paired control requires a WebRTC answerer");
        }
        if (configuration.paired_file && !configuration.paired_control) {
            throw std::invalid_argument("Paired file control requires paired control");
        }
        if (configuration.data_channel_label.empty()) {
            throw std::invalid_argument("WebRTC data channel label must not be empty");
        }
        if (configuration.enable_video_data_channel &&
            (configuration.video_data_channel_label.empty() ||
             configuration.video_data_channel_label == configuration.data_channel_label)) {
            throw std::invalid_argument("WebRTC video data channel label is invalid");
        }
        if (configuration.video_direction == VideoDirection::SendOnly &&
            configuration.role != Role::Answerer) {
            throw std::invalid_argument("WebRTC sending video track must use the answerer role");
        }
        if (configuration.video_direction == VideoDirection::ReceiveOnly &&
            configuration.role != Role::Offerer) {
            throw std::invalid_argument("WebRTC receiving video track must use the offerer role");
        }
#if !REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
        if (configuration.video_direction == VideoDirection::ReceiveOnly) {
            throw std::invalid_argument(
                "Native WebRTC video receive support is not enabled in this build");
        }
#endif
        if (configuration.port_range_begin > configuration.port_range_end) {
            throw std::invalid_argument("WebRTC ICE port range is invalid");
        }

        static std::once_flag logger_once;
        std::call_once(logger_once, [] { rtc::InitLogger(rtc::LogLevel::Warning); });

        rtc::Configuration rtc_config;
        for (const auto& url : configuration.ice_servers) {
            rtc::IceServer server(url);
            if (server.type != rtc::IceServer::Type::Stun || !url.starts_with("stun:")) {
                throw std::invalid_argument("WebRTC transport accepts STUN servers only");
            }
            rtc_config.iceServers.push_back(std::move(server));
        }
        rtc_config.bindAddress = configuration.bind_address;
        rtc_config.portRangeBegin = configuration.port_range_begin;
        rtc_config.portRangeEnd = configuration.port_range_end;
        rtc_config.enableIceTcp = configuration.enable_ice_tcp;

        peer_connection = std::make_shared<rtc::PeerConnection>(std::move(rtc_config));
        const std::weak_ptr<Impl> weak_self = weak_from_this();

        peer_connection->onLocalDescription([weak_self](rtc::Description description) {
            if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                if (self->offers_repair() || self->repair_agreed.load())
                    description.addAttribute(weak::capability);
                LocalDescription local{std::string(description), description.typeString()};
                if (self->configuration.paired_control && local.type == "answer") {
                    paired_wire::advertise_answer(local.sdp, self->configuration.paired_file,
                                                  self->configuration.enable_video_data_channel,
                                                  self->configuration.paired_hdr10);
                }
                invoke_callback(self->callbacks.on_local_description, std::move(local));
            }
        });
        peer_connection->onLocalCandidate([weak_self](rtc::Candidate candidate) {
            if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                invoke_callback(self->callbacks.on_local_candidate, to_public_candidate(candidate));
            }
        });
        peer_connection->onStateChange([weak_self](rtc::PeerConnection::State state) {
            if (const auto self = weak_self.lock()) {
                const State public_state = to_public_state(state);
                self->connection_state.store(public_state);
                invoke_callback(self->callbacks.on_state_changed, public_state);
            }
        });
        peer_connection->onIceStateChange([weak_self](rtc::PeerConnection::IceState state) {
            if (const auto self = weak_self.lock()) {
                const IceState public_state = to_public_ice_state(state);
                self->current_ice_state.store(public_state);
                invoke_callback(self->callbacks.on_ice_state_changed, public_state);
            }
        });
        peer_connection->onGatheringStateChange(
            [weak_self](rtc::PeerConnection::GatheringState state) {
                if (const auto self = weak_self.lock()) {
                    const GatheringState public_state = to_public_gathering_state(state);
                    self->current_gathering_state.store(public_state);
                    invoke_callback(self->callbacks.on_gathering_state_changed, public_state);
                }
            });
        peer_connection->onDataChannel([weak_self](std::shared_ptr<rtc::DataChannel> channel) {
            if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                if (self->configuration.role != Role::Answerer) {
                    channel->close();
                    self->report_error("Unexpected remote-created WebRTC data channel");
                    return;
                }
                if (channel->label() == weak::label && self->repair_agreed.load()) {
                    self->attach_repair(std::move(channel));
                    return;
                }
                if (channel->label() == self->configuration.data_channel_label) {
                    self->attach_data_channel(std::move(channel), false);
                    return;
                }
                if (self->configuration.enable_video_data_channel &&
                    channel->label() == self->configuration.video_data_channel_label) {
                    self->attach_data_channel(std::move(channel), true);
                    return;
                }
                {
                    const std::string label = channel->label();
                    channel->close();
                    self->report_error("Unexpected WebRTC data channel label: " + label);
                }
            }
        });
        peer_connection->onTrack([weak_self](std::shared_ptr<rtc::Track> track) {
            if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                const auto type = track->description().type();
                if (type == "audio") {
                    self->attach_optional_audio_track(track);
                    return;
                }
                if (self->configuration.video_direction != VideoDirection::SendOnly || type != "video") {
                    track->close();
                    self->report_error("Unexpected remote-created WebRTC media track");
                    return;
                }
                self->attach_video_track(std::move(track), true);
            }
        });
    }

    bool offers_repair() const {
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
        return configuration.role == Role::Offerer && callbacks.on_video_frame &&
               configuration.video_direction == VideoDirection::ReceiveOnly &&
               !configuration.enable_video_data_channel &&
               std::find(configuration.video_codecs.begin(), configuration.video_codecs.end(),
                         VideoCodec::Av1) != configuration.video_codecs.end();
#else
        return false;
#endif
    }

    void attach_repair(std::shared_ptr<rtc::DataChannel> channel) {
        std::shared_ptr<rtc::DataChannel> empty;
        if (!repair->channel.compare_exchange_strong(empty, channel)) {
            channel->close();
            return;
        }
        const auto weak_self = weak_from_this();
        channel->onMessage([weak_self](rtc::binary data) {
            const auto self = weak_self.lock();
            if (!self || self->closing.load()) return;
            if (self->configuration.video_direction == VideoDirection::SendOnly) {
                if (data.size() != sizeof(weak::DelayReport)) return;
                weak::DelayReport report;
                std::memcpy(&report, data.data(), sizeof(report));
                if (report.magic != weak::DelayReport{}.magic || report.overuse > 1 ||
                    !report.delivered_bps || report.delivered_bps > 1'000'000'000u) return;
                VideoFeedback feedback;
                feedback.delivered_bps = report.delivered_bps;
                feedback.delay_overuse = report.overuse != 0;
                self->repair->observe(feedback);
                invoke_callback(self->callbacks.on_video_feedback, feedback);
            }
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
            else if (const auto receiver = self->protected_receiver.load()) {
                ++self->repair->received;
                receiver->parity(std::move(data));
            }
#endif
        }, [](std::string) {});
    }
    void start() {
        if (closing.load()) throw std::logic_error("WebRTC transport is closed");
        if (started.exchange(true)) throw std::logic_error("WebRTC transport is already started");
        if (configuration.role == Role::Offerer) {
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
            if (configuration.video_direction == VideoDirection::ReceiveOnly) {
                rtc::Description::Video media(
                    "video", rtc::Description::Direction::RecvOnly);
                // Older native hosts only negotiate RTP codecs when this marker
                // is present. Otherwise they assume their fixed codec (often AV1).
                if (!configuration.enable_video_data_channel)
                    media.addAttribute("x-remoe-video-codecs:1");
                // ★ Declare EVERY codec this client is willing to decode — not just the first.
                // The offer is what the answerer picks from (`pick_video_codec`), so putting only
                // `front()` on the wire leaves the host nothing to choose and it always sends that
                // one codec. That made every negotiation path untestable from this client. Android
                // gets this for free through setCodecPreferences; here the codecs have to be added
                // explicitly, each with its own payload type.
                const std::vector<VideoCodec> declared = configuration.video_codecs.empty()
                    ? std::vector<VideoCodec>{VideoCodec::Av1}
                    : configuration.video_codecs;
                std::uint8_t payload_type = 96;
                for (const VideoCodec codec : declared) {
                    switch (codec) {
                    case VideoCodec::H264: media.addH264Codec(payload_type); break;
                    case VideoCodec::H265: media.addH265Codec(payload_type); break;
                    case VideoCodec::Av1: media.addAV1Codec(payload_type); break;
                    }
                    ++payload_type;
                }
                auto offered_track = peer_connection->addTrack(std::move(media));
                std::lock_guard lock(channel_mutex);
                video_track = std::move(offered_track);
            }
#if REMOE_ENABLE_SYSTEM_AUDIO
            if (callbacks.on_audio_frame && callbacks.receive_audio_bitrate_bps != 0) {
                try {
                    audio_receiver = std::make_unique<PairedAudioReceive>(*peer_connection,
                        callbacks.receive_audio_bitrate_bps, callbacks.on_audio_frame);
                } catch (...) { /* A missing Opus track must not take control or video down. */ }
            }
#endif
#endif
            attach_data_channel(peer_connection->createDataChannel(configuration.data_channel_label), false);
            if (configuration.enable_video_data_channel) {
                rtc::DataChannelInit init;
                init.reliability.unordered = true;
                init.reliability.maxRetransmits = 0;
                attach_data_channel(peer_connection->createDataChannel(
                    configuration.video_data_channel_label, std::move(init)), true);
            }
        }
    }

    bool optional_hdr_video() const noexcept {
        return (paired_control.negotiated().client_flags & paired_wire::kClientHdr10) != 0;
    }

    void attach_data_channel(std::shared_ptr<rtc::DataChannel> channel, bool video_data) {
        bool already_attached = false;
        {
            std::lock_guard lock(channel_mutex);
            auto& target = video_data ? video_data_channel : data_channel;
            if (target && !target->isClosed()) {
                already_attached = true;
            } else {
                target = channel;
            }
        }
        if (already_attached) {
            channel->close();
            report_error("WebRTC transport already has a data channel");
            return;
        }

        const std::weak_ptr<Impl> weak_self = weak_from_this();
        channel->onOpen([weak_self, video_data] {
            if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                if (video_data) {
                    self->video_data_open.store(true);
                    invoke_callback(self->callbacks.on_video_data_open);
                } else {
                    self->open.store(true);
                    invoke_callback(self->callbacks.on_open);
                }
            }
        });
        channel->onClosed([weak_self, video_data] {
            if (const auto self = weak_self.lock()) {
                if (video_data) {
                    self->video_data_open.store(false);
                    if (self->optional_hdr_video()) return; // SDR/RTP + control remain live
                } else self->open.store(false);
                self->notify_closed();
            }
        });
        channel->onError([weak_self, video_data](std::string error) {
            if (const auto self = weak_self.lock()) {
                if (video_data && self->optional_hdr_video()) self->video_data_open.store(false);
                else self->report_error(std::move(error));
            }
        });
        channel->onMessage(
            [weak_self, video_data](rtc::binary data) {
                if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                    std::vector<std::uint8_t> message(data.size());
                    if (!data.empty()) std::memcpy(message.data(), data.data(), data.size());
                    if (video_data) {
                        invoke_callback(self->callbacks.on_video_binary, std::move(message));
                    } else {
                        switch (self->paired_control.receive(message)) {
                        case paired_wire::Result::RejectConfig:
                            self->report_error("Invalid or duplicate paired control Config");
                            return;
                        case paired_wire::Result::Reject:
                            return;  // Version/capability mismatch, never delivered or echoed.
                        case paired_wire::Result::Rewrite:
                            paired_wire::write_version(message, paired_wire::kLegacyVersion);
                            break;
                        case paired_wire::Result::Pass:
                            break;
                        }
                        invoke_callback(self->callbacks.on_binary, std::move(message));
                    }
                }
            },
            [weak_self, video_data](std::string data) {
                if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                    if (video_data) self->report_error("Video DataChannel received text");
                    else invoke_callback(self->callbacks.on_text, std::move(data));
                }
            });

        if (channel->isOpen() && !closing.load()) {
            if (video_data) {
                video_data_open.store(true);
                invoke_callback(callbacks.on_video_data_open);
            } else {
                open.store(true);
                invoke_callback(callbacks.on_open);
            }
        }
    }

    void attach_optional_audio_track(const std::shared_ptr<rtc::Track>& track) noexcept {
        try {
            auto description = track->description();
            // libdatachannel reciprocates the peer direction before onTrack.
            const bool recvonly = description.direction() == rtc::Description::Direction::SendOnly;
            if (configuration.allow_system_audio_send && configuration.role == Role::Answerer &&
                !description.isRemoved() && recvonly) {
                for (const int candidate : description.payloadTypes()) {
                    const auto* map = description.rtpMap(candidate);
                    if (!map) continue;
                    const auto bitrate = system_audio_send_bitrate(true, recvonly, candidate,
                        map->format, map->clockRate, map->encParams, map->fmtps);
                    if (!bitrate) continue;

                    std::lock_guard lock(channel_mutex);
                    if (audio_track || closing.load()) break;
                    for (const int other : description.payloadTypes())
                        if (other != candidate) description.removeRtpMap(other);
                    description.rtpMap(candidate)->fmtps = {opus_fmtp(*bitrate)};
                    const auto ssrc = random_ssrc();
                    description.clearSSRCs();
                    description.addSSRC(ssrc, "remoe-audio", "remoe-stream", "remoe-audio");
                    auto config = std::make_shared<rtc::RtpPacketizationConfig>(ssrc, "remoe-audio",
                        static_cast<std::uint8_t>(candidate), kAudioSampleRate);
                    config->startTimestamp = 0;
                    config->timestamp = 0;
                    auto packetizer = std::make_shared<rtc::OpusRtpPacketizer>(config);
                    packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(config));
                    track->setDescription(std::move(description));
                    track->setMediaHandler(std::move(packetizer));
                    const auto weak = weak_from_this();
                    track->onOpen([weak] {
                        if (const auto self = weak.lock(); self && !self->closing.load())
                            self->audio_open.store(true);
                    });
                    track->onClosed([weak] {
                        if (const auto self = weak.lock()) self->audio_open.store(false);
                    });
                    track->onError([weak](std::string) {
                        if (const auto self = weak.lock()) self->audio_open.store(false);
                    });
                    audio_track = track;
                    audio_send_bitrate.store(*bitrate);
                    if (track->isOpen()) audio_open.store(true);
                    return;
                }
            }
        } catch (...) { /* The audio path is optional, even if RTP setup fails. */ }
        try {
            // Preserve the offered MID/order but answer with a removed m-line (port 0).
            auto rejected = track->description();
            rejected.setDirection(rtc::Description::Direction::Inactive);
            rejected.markRemoved();
            track->setDescription(std::move(rejected));
        } catch (...) {}
        try { track->close(); } catch (...) {}
    }

    void attach_video_track(std::shared_ptr<rtc::Track> track, bool sending,
                            const rtc::Description::Media* answer = nullptr) {
        auto description = track->description();
        // ★ The codec is the peer's offer ∩ what this build can encode — never a caller-supplied
        // constant. The whole point is that both sides are consulted before anything is put on the
        // wire; see `pick_video_codec`.
        const auto& negotiated_media = answer ? *answer : description;
        const auto codec = pick_video_codec(configuration.video_codecs, negotiated_media);
        if (!codec) {
            track->close();
            report_error("No shared video codec: peer offered [" + offered_codec_summary(negotiated_media) +
                         "], this build can encode [" +
                         codec_list_summary(configuration.video_codecs) + "]");
            return;
        }
        negotiated_codec.store(*codec, std::memory_order_relaxed);
        const auto payload_type = find_payload_type(negotiated_media, *codec);
        if (!payload_type) {
            // Unreachable while `pick_video_codec` uses the same lookup. Kept so the invariant is
            // stated rather than assumed.
            track->close();
            report_error("Peer did not offer the chosen video codec " +
                         std::string(codec_name(*codec)));
            return;
        }

        bool already_attached = false;
        {
            std::lock_guard lock(channel_mutex);
            if (video_track && video_track != track && !video_track->isClosed()) already_attached = true;
            else video_track = track;
        }
        if (already_attached) {
            track->close();
            report_error("WebRTC transport already has a video track");
            return;
        }

        if (sending) {
            for (const int candidate : description.payloadTypes()) {
                if (candidate != *payload_type) description.removeRtpMap(candidate);
            }
            const std::uint32_t ssrc = random_ssrc();
            description.clearSSRCs();
            description.addSSRC(ssrc, "remoe-video", "remoe-stream", "remoe-video");
            track->setDescription(std::move(description));

            auto rtp = std::make_shared<rtc::RtpPacketizationConfig>(
                ssrc, "remoe-video", *payload_type, rtc::RtpPacketizer::VideoClockRate);
            // Preserve the sender's monotonic timestamp epoch in RTP rather than
            // adding libdatachannel's random offset. The receiver unwraps the
            // 32-bit RTP clock across long sessions.
            rtp->startTimestamp = 0;
            rtp->timestamp = 0;
            // ★ One branch per codec, and deliberately **no `else` catch-all**.
            //
            // A catch-all here is a silent mis-packetiser, and it fails in the worst possible way:
            // the RTP still flows, the session stays healthy, and nothing decodes — a black screen
            // with no error anywhere. That is exactly the H265 report this replaces (2026-09-28):
            // HEVC fell through to the AV1 packetizer, so `H265RtpPacketizer` was never used even
            // though libdatachannel ships it and the client's libwebrtc has the matching
            // `VideoRtpDepacketizerH265`.
            //
            // A `switch` with every enumerator listed also means adding a fourth codec produces a
            // compiler diagnostic here instead of another silent fall-through.
            std::shared_ptr<rtc::MediaHandler> packetizer;
            switch (*codec) {
            case VideoCodec::H264:
                packetizer = std::make_shared<rtc::H264RtpPacketizer>(
                    rtc::NalUnit::Separator::StartSequence, rtp);
                break;
            case VideoCodec::H265:
                packetizer = std::make_shared<rtc::H265RtpPacketizer>(
                    rtc::NalUnit::Separator::StartSequence, rtp);
                break;
            case VideoCodec::Av1:
                packetizer = std::make_shared<rtc::AV1RtpPacketizer>(
                    rtc::AV1RtpPacketizer::Packetization::TemporalUnit, rtp);
                break;
            }
            packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(rtp));
            // Fixed-quality screen changes can produce multi-megabyte AV1
            // frames. Keep enough RTP history for the receiver's delayed NACKs
            // instead of evicting the beginning of the burst after 512 packets.
            packetizer->addToChain(std::make_shared<rtc::RtcpNackResponder>(8192));
            const std::weak_ptr<Impl> weak_self = weak_from_this();
            packetizer->addToChain(std::make_shared<rtc::PliHandler>([weak_self] {
                if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                    if (self->repair_agreed) self->repair->protect_until = RepairLink::now_ms() + 2000;
                    invoke_callback(self->callbacks.on_video_keyframe_requested);
                }
            }));
            packetizer->addToChain(std::make_shared<RtcpFeedbackObserver>(
                [weak_self](WebRtcTransport::VideoFeedback feedback) {
                    if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                        if (self->repair_agreed) self->repair->observe(feedback);
                        invoke_callback(self->callbacks.on_video_feedback, feedback);
                    }
                }));
            video_sender_handler = packetizer;
            track->setMediaHandler(std::move(packetizer));
        } else {
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
            auto receiver = std::make_shared<rtc::RtcpReceivingSession>();
            std::shared_ptr<rtc::MediaHandler> depacketizer;
            const std::weak_ptr<Impl> weak_self = weak_from_this();
            if (*codec == VideoCodec::H264) {
                depacketizer = std::make_shared<rtc::H264RtpDepacketizer>(
                    rtc::NalUnit::Separator::StartSequence);
            } else if (*codec == VideoCodec::H265) {
                // ★ Without this branch H265 falls into the AV1 depacketizer and reassembles
                // garbage — the same shape of mistake as the host-side H265 black screen
                // ("one concept, two enumerations"): a codec that reaches a branch chosen by
                // "everything else" instead of by its own name.
                depacketizer = std::make_shared<rtc::H265RtpDepacketizer>(
                    rtc::NalUnit::Separator::StartSequence);
            } else {
                depacketizer = make_av1_rtp_receiver(
                    [weak_self] {
                        if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                            if (const auto video = self->current_video_track();
                                video && video->isOpen()) {
                                (void)video->requestKeyframe();
                            }
                        }
                    },
                    [weak_self](std::string message) {
                        if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                            invoke_callback(self->callbacks.on_diagnostic, std::move(message));
                        }
                    });
            }
            auto deliver = [weak_self](rtc::binary data, rtc::FrameInfo info) {
                if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                    std::vector<std::uint8_t> frame(data.size());
                    if (!data.empty()) std::memcpy(frame.data(), data.data(), data.size());
                    std::uint64_t extended_timestamp = info.timestamp;
                    {
                        std::lock_guard lock(self->video_timestamp_mutex);
                        if (self->have_video_timestamp && info.timestamp < self->last_video_timestamp &&
                            self->last_video_timestamp - info.timestamp > 0x80000000u) {
                            self->video_timestamp_wraps += (std::uint64_t{1} << 32);
                        }
                        self->last_video_timestamp = info.timestamp;
                        self->have_video_timestamp = true;
                        extended_timestamp += self->video_timestamp_wraps;
                    }
                    const std::uint64_t timestamp_us = extended_timestamp * 1'000'000u /
                        rtc::RtpPacketizer::VideoClockRate;
                    const bool key_frame = encoded_key_frame(
                        self->negotiated_codec.load(std::memory_order_relaxed), frame);
                    invoke_callback(self->callbacks.on_video_frame,
                                    std::move(frame), timestamp_us, key_frame);
                }
            };
            if (repair_agreed.load() && *codec == VideoCodec::Av1) {
                auto protected_track = std::make_shared<weak::Receiver>(
                    depacketizer, deliver, [feedback = repair](const weak::DelayReport& report) {
                        try {
                            const auto link = feedback->channel.load();
                            if (!link || !link->isOpen() || link->bufferedAmount() > 4096) return;
                            (void)link->send(reinterpret_cast<const rtc::byte*>(&report), sizeof(report));
                        } catch (...) {} // Optional feedback can be lost during close.
                    });
                protected_receiver.store(protected_track);
                depacketizer = std::move(protected_track);
            } else {
                track->onFrame(std::move(deliver));
            }
            // Incoming chains run backwards. RTCP counts original packets only.
            depacketizer->addToChain(std::move(receiver));
            track->setMediaHandler(std::move(depacketizer));
#else
            track->close();
            report_error("Native WebRTC video receive support is not enabled in this build");
            return;
#endif
        }

        const std::weak_ptr<Impl> weak_self = weak_from_this();
        track->onOpen([weak_self] {
            if (const auto self = weak_self.lock(); self && !self->closing.load()) {
                self->video_open.store(true);
                invoke_callback(self->callbacks.on_video_open);
            }
        });
        track->onClosed([weak_self] {
            if (const auto self = weak_self.lock()) self->video_open.store(false);
        });
        track->onError([weak_self](std::string error) {
            if (const auto self = weak_self.lock()) self->report_error(std::move(error));
        });
        if (track->isOpen() && !closing.load()) {
            video_open.store(true);
            invoke_callback(callbacks.on_video_open);
        }
    }

    std::shared_ptr<rtc::DataChannel> current_channel() const {
        std::lock_guard lock(channel_mutex);
        return data_channel;
    }

    std::shared_ptr<rtc::Track> current_video_track() const {
        std::lock_guard lock(channel_mutex);
        return video_track;
    }

    std::shared_ptr<rtc::Track> current_audio_track() const {
        std::lock_guard lock(channel_mutex);
        return audio_track;
    }

    std::shared_ptr<rtc::DataChannel> current_video_data_channel() const {
        std::lock_guard lock(channel_mutex);
        return video_data_channel;
    }

    void report_error(std::string error) const noexcept {
        invoke_callback(callbacks.on_error, std::move(error));
    }

    void notify_closed() noexcept {
        if (!closed_notified.exchange(true)) invoke_callback(callbacks.on_closed);
    }

    void close() noexcept {
        if (closing.exchange(true)) return;
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER && REMOE_ENABLE_SYSTEM_AUDIO
        if (audio_receiver) audio_receiver->disable();
#endif
        open.store(false);
        video_open.store(false);
        video_data_open.store(false);
        audio_open.store(false);

        // Stop and join the pacing worker before its Track callbacks disappear.
        std::shared_ptr<AdaptivePacingHandler> pacer;
        {
            std::lock_guard lock(video_pacing_mutex);
            pacer = std::move(video_pacer);
            video_pacing_configured = false;
        }
        pacer.reset();

#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
        // Stop asynchronous feedback before closing its channel, with no receiver lock held.
        if (const auto receiver = protected_receiver.exchange({})) receiver->stop_feedback();
#endif
        try {
            if (const auto channel = repair->channel.exchange({})) {
                channel->resetCallbacks();
                channel->close();
            }
            if (const auto channel = current_channel()) {
                channel->resetCallbacks();
                channel->close();
            }
            if (const auto channel = current_video_data_channel()) {
                channel->resetCallbacks();
                channel->close();
            }
            if (const auto track = current_video_track()) {
                track->resetCallbacks();
                track->close();
            }
            if (const auto track = current_audio_track()) {
                track->resetCallbacks();
                track->close();
            }
            if (peer_connection) {
                peer_connection->resetCallbacks();
                peer_connection->close();
            }
        } catch (...) {
        }

        connection_state.store(State::Closed);
        current_ice_state.store(IceState::Closed);
        notify_closed();
    }
};

WebRtcTransport::WebRtcTransport(Configuration configuration, Callbacks callbacks)
    : impl_(std::make_shared<Impl>(std::move(configuration), std::move(callbacks))) {
    impl_->initialize();
}

WebRtcTransport::~WebRtcTransport() {
    close();
}

void WebRtcTransport::start() {
    impl_->start();
}

void WebRtcTransport::set_remote_description(std::string_view sdp, std::string_view type) {
    if (sdp.empty()) throw std::invalid_argument("Remote WebRTC SDP must not be empty");
    if (type.empty()) throw std::invalid_argument("Remote WebRTC SDP type must not be empty");
    if (impl_->closing.load()) throw std::logic_error("WebRTC transport is closed");
    rtc::Description remote{std::string(sdp), std::string(type)};
    const auto attributes = remote.attributes();
    const bool peer_supports_repair =
        std::find(attributes.begin(), attributes.end(), weak::capability) != attributes.end();
    const bool receiving = type == "answer" && impl_->configuration.role == Role::Offerer &&
        impl_->configuration.video_direction == VideoDirection::ReceiveOnly;
    const bool sending = type == "offer" && impl_->configuration.role == Role::Answerer &&
        impl_->configuration.video_direction == VideoDirection::SendOnly;
    if (receiving || sending) {
        const auto offered_track = receiving ? impl_->current_video_track() : nullptr;
        for (int i = 0; i < remote.mediaCount(); ++i) {
            const auto entry = std::as_const(remote).media(i);
            const auto* media = std::get_if<const rtc::Description::Media*>(&entry);
            if (!media || (*media)->type() != "video" || (*media)->isRemoved()) continue;
            if (receiving && (!offered_track || offered_track->mid() != (*media)->mid())) continue;
            const auto codec = pick_video_codec(impl_->configuration.video_codecs, **media);
            const auto direction = (*media)->direction();
            const bool compatible_direction = direction == rtc::Description::Direction::SendRecv ||
                direction == (sending ? rtc::Description::Direction::RecvOnly :
                                        rtc::Description::Direction::SendOnly);
            // The original repair channel is only defined for a negotiated AV1 RTP stream.
            impl_->repair_agreed = peer_supports_repair && compatible_direction && codec == VideoCodec::Av1 &&
                (sending || impl_->offers_repair());
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
            if (receiving) impl_->attach_video_track(offered_track, false, *media);
#endif
            break;
        }
    }
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER && REMOE_ENABLE_SYSTEM_AUDIO
    if (type == "answer" && impl_->audio_receiver) impl_->audio_receiver->accept_answer(remote);
#endif
    impl_->peer_connection->setRemoteDescription(std::move(remote));
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
    if (receiving && video_repair_negotiated()) {
        try {
            rtc::DataChannelInit init;
            init.reliability.unordered = true;
            init.reliability.maxRetransmits = 0;
            impl_->attach_repair(impl_->peer_connection->createDataChannel(weak::label, std::move(init)));
        } catch (...) {
            invoke_callback(impl_->callbacks.on_diagnostic,
                            std::string("AV1 repair channel unavailable; using RTP NACK/PLI"));
        }
    }
    if (type == "answer" && impl_->configuration.role == Role::Offerer && impl_->callbacks.on_remote_answer)
        impl_->callbacks.on_remote_answer(sdp);
#endif
}

void WebRtcTransport::add_remote_candidate(std::string_view candidate, std::string_view mid) {
    if (candidate.empty()) throw std::invalid_argument("Remote WebRTC ICE candidate must not be empty");
    if (impl_->closing.load()) throw std::logic_error("WebRTC transport is closed");
    impl_->peer_connection->addRemoteCandidate(
        rtc::Candidate(std::string(candidate), std::string(mid)));
}

bool WebRtcTransport::send_text(std::string_view message) noexcept {
    try {
        const auto channel = impl_->current_channel();
        if (!channel || !channel->isOpen()) return false;
        (void)channel->send(std::string(message));
        return true;
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

bool WebRtcTransport::send_binary(std::span<const std::uint8_t> message) noexcept {
    try {
        const auto channel = impl_->current_channel();
        if (!channel || !channel->isOpen()) return false;
        switch (impl_->paired_control.send(message)) {
        case paired_wire::Result::Reject:
        case paired_wire::Result::RejectConfig:
            return false;
        case paired_wire::Result::Rewrite: {
            std::vector<std::uint8_t> upgraded(message.begin(), message.end());
            paired_wire::write_version(upgraded, paired_wire::kPairedVersion);
            (void)channel->send(
                reinterpret_cast<const rtc::byte*>(upgraded.data()), upgraded.size());
            return true;
        }
        case paired_wire::Result::Pass:
            break;
        }
        (void)channel->send(
            reinterpret_cast<const rtc::byte*>(message.data()), message.size());
        return true;
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

std::uint16_t WebRtcTransport::paired_version() const noexcept {
    return impl_->paired_control.negotiated().version;
}

std::uint32_t WebRtcTransport::paired_client_flags() const noexcept {
    return impl_->paired_control.negotiated().client_flags;
}

bool WebRtcTransport::send_video_binary(std::span<const std::uint8_t> message) noexcept {
    try {
        const auto channel = impl_->current_video_data_channel();
        if (!channel || !channel->isOpen()) return false;
        (void)channel->send(
            reinterpret_cast<const rtc::byte*>(message.data()), message.size());
        return true;
    } catch (const std::exception& error) {
        if (!impl_->optional_hdr_video()) impl_->report_error(error.what());
        return false;
    }
}

bool WebRtcTransport::send_video_frame(std::span<const std::uint8_t> frame,
                                       std::uint64_t timestamp_us) noexcept {
    try {
        const auto track = impl_->current_video_track();
        if (!track || !track->isOpen() ||
            impl_->configuration.video_direction != VideoDirection::SendOnly) return false;
        track->sendFrame(reinterpret_cast<const rtc::byte*>(frame.data()), frame.size(),
            rtc::FrameInfo(std::chrono::duration<double, std::micro>(timestamp_us)));
        return true;
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
std::uint32_t WebRtcTransport::audio_receive_bitrate_bps() const noexcept {
#if REMOE_ENABLE_SYSTEM_AUDIO
    if (impl_->audio_receiver) return impl_->audio_receiver->negotiated_bitrate();
#endif
    return 0;
}
#endif

bool WebRtcTransport::video_repair_negotiated() const noexcept {
    return impl_ && !impl_->closing.load() && impl_->repair_agreed.load();
}

bool WebRtcTransport::has_video_repair() const noexcept {
    if (!video_repair_negotiated()) return false;
    const auto channel = impl_->repair->channel.load();
    return channel && channel->isOpen();
}

std::uint32_t WebRtcTransport::audio_send_bitrate_bps() const noexcept {
    return impl_ ? impl_->audio_send_bitrate.load() : 0;
}

bool WebRtcTransport::is_audio_open() const noexcept {
    return impl_ && !impl_->closing.load() && impl_->audio_open.load();
}

bool WebRtcTransport::send_audio_frame(std::span<const std::uint8_t> packet,
                                       std::uint64_t timestamp_us) noexcept {
    if (!is_audio_open() || packet.empty() || packet.size() > kAudioMaxPacketBytes) return false;
    try {
        const auto track = impl_->current_audio_track();
        if (!track || !track->isOpen()) return false;
        track->sendFrame(reinterpret_cast<const rtc::byte*>(packet.data()), packet.size(),
            rtc::FrameInfo(std::chrono::duration<double, std::micro>(timestamp_us)));
        return true;
    } catch (...) { return false; }
}

bool WebRtcTransport::configure_video_pacing(std::uint64_t bitrate_bps) noexcept {
    try {
        if (!impl_ || bitrate_bps == 0 ||
            impl_->configuration.video_direction != VideoDirection::SendOnly) return false;
        std::lock_guard lock(impl_->video_pacing_mutex);
        if (impl_->video_pacing_configured || !impl_->video_sender_handler) return false;
        const std::weak_ptr<Impl> weak_impl = impl_;
        impl_->video_pacer = std::make_shared<AdaptivePacingHandler>(
            bitrate_bps, std::chrono::milliseconds(2),
            impl_->repair_agreed ? impl_->repair : nullptr, [weak_impl] {
                if (const auto self = weak_impl.lock(); self && !self->closing.load()) {
                    invoke_callback(self->callbacks.on_video_pacing_overflow);
                }
            });
        impl_->video_sender_handler->addToChain(impl_->video_pacer);
        impl_->video_pacing_configured = true;
        return true;
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

bool WebRtcTransport::update_video_pacing(
    std::uint64_t bitrate_bps, std::chrono::milliseconds interval) noexcept {
    try {
        if (!impl_ || bitrate_bps == 0 ||
            impl_->configuration.video_direction != VideoDirection::SendOnly) return false;
        std::shared_ptr<AdaptivePacingHandler> pacer;
        {
            std::lock_guard lock(impl_->video_pacing_mutex);
            pacer = impl_->video_pacer;
        }
        if (!pacer) return false;
        pacer->update(bitrate_bps, interval);
        return true;
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

WebRtcTransport::VideoPacingStatistics
WebRtcTransport::video_pacing_statistics() const noexcept {
    try {
        if (!impl_) return {};
        std::shared_ptr<AdaptivePacingHandler> pacer;
        {
            std::lock_guard lock(impl_->video_pacing_mutex);
            pacer = impl_->video_pacer;
        }
        return pacer ? pacer->statistics() : VideoPacingStatistics{};
    } catch (...) {
        return {};
    }
}

#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
bool WebRtcTransport::request_video_keyframe() noexcept {
    try {
        const auto track = impl_->current_video_track();
        return track && track->isOpen() &&
            impl_->configuration.video_direction == VideoDirection::ReceiveOnly &&
            track->requestKeyframe();
    } catch (const std::exception& error) {
        impl_->report_error(error.what());
        return false;
    }
}

#endif

void WebRtcTransport::close() noexcept {
    if (impl_) impl_->close();
}

bool WebRtcTransport::is_open() const noexcept {
    return impl_ && impl_->open.load();
}

WebRtcTransport::State WebRtcTransport::state() const noexcept {
    return impl_ ? impl_->connection_state.load() : State::Closed;
}

WebRtcTransport::IceState WebRtcTransport::ice_state() const noexcept {
    return impl_ ? impl_->current_ice_state.load() : IceState::Closed;
}

WebRtcTransport::GatheringState WebRtcTransport::gathering_state() const noexcept {
    return impl_ ? impl_->current_gathering_state.load() : GatheringState::New;
}

std::size_t WebRtcTransport::buffered_amount() const noexcept {
    if (!impl_) return 0;
    try {
        const auto channel = impl_->current_channel();
        return channel ? channel->bufferedAmount() : 0;
    } catch (...) {
        return 0;
    }
}

std::size_t WebRtcTransport::video_buffered_amount() const noexcept {
    if (!impl_) return 0;
    try {
        const auto channel = impl_->current_video_data_channel();
        return channel ? channel->bufferedAmount() : 0;
    } catch (...) {
        return 0;
    }
}

bool WebRtcTransport::is_video_open() const noexcept {
    return impl_ && impl_->video_open.load();
}

bool WebRtcTransport::is_video_data_open() const noexcept {
    return impl_ && impl_->video_data_open.load();
}

WebRtcTransport::VideoCodec WebRtcTransport::negotiated_video_codec() const noexcept {
    return impl_ ? impl_->negotiated_codec.load(std::memory_order_relaxed) : VideoCodec::Av1;
}

WebRtcTransport::Statistics WebRtcTransport::statistics() const {
    Statistics result;
    if (!impl_ || !impl_->peer_connection) return result;

    result.bytes_sent = impl_->peer_connection->bytesSent();
    result.bytes_received = impl_->peer_connection->bytesReceived();
    result.parity_sent = impl_->repair->sent.load();
    result.parity_received = impl_->repair->received.load();
    result.round_trip_time = impl_->peer_connection->rtt();

    rtc::Candidate local;
    rtc::Candidate remote;
    if (impl_->peer_connection->getSelectedCandidatePair(&local, &remote)) {
        result.local_candidate = to_public_candidate(local);
        result.remote_candidate = to_public_candidate(remote);
    }
    return result;
}

} // namespace remoe

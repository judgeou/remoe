#pragma once

#include "video_encoder.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#ifndef REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
#define REMOE_ENABLE_NATIVE_VIDEO_RECEIVER 0
#endif

namespace remoe {

// A signaling-agnostic WebRTC transport with one reliable control DataChannel
// and an optional standards-based receive/send video track. The caller is
// responsible for carrying LocalDescription and IceCandidate values to the
// remote peer.
// Callbacks run on libdatachannel worker threads and must return promptly.
class WebRtcTransport final {
public:
    enum class Role {
        Offerer,
        Answerer,
    };

    /**
     * ★ The same enum the encoders use — deliberately **not** a second one.
     *
     * This used to be a private `{ H264, AV1 }`. Stage 4 of the codec-negotiation work extended
     * `remoe::VideoCodec` to H265 but left this copy at two values, so the transport had no way to
     * name HEVC: a negotiated H265 fell through to the AV1 packetizer, and the client got healthy
     * RTP carrying HEVC bytes, a healthy session, and a black screen with no error (2026-09-28).
     *
     * Two enums for one concept is the defect, not the missing `case`. Merging them means a new
     * codec cannot be added to negotiation without the transport seeing it too.
     */
    using VideoCodec = remoe::VideoCodec;

    enum class VideoDirection {
        Disabled,
        SendOnly,
        ReceiveOnly,
    };

    enum class State {
        New,
        Connecting,
        Connected,
        Disconnected,
        Failed,
        Closed,
    };

    enum class IceState {
        New,
        Checking,
        Connected,
        Completed,
        Failed,
        Disconnected,
        Closed,
    };

    enum class GatheringState {
        New,
        InProgress,
        Complete,
    };

    struct Configuration {
        Role role = Role::Answerer;
        std::string data_channel_label = "remoe-control";
        // Optional unordered, non-retransmitted channel used by browser and
        // native low-latency paths alongside the standard video track.
        bool enable_video_data_channel = false;
        std::string video_data_channel_label = "remoe-video";
        VideoDirection video_direction = VideoDirection::Disabled;
        /**
         * The codecs this side is willing to use, **in preference order** (AV1 → H265 → H264).
         *
         * ★ A list rather than "the codec", because the codec is decided by negotiation and the
         * host only learns what the peer accepts from the peer's offer. Naming a single codec here
         * was a compile-time constant, which is how selecting HEVC on the client still put AV1 on
         * the wire.
         *
         * - **Answerer (host sending video):** the transport picks the first entry that the peer
         *   actually offered, so the codec on the wire is always one the peer said it can decode,
         *   and never one this build cannot encode.
         * - **Offerer:** the first entry is the codec declared in the offer, and likewise the codec
         *   the receiver expects.
         *
         * Empty is treated as "no video codec"; prefer setting it explicitly.
         */
        std::vector<VideoCodec> video_codecs = {VideoCodec::Av1};
        // Only explicit stun: URLs are accepted; TURN is intentionally disabled.
        std::vector<std::string> ice_servers;
        std::optional<std::string> bind_address;
        std::uint16_t port_range_begin = 1024;
        std::uint16_t port_range_end = 65535;
        bool enable_ice_tcp = false;
        // Local per-session permission; the peer must also offer recvonly Opus.
        bool allow_system_audio_send = false;
        // Answerer only. Leave disabled for the generic byte transport.
        bool paired_control = false;
        // Permission for RFIL and its separate SDP marker; never enables file I/O.
        bool paired_file = false;
        bool paired_hdr10 = false;
    };

    struct LocalDescription {
        std::string sdp;
        std::string type;
    };

    struct IceCandidate {
        std::string candidate;
        std::string mid;
    };

    struct Statistics {
        std::uint64_t bytes_sent = 0;
        std::uint64_t bytes_received = 0;
        std::uint64_t parity_sent = 0;
        std::uint64_t parity_received = 0;
        std::optional<std::chrono::milliseconds> round_trip_time;
        std::optional<IceCandidate> local_candidate;
        std::optional<IceCandidate> remote_candidate;
    };

    struct VideoFeedback {
        bool receiver_report = false;
        std::uint32_t delivered_bps = 0;
        bool delay_overuse = false;
        // RTCP fraction lost converted from the RFC 3550 8-bit fixed point
        // field into the range [0, 1].
        double loss_fraction = 0.0;
        std::uint32_t cumulative_packets_lost = 0;
        std::uint32_t jitter = 0;
        std::uint32_t nack_packets = 0;
    };

    struct VideoPacingStatistics {
        std::uint64_t pacing_bitrate_bps = 0;
        std::chrono::milliseconds pacing_interval{0};
        std::size_t queued_bytes = 0;
        std::size_t queued_packets = 0;
        double queue_delay_ms = 0.0;
        double scheduler_lateness_ms = 0.0;
        std::uint64_t dropped_batches = 0;
        std::uint64_t dropped_packets = 0;
    };

    struct Callbacks {
        std::function<void(LocalDescription)> on_local_description;
        std::function<void(IceCandidate)> on_local_candidate;
        std::function<void(State)> on_state_changed;
        std::function<void(IceState)> on_ice_state_changed;
        std::function<void(GatheringState)> on_gathering_state_changed;
        std::function<void()> on_open;
        std::function<void()> on_video_open;
        std::function<void()> on_video_data_open;
        std::function<void()> on_closed;
        std::function<void(std::string)> on_text;
        std::function<void(std::vector<std::uint8_t>)> on_binary;
        std::function<void(std::vector<std::uint8_t>)> on_video_binary;
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
        // Native-client compatibility: receives one complete encoded video
        // access unit after RTP depacketization. timestamp_us is derived from
        // the 90 kHz RTP clock.
        std::function<void(std::vector<std::uint8_t>, std::uint64_t timestamp_us,
                           bool key_frame)> on_video_frame;
        // Offered only by native clients; never derive optional modes from the host address.
        std::function<void(std::string_view)> on_remote_answer;
        std::function<void(std::vector<std::uint8_t>, std::uint32_t)> on_audio_frame;
        std::uint32_t receive_audio_bitrate_bps = 0;
#endif
        // Raised for RTCP PLI/FIR feedback received by a sending track.
        std::function<void()> on_video_keyframe_requested;
        // Receiver reports and NACK counts used by the host-side adaptive
        // bitrate controller.
        std::function<void(VideoFeedback)> on_video_feedback;
        // Raised when the bounded video pacer has to reject a complete encoded
        // frame. The sender should force the next accepted frame to be a key frame.
        std::function<void()> on_video_pacing_overflow;
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
        // Low-volume receive diagnostics intended for persistent native-client logs.
        std::function<void(std::string)> on_diagnostic;
#endif
        std::function<void(std::string)> on_error;
        // Local bootstrap input, not a received signal or protocol capability.
        bool allow_system_audio_send = false;
        // Local bootstrap inputs; copied into the answerer Configuration.
        bool paired_control = false;
        bool paired_file = false;
        bool paired_hdr10 = false;
    };

    WebRtcTransport(Configuration configuration, Callbacks callbacks);
    ~WebRtcTransport();

    WebRtcTransport(const WebRtcTransport&) = delete;
    WebRtcTransport& operator=(const WebRtcTransport&) = delete;
    WebRtcTransport(WebRtcTransport&&) = delete;
    WebRtcTransport& operator=(WebRtcTransport&&) = delete;

    // Starts negotiation. For an offerer this creates the configured data
    // channel and emits an offer. An answerer waits for a remote offer.
    void start();

    void set_remote_description(std::string_view sdp, std::string_view type);
    void add_remote_candidate(std::string_view candidate, std::string_view mid);

    // Returns true when the message was accepted. libdatachannel may queue it
    // internally for SCTP backpressure; that is still considered success.
    [[nodiscard]] bool send_text(std::string_view message) noexcept;
    [[nodiscard]] bool send_binary(std::span<const std::uint8_t> message) noexcept;
    [[nodiscard]] bool send_video_binary(std::span<const std::uint8_t> message) noexcept;
    // SDP agreement is known before the optional SCTP repair channel opens.
    [[nodiscard]] bool video_repair_negotiated() const noexcept;
    // Only an open repair channel can carry feedback or permit an AV1 resize.
    [[nodiscard]] bool has_video_repair() const noexcept;
    // First valid control Config: version 0 before lock, 11 or 12 afterwards.
    // Flags are unmasked from that Config; local permissions remain separate.
    [[nodiscard]] std::uint16_t paired_version() const noexcept;
    [[nodiscard]] std::uint32_t paired_client_flags() const noexcept;
    // Sends one complete encoded access unit through the configured RTP
    // packetizer. The timestamp is expressed in the caller's monotonic epoch.
    [[nodiscard]] bool send_video_frame(std::span<const std::uint8_t> frame,
                                        std::uint64_t timestamp_us) noexcept;
    // Optional host-only Opus media route; failure never aborts video/control.
    [[nodiscard]] std::uint32_t audio_send_bitrate_bps() const noexcept;
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
    [[nodiscard]] std::uint32_t audio_receive_bitrate_bps() const noexcept;
#endif
    [[nodiscard]] bool is_audio_open() const noexcept;
    [[nodiscard]] bool send_audio_frame(std::span<const std::uint8_t> packet,
                                        std::uint64_t timestamp_us) noexcept;
    // Installs the sender-side RTP pacer before the first video frame. The
    // supplied rate is the actual wire pacing rate, not the encoder target.
    [[nodiscard]] bool configure_video_pacing(std::uint64_t bitrate_bps) noexcept;
    [[nodiscard]] bool update_video_pacing(
        std::uint64_t bitrate_bps, std::chrono::milliseconds interval) noexcept;
    [[nodiscard]] VideoPacingStatistics video_pacing_statistics() const noexcept;
#if REMOE_ENABLE_NATIVE_VIDEO_RECEIVER
    [[nodiscard]] bool request_video_keyframe() noexcept;
#endif

    void close() noexcept;

    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] State state() const noexcept;
    [[nodiscard]] IceState ice_state() const noexcept;
    [[nodiscard]] GatheringState gathering_state() const noexcept;
    [[nodiscard]] std::size_t buffered_amount() const noexcept;
    [[nodiscard]] std::size_t video_buffered_amount() const noexcept;
    [[nodiscard]] bool is_video_open() const noexcept;
    [[nodiscard]] bool is_video_data_open() const noexcept;
    /**
     * The codec the video track actually settled on, as picked from the peer's offer.
     *
     * ★ Callers must use this — not the preference list, and not a compile-time constant — for the
     * encoder and for `StreamHeader.codec`. The client trusts `StreamHeader` over the SDP, so a
     * disagreement between the two is a black screen rather than an error.
     */
    [[nodiscard]] VideoCodec negotiated_video_codec() const noexcept;
    [[nodiscard]] Statistics statistics() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace remoe

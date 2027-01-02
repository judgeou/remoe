#pragma once

#include "encoded_video_frame.h"
#include "protocol.h"

#include <d3d11.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace remoe {

/**
 * The codec a **host encoder** produces.
 *
 * ★ Note two deliberately separate notions in this codebase:
 *   - **what the encoder makes** (this enum) — used to pick an encoder implementation;
 *   - **what the transport declares and packetises** (`WebRtcTransport::VideoCodec`) — which drives
 *     the SDP codec line and the RTP packetizer.
 * They overlap today (both know AV1/H264). Step 4 of the codec-negotiation plan merges them into
 * this enum; doing that in the same change as a structural refactor would have meant two kinds of
 * change in one diff, which is exactly what makes a regression unattributable.
 *
 * Names mirror the wire constants in `protocol.h` (`kCodecAv1` / `kCodecH264` / `kCodecH265`);
 * mapping onto the wire stays the transport's job.
 */
enum class VideoCodec { H264, H265, Av1 };

[[nodiscard]] constexpr std::string_view codec_name(VideoCodec codec) noexcept {
    switch (codec) {
        case VideoCodec::H264: return "H264";
        case VideoCodec::H265: return "H265";
        case VideoCodec::Av1: return "AV1";
    }
    return "unknown";
}

/**
 * The wire constant for [codec] (see `protocol.h`).
 *
 * The transport, the negotiation log and the client all speak in wire constants; this and its
 * inverse are the only two places the mapping is written down, so a new codec cannot end up
 * "supported by the encoder but unknown to the protocol".
 */
[[nodiscard]] constexpr std::uint32_t codec_wire_value(VideoCodec codec) noexcept {
    switch (codec) {
        case VideoCodec::H264: return protocol::kCodecH264;
        case VideoCodec::H265: return protocol::kCodecH265;
        case VideoCodec::Av1: return protocol::kCodecAv1;
    }
    return 0;
}

/** Inverse of [codec_wire_value]; empty for a codec this host does not know. */
[[nodiscard]] constexpr std::optional<VideoCodec> video_codec_from_wire(
    std::uint32_t codec) noexcept {
    switch (codec) {
        case protocol::kCodecAv1: return VideoCodec::Av1;
        case protocol::kCodecH265: return VideoCodec::H265;
        case protocol::kCodecH264: return VideoCodec::H264;
        default: return std::nullopt;
    }
}

/**
 * Encoder fed by a **D3D11 texture** — the desktop-duplication path, where the captured surface and
 * the encoder must live on the same GPU.
 *
 * Every implementation is expected to answer [codec] truthfully: the negotiation layer picks an
 * encoder by codec, and a wrong answer would mean producing a codec the client never asked for.
 */
class VideoEncoder {
public:
    virtual ~VideoEncoder() = default;

    VideoEncoder(const VideoEncoder&) = delete;
    VideoEncoder& operator=(const VideoEncoder&) = delete;

    /** Which codec this encoder produces. */
    [[nodiscard]] virtual VideoCodec codec() const noexcept = 0;

    [[nodiscard]] virtual ID3D11Texture2D* input_texture() = 0;
    [[nodiscard]] virtual ID3D11Device* device() const noexcept = 0;
    virtual void discard_input() noexcept = 0;
    virtual std::vector<EncodedVideoFrame> encode(bool force_key_frame) = 0;
    virtual std::vector<EncodedVideoFrame> drain() = 0;
    // Updates a running CBR session. Returns false for fixed-quality encoders
    // or implementations that cannot change rate without being recreated.
    virtual bool reconfigure_bitrate(std::uint32_t bitrate_bps) = 0;

    /**
     * Codec-specific profile/level byte for `StreamHeader.codec_profile`.
     *
     * AV1 leaves it at 0 — its profile travels in the sequence header. H.264 packs
     * profile_idc / constraint flags / level_idc into the low 24 bits.
     */
    [[nodiscard]] virtual std::uint32_t profile_level_id() const noexcept { return 0; }

    [[nodiscard]] virtual std::string_view name() const noexcept = 0;

protected:
    VideoEncoder() = default;
};

/**
 * Encoder fed by a **CPU BGRA buffer** — the GDI / software-surface path, plus any software encoder.
 *
 * It is a separate interface rather than a flag on [VideoEncoder] because the two GPU methods
 * (`input_texture` / `device`) are meaningless here: a CPU-input encoder owns no D3D11 device, and
 * making implementations return `nullptr` from them would only move the "which one am I?" question
 * from the compiler to runtime.
 */
class CpuVideoEncoder {
public:
    virtual ~CpuVideoEncoder() = default;

    CpuVideoEncoder(const CpuVideoEncoder&) = delete;
    CpuVideoEncoder& operator=(const CpuVideoEncoder&) = delete;

    [[nodiscard]] virtual VideoCodec codec() const noexcept = 0;

    virtual std::vector<EncodedVideoFrame> encode(
        std::span<const std::uint8_t> bgra, std::uint32_t source_width,
        std::uint32_t source_height, std::uint32_t source_stride,
        bool force_key_frame) = 0;
    virtual std::vector<EncodedVideoFrame> drain() = 0;
    virtual bool reconfigure_bitrate(std::uint32_t bitrate_bps) = 0;
    [[nodiscard]] virtual std::uint32_t profile_level_id() const noexcept { return 0; }
    [[nodiscard]] virtual std::string_view name() const noexcept = 0;

protected:
    CpuVideoEncoder() = default;
};

/**
 * GPU-input encoder for [codec].
 *
 * **Throws `std::invalid_argument`** when this build has no encoder for it — currently everything
 * but AV1. Throwing rather than returning `nullptr` keeps the failure where the caller can report
 * *which* codec was asked for; the negotiation path (step 4) is expected to have filtered unusable
 * codecs out long before this point, so reaching the throw means a real bug.
 */
std::unique_ptr<VideoEncoder> create_video_encoder(
    VideoCodec codec, ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control = protocol::VideoRateControl::Cbr,
    std::uint32_t quality = 28);

/** CPU-input counterpart of [create_video_encoder]; same throwing contract. */
std::unique_ptr<CpuVideoEncoder> create_cpu_video_encoder(
    VideoCodec codec, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control = protocol::VideoRateControl::Cbr,
    std::uint32_t quality = 28);

/**
 * One host encoder's availability, as **actually probed** rather than as advertised.
 *
 * Both flags can be false; the entry is still returned so a caller can report *why* a codec is
 * missing instead of silently omitting it (the "no usable encoder" case has to be explainable).
 */
struct HostEncoderSupport {
    VideoCodec codec{};
    bool nvenc = false;
    bool onvpl = false;

    /** True when at least one back end on this machine can encode [codec]. */
    [[nodiscard]] bool available() const noexcept { return nvenc || onvpl; }
};

/**
 * What this machine can encode, in preference order (AV1 → H265 → H264).
 *
 * ★ Both back ends are probed by **opening a session** (see `probe_nvenc_encoders` and
 * `probe_vpl_encoders`), so the answer describes what the current driver will actually hand out,
 * not what the silicon claims to support. Every failure reason is printed as it is discovered.
 */
std::vector<HostEncoderSupport> probe_host_encoders(
    ID3D11Device* device, std::uint32_t width = 640, std::uint32_t height = 360);

/**
 * NVIDIA NVENC encoder for [codec] — AV1 (Ada/Lovelace and newer), HEVC and H.264 (every NVENC
 * generation). Throws when this GPU or driver cannot encode it.
 */
std::unique_ptr<VideoEncoder> create_nvenc_encoder(
    VideoCodec codec, ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control = protocol::VideoRateControl::Cbr,
    std::uint32_t quality = 28);

// No extra NVENC session is opened for legacy peers.
std::uint32_t nvenc_hdr10_mask(ID3D11Device* device, std::uint32_t width, std::uint32_t height) noexcept;

/**
 * NVIDIA NVENC HDR10 encoder for AV1 or HEVC. Its D3D11 input texture is P010
 * (BT.2020 non-constant-luminance, ST 2084/PQ, limited range). Throws if the
 * requested HDR10 session cannot be initialized; the caller owns SDR fallback.
 */
std::unique_ptr<VideoEncoder> create_nvenc_hdr10_encoder(
    VideoCodec codec, ID3D11Device* device, std::uint32_t width, std::uint32_t height,
    std::uint32_t fps, std::uint32_t bitrate_bps,
    protocol::VideoRateControl rate_control = protocol::VideoRateControl::Cbr,
    std::uint32_t quality = 28);

/**
 * Which codecs **this machine's NVENC** can actually encode, in preference order
 * (AV1 → H265 → H264).
 *
 * It answers by *building* a throwaway encoder per codec rather than by reading capability flags:
 * the flags say what the silicon supports, while a successful `CreateEncoder` is what the current
 * driver and session will actually give us. Unavailable codecs are reported on stdout with the
 * reason, so "why is H265 missing?" is answerable from the log alone.
 */
std::vector<VideoCodec> probe_nvenc_encoders(
    ID3D11Device* device, std::uint32_t width = 640, std::uint32_t height = 360);

} // namespace remoe

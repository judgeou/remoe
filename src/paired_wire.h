#pragma once

#include "protocol.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace remoe::paired_wire {

inline constexpr std::uint16_t kLegacyVersion = protocol::kVersion;
inline constexpr std::uint16_t kPairedVersion = 12;
inline constexpr std::uint32_t kLegacyClientFlags = 0x3fu;
inline constexpr std::uint32_t kClientText = 0x40u;
inline constexpr std::uint32_t kClientFile = 0x80u;
inline constexpr std::uint32_t kClientDesktopGeometry = 0x100u;
inline constexpr std::uint32_t kClientWeakNetwork = 0x200u;
inline constexpr std::uint32_t kClientDynamicResolution = 0x400u;
inline constexpr std::uint32_t kClientChannelCodec = 0x800u;
// Opt-in upgrade of an existing SDR/RTP session. Never a substitute for RTP.
inline constexpr std::uint32_t kClientHdr10 = 0x1000u;
inline constexpr std::uint32_t kClientHdrSwitch = 0x2000u; // tagged RHD1 + VCHK on monitor changes
inline constexpr std::uint32_t kPairedClientFlags =
    kLegacyClientFlags | kClientText | kClientFile | kClientDesktopGeometry |
    kClientWeakNetwork | kClientDynamicResolution | kClientChannelCodec | kClientHdr10 | kClientHdrSwitch;
inline constexpr std::uint32_t kTextMagic = 0x54584554; // TEXT; author 16-byte base header
inline constexpr std::uint32_t kFileMagic = 0x504c4346; // FCLP, not the former RFIL approval format.
inline constexpr std::uint16_t kFileVersion = 1;
inline constexpr std::size_t kFileHeaderSize = 36;
inline constexpr std::string_view kPairedAttribute = "a=x-remoe-paired";
inline constexpr std::string_view kAdaptAttribute = "a=x-remoe-adaptation";
inline constexpr std::string_view kFileAttribute = "a=x-remoe-file";
inline constexpr std::string_view kChannelAttribute = "a=x-remoe-webcodecs";
inline constexpr std::string_view kHdrAttribute = "a=x-remoe-hdr10";
inline constexpr std::string_view kHdrSwitchAttribute = "a=x-remoe-hdr-switch";
inline constexpr std::uint32_t kHdrMagic = 0x31444852; // RHD1
inline constexpr std::uint32_t kHdrCodecs = protocol::kCodecBitAv1 | protocol::kCodecBitH265;
inline constexpr std::uint32_t kFrameHdr10 = 2u; // VCHK (v11); bit 0 remains key frame
inline constexpr std::uint32_t kFrameHdrHevc = 4u;
struct HdrMessage {
    std::uint32_t magic = kHdrMagic;
    std::uint16_t version = kLegacyVersion; // translated only at HostControl
    std::uint16_t size = sizeof(HdrMessage);
    std::uint32_t codecs = 0; // host offer / client single bit / zero in both directions to stop
    std::uint32_t width = 0, height = 0; // encoded, NOT desktop geometry
};
// Tagged clients may request a fresh offer after a transient loss.
inline constexpr std::uint32_t kHdrPause = 0x8000u;
static_assert(sizeof(HdrMessage) == 20);

// Only negotiated peers use the high 16 bits of the codec word for a display round.
inline constexpr std::uint32_t kHdrMask = 0xffffu;
inline constexpr std::uint32_t hdr_round(std::uint32_t word) { return word >> 16; }
inline constexpr std::uint64_t hdr_sequence(std::uint32_t round, std::uint32_t frame) {
    return (std::uint64_t{round} << 32) | frame;
}

// Mutate only the SDP handed to signaling, not the RTC library's description.
// Replace any pre-existing session-level copies while preserving media blocks.
inline void advertise_answer(std::string& sdp, bool file, bool channel_codec,
                             bool hdr10 = false) {
    const auto first_break = sdp.find('\n');
    const std::string_view eol = first_break != std::string::npos && first_break > 0 &&
        sdp[first_break - 1] == '\r' ? "\r\n" : "\n";
    std::size_t pos = 0;
    while (pos < sdp.size()) {
        const auto end = sdp.find('\n', pos);
        const auto next = end == std::string::npos ? sdp.size() : end + 1;
        auto line = std::string_view(sdp).substr(pos,
            (end == std::string::npos ? sdp.size() : end) - pos);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.starts_with("m=")) {
            std::string attributes = "a=x-remoe-paired:12";
            attributes.append(eol);
            attributes.append("a=x-remoe-adaptation:1").append(eol);
            if (channel_codec) attributes.append(kChannelAttribute).append(":1").append(eol);
            if (channel_codec && hdr10) attributes.append(kHdrSwitchAttribute).append(":1").append(eol);
            if (channel_codec && hdr10) attributes.append(kHdrAttribute).append(":1").append(eol);
            if (file) attributes.append("a=x-remoe-file:FCLP").append(eol);
            sdp.insert(pos, attributes);
            return;
        }
        const auto is_attribute = [line](std::string_view name) noexcept {
            return line.starts_with(name) &&
                (line.size() == name.size() || line[name.size()] == ':');
        };
        if (is_attribute(kPairedAttribute) || is_attribute(kFileAttribute) ||
            is_attribute(kAdaptAttribute) || is_attribute(kChannelAttribute) || is_attribute(kHdrAttribute) ||
            is_attribute(kHdrSwitchAttribute)) {
            sdp.erase(pos, next - pos);
        } else {
            pos = next;
        }
    }
}

inline std::uint16_t read_u16(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
    return static_cast<std::uint16_t>(bytes[offset] | (std::uint16_t{bytes[offset + 1]} << 8));
}

inline std::uint32_t read_u32(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
    return std::uint32_t{bytes[offset]} | (std::uint32_t{bytes[offset + 1]} << 8) |
           (std::uint32_t{bytes[offset + 2]} << 16) | (std::uint32_t{bytes[offset + 3]} << 24);
}

inline bool valid_hdr(std::span<const std::uint8_t> bytes, bool from_client, bool tagged = false) noexcept {
    if (bytes.size() != sizeof(HdrMessage) || read_u16(bytes, 6) != sizeof(HdrMessage)) return false;
    const auto word = read_u32(bytes, 8);
    if ((hdr_round(word) != 0) != tagged) return false;
    const auto codecs = word & kHdrMask;
    const auto width = read_u32(bytes, 12), height = read_u32(bytes, 16);
    if (tagged && from_client && codecs == kHdrPause) return !width && !height;
    if (!codecs) return !width && !height;
    return !(codecs & ~kHdrCodecs) && (!from_client || codecs != kHdrCodecs) &&
        width && height && !((width | height) & 1u) && width <= 8192 && height <= 8192;
}

inline void write_version(std::span<std::uint8_t> bytes, std::uint16_t version) noexcept {
    bytes[4] = static_cast<std::uint8_t>(version);
    bytes[5] = static_cast<std::uint8_t>(version >> 8);
}
inline bool valid_file_header(std::span<const std::uint8_t> bytes) noexcept {
    return bytes.size() >= kFileHeaderSize && read_u32(bytes, 0) == kFileMagic &&
           read_u16(bytes, 4) == kFileVersion && read_u16(bytes, 6) == kFileHeaderSize &&
           read_u32(bytes, 32) == bytes.size() - kFileHeaderSize;
}

inline bool retired_unlock(std::span<const std::uint8_t> bytes) noexcept {
    if (bytes.size() < sizeof(std::uint32_t)) return false;
    const auto magic = read_u32(bytes, 0);
    if (magic == protocol::kUnlockCredentialMagic) return true;
    constexpr auto type_offset = offsetof(protocol::InputEvent, type);
    return magic == protocol::kInputMagic && bytes.size() >= type_offset + sizeof(std::uint16_t) &&
           read_u16(bytes, type_offset) == static_cast<std::uint16_t>(protocol::InputType::RequestRemoteUnlock);
}


enum class Kind { Opaque, Config, LegacyControl, Text, File, Hdr };

// Explicit allowlist: WRMS signaling, VCHK video, and opaque/unversioned
// messages must not be interpreted as versioned control packets.
inline Kind classify(std::span<const std::uint8_t> bytes) noexcept {
    if (bytes.size() < 4) return Kind::Opaque;
    switch (read_u32(bytes, 0)) {
    case protocol::kClientConfigMagic: return Kind::Config;
        case kHdrMagic: return Kind::Hdr;
    case protocol::kStreamMagic:
    case protocol::kInputMagic:
    case protocol::kClipboardMagic:
    case protocol::kStreamReadyMagic:
    case protocol::kStreamStatusMagic:
    case protocol::kClockSyncMagic:
    case protocol::kCursorStateMagic:
    case protocol::kTextInputMagic:
    case protocol::kDisplayModesMagic:
    case protocol::kSelectDisplayMagic:
    case protocol::kDisplayTargetsMagic:
    case protocol::kCodecSupportMagic:
    case protocol::kClipboardHistoryMagic:
    case protocol::kUnlockCredentialMagic:
    case protocol::kRemoteUnlockStateMagic: return Kind::LegacyControl;
    case kTextMagic: return Kind::Text;
    case 0x4c494652: // RFIL: reject instead of passing it as an opaque packet.
    case kFileMagic: return Kind::File;
    default: return Kind::Opaque;
    }
}

enum class Result { Pass, Rewrite, Reject, RejectConfig };

struct Negotiated {
    std::uint16_t version = 0;
    std::uint32_t client_flags = 0;
};

// Only the ordered v12 Config can opt a low-latency client into a separate
// codec for VCHK frames. A legacy RTP sender must keep the negotiated track codec.
inline constexpr std::uint32_t kChannelRequirements =
    protocol::kClientLowLatencyVideo | protocol::kClientCodecSelection;

inline std::uint32_t stream_codec(Negotiated session, std::uint32_t client,
                                  std::uint32_t host, std::uint32_t track) noexcept {
    const auto shared = protocol::choose_shared_codec(client, host);
    if (!shared) return 0;
    if (!(session.client_flags & kClientChannelCodec)) return track;
    if (session.version != kPairedVersion ||
        (session.client_flags & kChannelRequirements) != kChannelRequirements ||
        (client & ~protocol::kAllCodecBits)) return 0;
    return shared;
}

class HostControl final {
public:
    explicit HostControl(bool enabled, bool file_enabled = false, bool channel_codec = false,
                         bool hdr10 = false) noexcept
        : enabled_(enabled), file_enabled_(enabled && file_enabled), channel_codec_(enabled && channel_codec),
          hdr10_(channel_codec_ && hdr10) {}

    [[nodiscard]] Negotiated negotiated() const noexcept {
        const auto value = negotiated_.load();
        return {static_cast<std::uint16_t>(value >> 32), static_cast<std::uint32_t>(value)};
    }

    // A v12 result requests rewriting only bytes 4/5 to legacy 11 in the
    // transport-owned buffer. The application still validates each payload.
    [[nodiscard]] Result receive(std::span<const std::uint8_t> bytes) noexcept {
        if (!enabled_) return Result::Pass;
        if (retired_unlock(bytes)) return Result::Reject;
        const auto kind = classify(bytes);
        if (kind == Kind::Opaque) return Result::Pass;
        if (kind == Kind::Config) {
            if (bytes.size() != sizeof(protocol::ClientConfig) ||
                read_u16(bytes, 6) != sizeof(protocol::ClientConfig)) return Result::RejectConfig;
            const auto version = read_u16(bytes, 4);
            if (version != kLegacyVersion && version != kPairedVersion) return Result::RejectConfig;
            const auto flags = read_u32(bytes, offsetof(protocol::ClientConfig, flags));
            const auto mask = version == kPairedVersion ? kPairedClientFlags : kLegacyClientFlags;
            if ((flags & ~mask) != 0 ||
                ((flags & kClientHdrSwitch) && !(flags & kClientHdr10)) ||
                ((flags & kClientHdr10) && (!hdr10_ || !(flags & kClientDesktopGeometry) ||
                    (flags & (kClientChannelCodec | protocol::kClientLowLatencyVideo)))) ||
                ((flags & kClientChannelCodec) && (!channel_codec_ ||
                    (flags & kChannelRequirements) != kChannelRequirements)) ||
                ((flags & kClientDynamicResolution) && !(flags & kClientDesktopGeometry)))
                return Result::RejectConfig;
            const auto desired = (std::uint64_t{version} << 32) | flags;
            // Publish version and first Config flags atomically, before the
            // Config is delivered; duplicate Configs never replace either.
            std::uint64_t unlocked = 0;
            if (!negotiated_.compare_exchange_strong(unlocked, desired)) return Result::RejectConfig;
            return version == kPairedVersion ? Result::Rewrite : Result::Pass;
        }
        const auto [version, flags] = negotiated();
        if (kind == Kind::File) return file_allowed(version, flags, bytes) ? Result::Pass : Result::Reject;
        if (kind == Kind::Hdr && (!(flags & kClientHdr10) ||
            !valid_hdr(bytes, true, (flags & kClientHdrSwitch) != 0))) return Result::Reject;
        if (version == 0 || bytes.size() < 6 || read_u16(bytes, 4) != version) return Result::Reject;
        if (kind == Kind::Text &&
            (version != kPairedVersion || (flags & kClientText) == 0)) return Result::Reject;
        return version == kPairedVersion ? Result::Rewrite : Result::Pass;
    }

    // The host produces old-format messages internally. FCLP is the only
    // outbound exception, and bypasses rewriting on both sides.
    [[nodiscard]] Result send(std::span<const std::uint8_t> bytes) const noexcept {
        if (!enabled_) return Result::Pass;
        const auto kind = classify(bytes);
        if (kind == Kind::Opaque) return Result::Pass;
        const auto [version, flags] = negotiated();
        if (kind == Kind::File) return file_allowed(version, flags, bytes) ? Result::Pass : Result::Reject;
        if (kind == Kind::Hdr && (!(flags & kClientHdr10) ||
            !valid_hdr(bytes, false, (flags & kClientHdrSwitch) != 0))) return Result::Reject;
        if (kind == Kind::Config || kind == Kind::Text || version == 0 ||
            bytes.size() < 6 || read_u16(bytes, 4) != kLegacyVersion) return Result::Reject;
        return version == kPairedVersion ? Result::Rewrite : Result::Pass;
    }

private:
    bool file_allowed(std::uint16_t version, std::uint32_t flags,
                      std::span<const std::uint8_t> bytes) const noexcept {
        return file_enabled_ && version == kPairedVersion && (flags & kClientFile) != 0 &&
            valid_file_header(bytes);
    }

    const bool enabled_;
    const bool file_enabled_;
    const bool channel_codec_;
    const bool hdr10_;
    std::atomic<std::uint64_t> negotiated_{0};
};

} // namespace remoe::paired_wire

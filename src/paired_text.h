#pragma once

#include "protocol.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace remoe::paired_text {

inline constexpr std::uint32_t kCommitMagic = 0x54584554; // "TEXT" in little endian
inline constexpr std::uint32_t kClientFlag = 1u << 6;
inline constexpr std::uint16_t kWireVersion = 12;
inline constexpr std::size_t kCommitHeaderSize = 16;
inline constexpr std::size_t kMaxCommitBytes = 4096;

enum class Disposition { Unchanged, Converted, Drop };

// Final check before desktop dispatch, including when TEXT was not negotiated.
// RTXT permits a backspace-only edit with zero payload.
inline bool valid_edit(const protocol::TextInputHeader& header, std::size_t size) noexcept {
    return header.magic == protocol::kTextInputMagic && header.version == protocol::kVersion &&
           header.header_size == sizeof(header) && header.backspaces <= 4096 &&
           header.payload_size <= protocol::kMaxTextInputSize &&
           size == sizeof(header) + header.payload_size;
}

namespace detail {

inline std::uint16_t u16(std::span<const std::uint8_t> bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(bytes[offset] | (bytes[offset + 1] << 8));
}

inline std::uint32_t u32(std::span<const std::uint8_t> bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
           (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}

inline void put_u32(std::span<std::uint8_t> bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned index = 0; index < 4; ++index) {
        bytes[offset + index] = static_cast<std::uint8_t>(value >> (index * 8));
    }
}

inline bool is_utf8_without_nul(std::span<const std::uint8_t> bytes) {
    for (std::size_t offset = 0; offset < bytes.size();) {
        const auto first = bytes[offset++];
        if (first == 0) return false;
        if (first <= 0x7F) continue;

        std::size_t trailing;
        std::uint8_t min_second = 0x80;
        std::uint8_t max_second = 0xBF;
        if (first >= 0xC2 && first <= 0xDF) {
            trailing = 1;
        } else if (first >= 0xE0 && first <= 0xEF) {
            trailing = 2;
            if (first == 0xE0) min_second = 0xA0; // No overlong encodings.
            if (first == 0xED) max_second = 0x9F; // No encoded surrogates.
        } else if (first >= 0xF0 && first <= 0xF4) {
            trailing = 3;
            if (first == 0xF0) min_second = 0x90;
            if (first == 0xF4) max_second = 0x8F; // At most U+10FFFF.
        } else {
            return false;
        }
        if (trailing > bytes.size() - offset) return false;
        if (bytes[offset] < min_second || bytes[offset] > max_second) return false;
        for (std::size_t index = 1; index < trailing; ++index) {
            if (bytes[offset + index] < 0x80 || bytes[offset + index] > 0xBF) return false;
        }
        offset += trailing;
    }
    return true;
}

} // namespace detail

// One per incoming, reliable ordered control stream. The boundary has already
// checked the wire version and normalized the common version field to 11.
// Always consume Drop here, never fall through to the generic legacy dispatcher.
class Inbound {
public:
    [[nodiscard]] Disposition normalize(std::vector<std::uint8_t>& message,
                                        std::uint16_t wire_version,
                                        std::uint32_t accepted_config_flags) {
        const std::span<const std::uint8_t> bytes(message);
        if (bytes.size() < 4) return Disposition::Unchanged;
        const auto magic = detail::u32(bytes, 0);
        if (magic != kCommitMagic && magic != protocol::kTextInputMagic) {
            return Disposition::Unchanged;
        }

        const bool negotiated = wire_version == kWireVersion &&
                                (accepted_config_flags & kClientFlag) != 0;
        if (!negotiated) {
            return magic == kCommitMagic ? Disposition::Drop : Disposition::Unchanged;
        }

        constexpr auto kLegacyHeaderSize = sizeof(protocol::TextInputHeader);
        if (magic == protocol::kTextInputMagic) {
            if (bytes.size() < kLegacyHeaderSize ||
                detail::u16(bytes, 4) != protocol::kVersion ||
                detail::u16(bytes, 6) != kLegacyHeaderSize ||
                detail::u32(bytes, 8) > 4096 ||
                detail::u32(bytes, 12) > protocol::kMaxTextInputSize ||
                detail::u32(bytes, 12) != bytes.size() - kLegacyHeaderSize) {
                return Disposition::Drop;
            }
            const auto sequence = detail::u32(bytes, 16);
            if (!is_new_sequence(sequence)) return Disposition::Drop;
            last_sequence_ = sequence;
            return Disposition::Unchanged; // Leave the RTXT payload and edit semantics alone.
        }

        if (bytes.size() < kCommitHeaderSize ||
            detail::u16(bytes, 4) != protocol::kVersion ||
            detail::u16(bytes, 6) != kCommitHeaderSize) {
            return Disposition::Drop;
        }
        const auto payload_size = detail::u32(bytes, 8);
        const auto sequence = detail::u32(bytes, 12);
        if (payload_size == 0 || payload_size > kMaxCommitBytes ||
            payload_size != bytes.size() - kCommitHeaderSize ||
            !is_new_sequence(sequence) ||
            !detail::is_utf8_without_nul(bytes.subspan(kCommitHeaderSize))) {
            return Disposition::Drop;
        }

        // Adapt only the header, so the existing RTXT queue/desktop injection owns
        // both forms. Neither decoding nor clipboard/injection belongs at this boundary.
        const auto old_size = message.size();
        message.resize(kLegacyHeaderSize + payload_size);
        std::move_backward(message.begin() + kCommitHeaderSize,
                           message.begin() + old_size, message.end());
        detail::put_u32(message, 0, protocol::kTextInputMagic);
        message[6] = static_cast<std::uint8_t>(kLegacyHeaderSize);
        message[7] = 0;
        detail::put_u32(message, 8, 0); // A pure commit must never delete characters.
        detail::put_u32(message, 12, payload_size);
        detail::put_u32(message, 16, sequence);
        last_sequence_ = sequence;
        return Disposition::Converted;
    }

private:
    bool is_new_sequence(std::uint32_t sequence) const {
        if (!last_sequence_) return true;
        const std::uint32_t delta = sequence - *last_sequence_;
        // Allow counter wrap and skipped sends; do not replay old edits or commits.
        return delta != 0 && delta < 0x80000000u;
    }

    std::optional<std::uint32_t> last_sequence_;
};

} // namespace remoe::paired_text

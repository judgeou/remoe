#include "paired_text.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <stdexcept>
#include <vector>

// Test the Host dispatch check, including the default non-TEXT session.

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

bool accepts_edit(std::span<const std::uint8_t> message) {
    remoe::paired_text::Inbound inbound;
    std::vector<std::uint8_t> frame(message.begin(), message.end());
    if (inbound.normalize(frame, 0, 0) != remoe::paired_text::Disposition::Unchanged ||
        frame.size() < sizeof(remoe::protocol::TextInputHeader)) return false;
    remoe::protocol::TextInputHeader header;
    std::memcpy(&header, frame.data(), sizeof(header));
    return remoe::paired_text::valid_edit(header, frame.size());
}

std::vector<std::uint8_t> make_text_message(std::uint32_t backspaces,
                                            std::string_view payload) {
    remoe::protocol::TextInputHeader header;
    header.magic = remoe::protocol::kTextInputMagic;
    header.version = remoe::protocol::kVersion;
    header.header_size = sizeof(remoe::protocol::TextInputHeader);
    header.backspaces = backspaces;
    header.payload_size = static_cast<std::uint32_t>(payload.size());
    header.sequence = 0;
    std::vector<std::uint8_t> message(sizeof(header) + payload.size());
    std::memcpy(message.data(), &header, sizeof(header));
    if (!payload.empty()) {
        std::memcpy(message.data() + sizeof(header), payload.data(), payload.size());
    }
    return message;
}

} // namespace

int main() {
    try {
        // 1. The regression itself: backspace on an empty box.
        const auto empty_box = make_text_message(1, "");
        require(empty_box.size() == sizeof(remoe::protocol::TextInputHeader),
                "empty-payload message must be exactly the 20-byte header");
        require(accepts_edit(empty_box),
                "a pure-backspace message (backspaces=1, payload_size=0) must NOT be dropped");

        // 2. Several backspaces, still no payload.
        require(accepts_edit(make_text_message(6, "")),
                "a run of backspaces with no payload must not be dropped");

        // 3. Normal text still passes untouched.
        require(accepts_edit(make_text_message(0, "hello")),
                "ordinary text input must still be accepted");
        require(accepts_edit(make_text_message(2, "hi")),
                "text with leading backspaces must still be accepted");

        // 4. The length check the filter keeps must still reject a truncated
        //    message: this is the only thing between a short buffer and a span
        //    that reads past it.
        auto truncated = make_text_message(0, "hello");
        truncated.resize(truncated.size() - 1);
        require(!accepts_edit(truncated),
                "a message shorter than its header claims must still be rejected");

        // 5. A message shorter than the header itself.
        require(!accepts_edit(std::span<const std::uint8_t>(
                    empty_box.data(), sizeof(remoe::protocol::TextInputHeader) - 1)),
                "a message shorter than the header must still be rejected");

        require(!accepts_edit(make_text_message(4097, "")), "excess backspace count");
        auto extra = empty_box;
        extra.push_back(1);
        require(!accepts_edit(extra), "trailing data after declared edit");

        std::cout << "text_input_drain: all checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "text_input_drain FAILED: " << error.what() << "\n";
        return 1;
    }
}

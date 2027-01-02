#pragma once

#include "protocol.h"

namespace remoe::paired {

// The display report also announces unrelated, session-wide capabilities.
// virtual_serving means the VDD policy has claimed a display (g_vdd_intent),
// not merely that the OS lists a virtual output. Screen selection uses SCRN.
// virtual_requestable is the host's current ability to honor a VDD request,
// independent of whether the VDD is already serving.
[[nodiscard]] constexpr std::uint32_t display_modes_flags(
    bool virtual_serving, bool physical_present, bool virtual_requestable) noexcept {
    using namespace protocol;
    std::uint32_t flags = kDisplayModesCursorCompositing | kDisplayModesClipboardHistory |
                          kDisplayModesSecureDesktop;
    if (physical_present) flags |= kDisplayModesPhysicalPresent;
    if (virtual_requestable) flags |= kDisplayModesVirtualRequest;
    if (virtual_serving) flags |= kDisplayModesAdjustable;
    return flags;
}

} // namespace remoe::paired

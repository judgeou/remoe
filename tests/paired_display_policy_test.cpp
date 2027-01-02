#include "paired_display_policy.h"

namespace {
using remoe::paired::display_modes_flags;
using namespace remoe::protocol;

constexpr auto independent = kDisplayModesCursorCompositing | kDisplayModesClipboardHistory |
                             kDisplayModesSecureDesktop;
constexpr auto physical = kDisplayModesPhysicalPresent;
constexpr auto request = kDisplayModesVirtualRequest;
constexpr auto adjustable = kDisplayModesAdjustable;

static_assert(display_modes_flags(false, false, false) == independent);
static_assert(display_modes_flags(false, true, false) == (independent | physical));
static_assert(display_modes_flags(true, false, false) == (independent | adjustable));
static_assert(display_modes_flags(true, true, false) == (independent | physical | adjustable));
static_assert(display_modes_flags(false, false, true) == (independent | request));
static_assert(display_modes_flags(false, true, true) == (independent | physical | request));
static_assert(display_modes_flags(true, false, true) == (independent | request | adjustable));
static_assert(display_modes_flags(true, true, true) == (independent | physical | request | adjustable));
} // namespace

int main() {}

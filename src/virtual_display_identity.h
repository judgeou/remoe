#pragma once

#include <string_view>

namespace remoe::detail {

enum class VddMatch { No, Yes, Unknown };
enum class VddDiscovery { Missing, Unique, Multiple, Ambiguous };
enum class VddState { Unknown, Stopped, Started };

[[nodiscard]] constexpr bool vdd_state_satisfies(VddState state, bool enable) noexcept {
    return state == (enable ? VddState::Started : VddState::Stopped);
}

[[nodiscard]] constexpr wchar_t vdd_ascii_lower(wchar_t ch) noexcept {
    return ch >= L'A' && ch <= L'Z' ? ch + (L'a' - L'A') : ch;
}

[[nodiscard]] constexpr bool vdd_equal(std::wstring_view value,
                                      std::wstring_view expected) noexcept {
    if (value.size() != expected.size()) return false;
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (vdd_ascii_lower(value[i]) != vdd_ascii_lower(expected[i])) return false;
    }
    return true;
}

// Input includes the registry MULTI_SZ terminators. Check the entire list,
// even if a matching ID occurs early: malformed data is not a trusted match.
[[nodiscard]] constexpr VddMatch vdd_hardware_match(std::wstring_view ids) noexcept {
    if (ids.size() == 1 && ids.front() == L'\0') return VddMatch::No;
    if (ids.size() < 2 || ids[ids.size() - 2] != L'\0' || ids.back() != L'\0') {
        return VddMatch::Unknown;
    }
    if (ids.size() == 2) return VddMatch::No;
    ids.remove_suffix(1);
    bool matched = false;
    while (!ids.empty()) {
        const auto end = ids.find(L'\0');
        if (end == 0 || end == std::wstring_view::npos) return VddMatch::Unknown;
        const auto id = ids.substr(0, end);
        matched = matched || vdd_equal(id, L"Root\\MttVDD") || vdd_equal(id, L"MttVDD");
        ids.remove_prefix(end + 1);
    }
    return matched ? VddMatch::Yes : VddMatch::No;
}

// `manufacturer` includes the REG_SZ terminator; empty views represent failed reads.
[[nodiscard]] constexpr VddMatch vdd_device_match(bool display_class,
                                                  std::wstring_view instance,
                                                  std::wstring_view hardware_ids,
                                                  std::wstring_view manufacturer) noexcept {
    if (!display_class ||
        (!instance.empty() && !vdd_equal(instance.substr(0, 5), L"ROOT\\"))) {
        return VddMatch::No;
    }
    const auto hardware = vdd_hardware_match(hardware_ids);
    if (hardware == VddMatch::No) return VddMatch::No;
    const auto end = manufacturer.find(L'\0');
    const bool manufacturer_known = end != std::wstring_view::npos &&
                                    end + 1 == manufacturer.size();
    if (manufacturer_known && !vdd_equal(manufacturer.substr(0, end), L"MikeTheTech")) {
        return VddMatch::No;
    }
    // A definite mismatch above rules this device out even if some other
    // property was unreadable. Otherwise an incomplete identity is ambiguous.
    if (instance.size() <= 5 || hardware == VddMatch::Unknown || !manufacturer_known) {
        return VddMatch::Unknown;
    }
    return VddMatch::Yes;
}

[[nodiscard]] constexpr VddDiscovery observe_vdd_match(VddDiscovery discovery,
                                                        VddMatch match) noexcept {
    if (match == VddMatch::Unknown) return VddDiscovery::Ambiguous;
    if (match == VddMatch::No || discovery == VddDiscovery::Ambiguous) return discovery;
    return discovery == VddDiscovery::Missing ? VddDiscovery::Unique : VddDiscovery::Multiple;
}

} // namespace remoe::detail

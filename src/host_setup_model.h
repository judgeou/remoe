#pragma once

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace remoe::host_setup {
struct Preferences {
    std::wstring signal;
    bool service = false;
    bool manage = true;
    bool audio = true;
};

// signal_url accepts ASCII only. Do not use the Windows process code page.
inline std::string wire_address(const Preferences& p) {
    std::string result;
    for (wchar_t ch : p.signal) result.push_back(static_cast<char>(ch));
    return result;
}

// Managed signaling uses /host on the same origin. A Web site or WSS
// address may be pasted, but never accept an invite, credentials or command flags.
inline std::optional<std::wstring> signal_url(std::wstring text) {
    const auto first = text.find_first_not_of(L" \t");
    if (first == std::wstring::npos || text.size() > 512) return {};
    text = text.substr(first, text.find_last_not_of(L" \t") - first + 1);
    for (auto& ch : text) {
        if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
    }
    if (text.starts_with(L"https://")) text.erase(0, 8);
    else if (text.starts_with(L"wss://")) text.erase(0, 6);
    const auto slash = text.find(L'/');
    if (slash != std::wstring::npos) {
        const auto suffix = text.substr(slash);
        if (suffix != L"/" && suffix != L"/signal") return {};
        text.resize(slash);
    }
    const auto colon = text.find_last_of(L':');
    std::wstring host = text;
    if (colon != std::wstring::npos && !text.ends_with(L"]")) {
        const auto port = text.substr(colon + 1);
        if (port.empty() || port.size() > 5 || port.find_first_not_of(L"0123456789") != port.npos) return {};
        const auto number = std::stoul(port);
        if (!number || number > 65535) return {};
        host.resize(colon);
        text = number == 443 ? host : host + L":" + std::to_wstring(number);
    }
    if (host.empty() || host.size() > 253) return {};
    if (host.starts_with(L"[") && host.ends_with(L"]")) {
        const auto literal = host.substr(1, host.size() - 2);
        if (literal.find_first_not_of(L"abcdef0123456789:.") != literal.npos ||
            std::count(literal.begin(), literal.end(), L':') < 2) return {};
    } else {
        if (host.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789-.") != host.npos ||
            host.front() == L'.' || host.back() == L'.' || host.find(L"..") != host.npos ||
            host.front() == L'-' || host.back() == L'-' || host.find(L".-") != host.npos ||
            host.find(L"-.") != host.npos) return {};
    }
    return L"wss://" + text + L"/signal";
}

inline std::wstring website(const std::wstring& signal) {
    return L"https://" + signal.substr(6, signal.size() - 13) + L"/";
}

// One atomic REG_SZ. Deliberately excludes one-shot installation, credentials and codes.
inline std::wstring encode(const Preferences& p) {
    return std::wstring(p.service ? L"S" : L"M") + (p.manage ? L"1" : L"0") +
           (p.audio ? L"A:" : L"N:") + p.signal;
}
inline std::optional<Preferences> decode(const std::wstring& value) {
    if (value.size() < 4 || (value[0] != L'M' && value[0] != L'S') ||
        (value[1] != L'0' && value[1] != L'1')) return {};
    // Previous versions had no sound preference; only explicit N means off.
    const bool audio = value[2] != L'N';
    const auto separator = value[2] == L':' ? 2u : 3u;
    if (separator == 3 && value[2] != L'N' && value[2] != L'A') return {};
    if (value[separator] != L':') return {};
    const auto raw = value.substr(separator + 1);
    const auto signal = signal_url(raw);
    if (!signal || *signal != raw) return {};
    return Preferences{*signal, value[0] == L'S', value[1] == L'1', audio};
}

inline std::vector<std::wstring> service_arguments(const Preferences& p) {
    std::vector<std::wstring> args{L"--signal-url", p.signal,
        p.manage ? L"--manage-vdd" : L"--no-manage-vdd"};
    if (p.audio) args.emplace_back(L"--enable-system-audio");
    return args;
}

// Existing services may carry encoder, display or clipboard arguments not shown here.
inline std::optional<std::vector<std::wstring>> updated_arguments(
        const Preferences& p, const std::vector<std::wstring>& existing) {
    auto args = service_arguments(p);
    bool has_signal = false;
    for (std::size_t i = 0; i < existing.size(); ++i) {
        const auto& arg = existing[i];
        if (arg == L"--signal-url") {
            if (has_signal || ++i == existing.size() || !signal_url(existing[i])) return {};
            has_signal = true;
        } else if (arg == L"--direct" || arg == L"--legacy-invite" || arg == L"--repair" ||
                   arg == L"--service" || arg == L"--system-worker") {
            return {};
        } else if (arg != L"--manage-vdd" && arg != L"--no-manage-vdd" &&
                   arg != L"--enable-system-audio") {
            args.push_back(arg);
        }
    }
    if (!has_signal) return {};
    return args;
}

inline const wchar_t* primary_action(bool installed, bool active, bool service) {
    if (!service) return installed ? L"切换为手动启动" : L"启动";
    if (!installed) return L"安装并启动";
    return active ? L"保存并重启服务" : L"保存并启动";
}

inline bool compatible(const Preferences& saved, const Preferences& requested, bool paired) {
    return !paired || saved.signal.empty() || saved.signal == requested.signal;
}
} // namespace remoe::host_setup

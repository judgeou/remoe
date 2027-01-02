#pragma once

#include <Windows.h>
#include <WtsApi32.h>
#include <optional>
#include <span>

namespace remoe::service_session {

// Before the first sign-in only the physical console may be Connected. Never
// move an existing worker to a transient Connected session during handover.
inline std::optional<DWORD> select_target(std::span<const WTS_SESSION_INFOW> sessions,
                                          DWORD console, bool has_worker) noexcept {
    std::optional<DWORD> fallback;
    for (const auto& session : sessions) {
        if (!session.SessionId || session.SessionId == 0xFFFFFFFFu) continue;
        if (session.SessionId == console && (session.State == WTSActive ||
            (!has_worker && session.State == WTSConnected))) {
            return session.SessionId;
        }
        if (session.State == WTSActive && !fallback) fallback = session.SessionId;
    }
    return fallback;
}

// WTS may not send another notification when the boot console becomes ready.
constexpr DWORD wait_ms(bool has_worker, bool checking_absence) noexcept {
    if (!has_worker) return 1000u;
    return checking_absence ? 2000u : INFINITE;
}

} // namespace remoe::service_session

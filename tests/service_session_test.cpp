#include "service_session.h"

#include <iostream>

int main() {
    using namespace remoe::service_session;
    static_assert(wait_ms(false, false) == 1000);
    static_assert(wait_ms(true, false) == INFINITE);
    static_assert(wait_ms(true, true) == 2000);
    WTS_SESSION_INFOW sessions[] = {
        {0, nullptr, WTSActive}, {2, nullptr, WTSConnected}, {1, nullptr, WTSInit},
    };
    auto check = [&](DWORD console, bool running, std::optional<DWORD> expected, const char* phase) {
        if (select_target(sessions, console, running) == expected) return true;
        std::cerr << "Wrong target: " << phase << "\n";
        return false;
    };
    if (select_target({}, 1, false) ||
        !check(1, false, {}, "console not ready") ||
        !check(0xFFFFFFFFu, false, {}, "no attached console")) return 1;
    sessions[2].State = WTSConnected;
    if (!check(1, false, 1, "first sign-in without a logon event") ||
        !check(1, true, {}, "do not displace a running worker")) return 1;
    sessions[1].State = WTSActive;
    if (!check(1, false, 1, "prefer boot console") ||
        !check(0xFFFFFFFFu, false, 2, "active fallback")) return 1;
    sessions[2].State = WTSActive;
    if (!check(1, true, 1, "signed in on the same console")) return 1;
    sessions[2].State = WTSDisconnected;
    return check(1, false, 2, "skip disconnected session") ? 0 : 1;
}

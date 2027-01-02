// Covers VirtualDisplayManager::decide_action(), the policy behind --manage-vdd.
//
// This policy has flapped twice, from the same root cause, and the cases below
// exist to stop a third time.
//
// Root cause: an attached-output count taken from DXGI includes the VIRTUAL
// DISPLAY ITSELF once it is up. Any rule of the form "another display is
// serving, so the virtual display is redundant" therefore has to subtract it,
// and the first two revisions did not.
//
//   * Revision 1 enabled on `capture_starved` but disabled on `attached > 1`,
//     and read the virtual display's own output as "a real monitor came back".
//   * Revision 2 (0.7.11) fixed that by keying both directions on
//     `capture_starved`, but still disabled on `attached > 0`. With the virtual
//     display up, attached is at least 1 - it is the virtual display - so the
//     disable branch fired the moment frames started flowing. Measured
//     2026-09-27 with the monitor switched off: enable (nothing attached) ->
//     capture rebuilt output=0 1920x1080 (the virtual display) -> frames flow ->
//     disable -> starve -> enable, about every 30 seconds. The operator saw the
//     picture coming and going.
//
// The fix has two parts, both pinned here:
//   1. ask about the OTHER displays (`attached - 1` while the virtual display is
//      up), never the raw count;
//   2. require that one of them APPEARED - more than the count seen while the
//      virtual display was down - because a powered-off panel whose cable is
//      still plugged in keeps its output attached, and "frames are flowing"
//      cannot tell that case apart either.
//
// Pure logic, no desktop required, so it runs anywhere.

#include "virtual_display.h"
#include "virtual_display_identity.h"

#include <cstdio>
#include <string>

namespace {

int g_failures = 0;

void expect(bool condition, const std::string& what) {
    if (condition) {
        std::printf("  ok   %s\n", what.c_str());
        return;
    }
    std::printf("  FAIL %s\n", what.c_str());
    ++g_failures;
}

using remoe::VirtualDisplayManager;
using Action = VirtualDisplayManager::DisplayAction;

using remoe::detail::VddDiscovery;
using remoe::detail::VddMatch;
using remoe::detail::VddState;
using remoe::detail::observe_vdd_match;
using remoe::detail::vdd_device_match;
using remoe::detail::vdd_hardware_match;
using remoe::detail::vdd_state_satisfies;

// Include the literal's final NUL, as in the actual registry property.
// MULTI_SZ fixtures specify each entry's terminator explicitly.
template <std::size_t N>
constexpr std::wstring_view registry_value(const wchar_t (&value)[N]) {
    return {value, N};
}

constexpr auto root_display = L"rOoT\\DISPLAY\\0081";
constexpr auto mike = registry_value(L"MikeTheTech");
constexpr auto mtt = registry_value(L"root\\MtTvDd\0");
constexpr auto bare_mtt = registry_value(L"different-id\0MTTVDD\0");

static_assert(vdd_device_match(true, root_display, mtt, mike) == VddMatch::Yes);
static_assert(vdd_device_match(true, L"ROOT\\DISPLAY\\0000", bare_mtt,
                               registry_value(L"mIKETHETECH")) == VddMatch::Yes);
static_assert(vdd_device_match(false, root_display, mtt, mike) == VddMatch::No);
static_assert(vdd_device_match(true, L"PCI\\DISPLAY\\0081", mtt, mike) == VddMatch::No);
static_assert(vdd_device_match(true, L"ROOTED\\DISPLAY\\0081", mtt, mike) == VddMatch::No);
static_assert(vdd_device_match(true, root_display, mtt,
                               registry_value(L"Other Vendor")) == VddMatch::No);
static_assert(vdd_device_match(true, root_display, registry_value(L"ROOT\\Other\0"),
                               mike) == VddMatch::No);
static_assert(vdd_hardware_match(registry_value(L"Root\\MttVDD2\0MttVDD-variant\0")) ==
              VddMatch::No);
static_assert(vdd_hardware_match(registry_value(L"Root\\MttVDD\\0081\0")) == VddMatch::No);
static_assert(vdd_hardware_match(registry_value(L"MttVDD\0Root\\MttVDD\0")) == VddMatch::Yes);
static_assert(vdd_hardware_match(registry_value(L"")) == VddMatch::No);
static_assert(vdd_hardware_match(registry_value(L"\0")) == VddMatch::No);
static_assert(vdd_hardware_match(registry_value(L"MttVDD")) == VddMatch::Unknown);
static_assert(vdd_hardware_match(registry_value(L"MttVDD\0\0Other\0")) == VddMatch::Unknown);
static_assert(vdd_device_match(true, {}, mtt, mike) == VddMatch::Unknown);
static_assert(vdd_device_match(true, root_display, {}, mike) == VddMatch::Unknown);
static_assert(vdd_device_match(true, root_display, mtt, {}) == VddMatch::Unknown);
static_assert(vdd_device_match(true, root_display, mtt, registry_value(L"MikeTheTech\0Other")) ==
              VddMatch::Unknown);
static_assert(vdd_device_match(true, root_display, {}, registry_value(L"Other Vendor")) ==
              VddMatch::No);

constexpr auto missing = observe_vdd_match(VddDiscovery::Missing, VddMatch::No);
constexpr auto unique = observe_vdd_match(missing, VddMatch::Yes);
constexpr auto multiple = observe_vdd_match(unique, VddMatch::Yes);
constexpr auto ambiguous = observe_vdd_match(unique, VddMatch::Unknown);
static_assert(missing == VddDiscovery::Missing);
static_assert(unique == VddDiscovery::Unique);
static_assert(multiple == VddDiscovery::Multiple);
static_assert(ambiguous == VddDiscovery::Ambiguous);
static_assert(observe_vdd_match(unique, VddMatch::No) == VddDiscovery::Unique);
static_assert(observe_vdd_match(multiple, VddMatch::No) == VddDiscovery::Multiple);
static_assert(observe_vdd_match(ambiguous, VddMatch::Yes) == VddDiscovery::Ambiguous);

static_assert(vdd_state_satisfies(VddState::Started, true));
static_assert(!vdd_state_satisfies(VddState::Started, false));
static_assert(vdd_state_satisfies(VddState::Stopped, false));
static_assert(!vdd_state_satisfies(VddState::Stopped, true));
static_assert(!vdd_state_satisfies(VddState::Unknown, false));
static_assert(!vdd_state_satisfies(VddState::Unknown, true));

std::string action_name(Action action) {
    switch (action) {
    case Action::Enable: return "Enable";
    case Action::Disable: return "Disable";
    case Action::None: return "None";
    }
    return "?";
}

// ★ 0.7.20: the "usable count seen while the virtual display was down" argument is
// gone - `has_monitor` answers "is that panel really there" properly, and the
// count test made the virtual display impossible to remove once the capture had
// starved with every display present (see decide_action() in virtual_display.cpp).
Action decide(std::uint32_t usable, bool virtual_up, bool capture_starved) {
    return VirtualDisplayManager::decide_action(usable, virtual_up, capture_starved);
}

void check(Action actual, Action expected, const std::string& what) {
    expect(actual == expected,
           what + " -> " + action_name(actual) + " (want " + action_name(expected) + ")");
}

} // namespace

int main() {
    std::printf("virtual display decision\n");

    // ---- The monitor is switched off but its cable is still plugged in. ----
    // One output still reported attached, the capture has produced nothing for
    // long enough: the virtual display must come up.
    check(decide(/*attached=*/1, /*virtual_up=*/false, /*starved=*/true),
          Action::Enable, "attached but starved (monitor powered off, cable in)");

    // ★★ Nothing is attached, but the capture has not been starved long enough
    // yet. This must NOT enable eagerly.
    //
    // An earlier revision returned Enable here so a headless boot would not
    // wait for the starvation timer. Measured 2026-09-27: switching a monitor's
    // power off makes DXGI report zero outputs for a moment, so that shortcut
    // fired the device change the instant the user pressed the button - while
    // the device stack was still busy with the monitor change. The headless
    // boot is covered instead by letting the starvation timer run: with nothing
    // attached acquire() never succeeds, so it fires on its own.
    check(decide(0, false, /*starved=*/false), Action::None,
          "nothing attached yet: wait for the starvation timer");
    check(decide(0, false, true), Action::Enable, "nothing attached and starved");
    check(decide(0, true, false), Action::None,
          "nothing attached but the virtual display is already up");
    check(decide(0, true, true), Action::None, "nothing attached, up, still starved");

    // ---- ★ The no-flap cases. Once the virtual display is up and the capture
    // is still starved, the policy must leave it alone. The output count is
    // higher now (the virtual display counts as attached) and it may keep
    // climbing as the device enumerates; none of that means frames are flowing.
    check(decide(1, /*virtual_up=*/true, /*starved=*/true), Action::None,
          "up and still starved, one output (must not flap)");
    check(decide(2, true, true), Action::None,
          "up and still starved, two outputs (must not flap)");
    check(decide(3, true, true), Action::None,
          "up and still starved, three outputs (must not flap)");

    // ---- A healthy machine: frames are arriving. ----
    check(decide(1, false, false), Action::None, "one monitor attached and feeding frames");
    check(decide(2, false, false), Action::None, "two monitors attached and feeding frames");

    // ---- ★★★ The 0.7.11 regression. ----
    // Monitor off, so the virtual display was brought up with nothing attached
    // (`when=0`). It is now the only output there is, and it is the one the
    // capture is reading, so frames flow. 0.7.11 read that as "a physical
    // monitor is serving" and switched it off, which starved the capture again.
    check(decide(/*attached=*/1, /*virtual_up=*/true, /*starved=*/false),
          Action::None, "the only output is the virtual display itself (must not flap)");

    // ---- ★★ The genuine disable: a real monitor came back. ----
    // It was off (when=0); turning it on adds an output, so with the virtual
    // display up the count is 2 and one of them is not the virtual display.
    check(decide(2, true, /*starved=*/false), Action::Disable,
          "a monitor came back while the virtual display was up");
    check(decide(3, true, false), Action::Disable,
          "two monitors came back while the virtual display was up");

    // ---- ★★ The other frozen case: the panel is attached but dead. ----
    // ★★ 0.7.20 regression case. This used to assert `None`, on the theory that
    // "the panel is attached but dead, so taking the virtual display down here is
    // exactly the 30-second loop". Two things changed that:
    //
    //  * `usable` now counts only outputs carrying a monitor device, so a panel
    //    whose power is off does NOT count. `usable == 2` therefore means the
    //    virtual display plus one screen somebody can actually see - there is no
    //    "attached but dead" reading of it any more;
    //  * the flap cannot come back that way anyway: with only the virtual display
    //    left `others` is 0, so nothing asks for it to be taken down.
    //
    // The case that DID break on the old rule (measured 2026-09-27 15:16/15:17):
    // the capture fails with a real error while both displays are present, the
    // starvation rule enables the virtual display, and the old count test then
    // refused to ever take it down again - the user's "开着屏幕 host 不会自动关
    // 虚拟屏". Disabling here is the fix.
    check(decide(2, true, /*starved=*/false), Action::Disable,
          "capture starved earlier with both displays present: still comes back down");
    // A second real screen appearing is a new display, so this one does disable.
    check(decide(3, true, false), Action::Disable,
          "a second real display appeared while the virtual display was up");
    // And a healthy machine with the virtual display already down: nothing to do.
    check(decide(2, false, false), Action::None,
          "two monitors, frames flowing, virtual display down");

    // ★ The false-positive guard. A resolution change produces a few failed
    // acquires, so a starved flag can be set briefly while the desktop is
    // perfectly usable. It must NOT start the virtual display while the virtual
    // display is already down - otherwise every resolution change widens the
    // desktop onto a phantom monitor.
    //
    // (This is the same input as the first case, which is deliberate: the two
    // cannot be told apart from these signals alone. The distinction is made by
    // kCaptureStarvedAfter in the session loop, which only reports starved
    // after a sustained absence of frames - see main.cpp.)
    check(decide(1, false, true), Action::Enable,
          "starved with a monitor attached is still an enable (see note)");

    // ---- ★★★ 0.8.8: 没有客户端连接时的策略 —— 只关，不开。----
    //
    // The idle watchdog (apply_idle_virtual_display_policy in main.cpp) reuses
    // decide_action() with `no_usable_display` pinned to false, which is how it
    // expresses "never enable". That is a contract, not an implementation
    // detail: the whole point of the design is that the virtual display is only
    // ever started by a session, so a physical monitor appearing while the host
    // sits idle must take the virtual display down - and "nothing is attached"
    // must never bring it up.
    //
    // Reported 2026-09-30: with no client connected, switching the physical
    // monitor's power on left the virtual display in place, because nothing
    // polled the policy at all outside a session. The cases below are the two
    // halves of the fix.
    const auto idle = [](std::uint32_t usable, bool virtual_up) {
        return VirtualDisplayManager::decide_action(usable, virtual_up,
                                                    /*no_usable_display=*/false);
    };
    check(idle(0, false), Action::None,
          "idle: nothing attached - must NOT enable (only a session may)");
    check(idle(0, true), Action::None,
          "idle: only the virtual display is left - leave it alone");
    check(idle(1, false), Action::None, "idle: a monitor is attached, nothing to do");
    check(idle(1, true), Action::None,
          "idle: the virtual display is the only usable output (must not flap)");
    check(idle(2, true), Action::Disable,
          "idle: the physical monitor came back while no session needs the virtual one");
    check(idle(3, true), Action::Disable,
          "idle: two physical monitors came back while no session needs the virtual one");

    // ---- ★★★ 0.8.10: 客户端请求"保持虚拟屏开启"的**完整**语义。----
    //
    // ★★ These cases exist because 0.8.9 shipped only HALF of it, and half of it looks like
    // "the button does nothing" - no error, nothing logged as wrong. Measured 2026-09-30 19:38:
    //
    //   19:38:31.221 virtual display: client asked to keep it up for this session   <- arrived
    //   (every 2s after) [session] virtual display keep disabled (...)               <- nothing
    //
    // The missing half: with a physical monitor attached the virtual display is DOWN, and
    // decide_action() only ever enables for `no_usable_display` - which is false in exactly the
    // case the request exists for. So suppressing the disable was not enough; the request has to
    // bring the display up as well.
    const auto requested = [](Action policy, bool virtual_up, bool wants) {
        return VirtualDisplayManager::apply_client_request(policy, virtual_up, wants);
    };

    // The half that was missing, spelled out as the real inputs: two usable displays, the virtual
    // one down, so the policy's own answer is None and the request must turn it into Enable.
    check(requested(decide(/*usable=*/2, /*virtual_up=*/false, /*starved=*/false),
                    /*virtual_up=*/false, /*wants=*/true),
          Action::Enable,
          "client request: a monitor is attached and the virtual display is down - must enable");
    check(requested(Action::None, false, true), Action::Enable,
          "client request: the policy's None becomes an enable");
    check(requested(Action::Enable, false, true), Action::Enable,
          "client request: an enable the policy already wanted stays one");

    // The half 0.8.9 did implement: up + a monitor coming back must not take it down.
    check(requested(Action::Disable, /*virtual_up=*/true, true), Action::None,
          "client request: hold the virtual display up when a monitor comes back");
    check(requested(Action::None, true, true), Action::None,
          "client request: while it is up there is nothing to do");
    check(requested(Action::Enable, true, true), Action::None,
          "client request: an enable while already up is not an action");

    // ★ Without a request NOTHING changes - that is the whole of the automatic policy, and a
    // regression here would silently disable --manage-vdd.
    check(requested(Action::Disable, true, false), Action::Disable,
          "no request: a disable goes through");
    check(requested(Action::None, false, false), Action::None, "no request: a no-op stays a no-op");
    check(requested(Action::Enable, false, false), Action::Enable,
          "no request: an enable goes through");

    // ---- Wording. This is what an operator reads in the log, so pin the
    // reasons apart: they call for different follow-ups. ----
    expect(std::string(remoe::describe_display_action(Action::Enable, 0, false, false)) ==
               "enable (no usable display)",
           "describe: no usable display");
    expect(std::string(remoe::describe_display_action(Action::Enable, 0, false, true)) ==
               "enable (no usable display)",
           "describe: no usable display wins over the starved wording");
    expect(std::string(remoe::describe_display_action(Action::Enable, 1, false, true)) ==
               "enable (capture is starved with 1 usable display(s) still present)",
           "describe: starved with displays present, names the count");
    expect(std::string(remoe::describe_display_action(Action::Disable, 2, true, false)) ==
               "disable (the capture is healthy and a physical monitor is serving)",
           "describe: disable only when the capture is healthy");
    expect(std::string(remoe::describe_display_action(Action::None, 1, false, false)) ==
               "keep disabled (a physical monitor is attached and the capture is healthy)",
           "describe: healthy machine");
    expect(std::string(remoe::describe_display_action(Action::None, 0, false, false)) ==
               "keep disabled (no usable display yet, waiting for the starvation timer)",
           "describe: no usable display yet");
    expect(std::string(remoe::describe_display_action(Action::None, 3, true, true)) ==
               "keep enabled (no new display has appeared since it came up)",
           "describe: held up, no new display appeared");
    // ★ The wording must not call the virtual display a physical monitor. With
    // it up, `attached == 1` means "only the virtual display is left", and that
    // is the sentence an operator needs to see when the flap is happening.
    expect(std::string(remoe::describe_display_action(Action::None, 1, true, false)) ==
               "keep enabled (it is the only display left)",
           "describe: only the virtual display is left");
    expect(std::string(remoe::describe_display_action(Action::None, 2, true, false)) ==
               "keep enabled (no new display has appeared since it came up)",
           "describe: the frozen case is named as such");

    if (g_failures == 0) {
        std::printf("all virtual display decision checks passed\n");
        return 0;
    }
    std::printf("%d check(s) failed\n", g_failures);
    return 1;
}

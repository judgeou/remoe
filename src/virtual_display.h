#pragma once

#include <cstdint>
#include <iosfwd>
#include <string>

namespace remoe {

// Presence of a usable display, and control over the MikeTheTech virtual
// display driver (VDD). Device instance numbers are assigned by Windows and
// are not part of the driver identity.
//
// Why this exists
// ---------------
// The VDD keeps a headless machine renderable: with no monitor attached Windows
// has nothing to compose a desktop for, so capture returns nothing and a remote
// viewer sees a black screen. The driver is therefore kept started while no
// physical display is attached.
//
// The catch is that an always-on virtual display widens the desktop, which
// pushes windows onto a monitor that is not physically there. The host only
// wants the VDD up while it is actually needed: enabled when no physical display
// is attached, disabled when one is.
//
// Scope and limits (see the design notes for the full comparison):
//   * The device is started and stopped with the display class installer
//     (SetupDiSetClassInstallParams + SetupDiCallClassInstaller,
//     DIF_PROPERTYCHANGE + DICS_ENABLE/DICS_DISABLE), the same call Device
//     Manager makes. It needs administrator rights; without them every call
//     here fails cleanly and the host keeps capturing whatever is present.
//     An earlier version shelled out to pnputil and capped it with a kill -
//     see set_device_state() in the .cpp for why that was abandoned.
//   * A device start/stop takes one to three seconds, and the resulting
//     WM_DISPLAYCHANGE may make the phone reconnect once. The capture-recovery
//     guard in the session loop is what makes that survivable.
//   * Detection counts display *outputs*, not GPUs, and not "is the monitor
//     powered on". Turning a monitor's power off without unplugging it can leave
//     its output attached, so the host may still see a display - the case that
//     motivates the CCD approach described in the design notes.
class VirtualDisplayManager {
public:
    // How many display outputs a person could actually look at right now.
    //
    // Counts DXGI outputs that are both attached AND carrying a monitor device.
    //
    // ★ This - not "is a PCI display adapter present" and not the bare attached
    // count - is what decides whether the machine has a screen to capture. Two
    // earlier definitions were both wrong in the same direction:
    //   * matching the PCI\ instance prefix enumerated the *GPU*, which stays
    //     started with nothing plugged in, so the virtual display never came up;
    //   * counting `attached` outputs alone counted a panel that had been
    //     switched off, because its output lingers in a fallback mode. That one
    //     mattered a lot: the fallback desktop still composites, so the capture
    //     keeps producing frames, so nothing ever looks starved and the virtual
    //     display was never started (reported by the user on 0.7.15, with the
    //     panel off and \\.\DISPLAY1 sitting at 1920x1080 with no monitor).
    //
    // A virtual display does carry a monitor device, so it counts here like any
    // other screen. See DisplayOutput::has_monitor.
    [[nodiscard]] static std::uint32_t usable_display_count();

    // True when exactly one present Display-class Root device matches the supported
    // hardware ID and manufacturer, even if stopped. This does not test elevation
    // or install anything. Missing, duplicate, or ambiguous identities are unavailable.
    [[nodiscard]] static bool installed();

    // True when the uniquely identified device is started.
    [[nodiscard]] static bool virtual_display_present();

    // True when the process token is elevated. Only an elevated process can
    // change the device state.
    [[nodiscard]] static bool can_manage();

    // Start or stop the unique supported virtual display. Success requires a known
    // device state matching the request. `error` receives a reason on failure.
    static bool enable(std::string& error);
    static bool disable(std::string& error);

    // Prints every display-class device SetupAPI reports, with its instance id
    // and whether it is started. Diagnostic only, used by --list-displays: when
    // the presence checks below disagree with what is on screen, this is what
    // shows which instance id the predicates failed to match.
    static void dump_devices(std::ostream& out);

    // What --manage-vdd should do given what the host currently observes.
    //
    // ★ Split out of main.cpp so the decision can be tested without a desktop.
    //
    // `usable_displays` counts attached display OUTPUTS, and while the virtual
    // display is up ONE OF THEM IS THE VIRTUAL DISPLAY ITSELF. That single fact
    // is what every "is another display serving?" rule here has to subtract,
    // and forgetting it is how this policy flapped (twice).
    //
    // (The count observed while it was down used to be a parameter here too. It
    // was removed in 0.7.20: `has_monitor` answers "is that panel really there"
    // properly, and the count test made the virtual display impossible to remove
    // after a capture-starved enable. See the note in virtual_display.cpp.)
    //    is the one being captured"
    // which the plain count cannot tell apart, because a powered-off panel with
    // its cable still in keeps its output attached on this machine.
    //
    // The inputs are deliberately separate rather than folded into one "should
    // we enable" flag: the log line has to say WHICH reason fired so the next
    // person can tell "nothing attached" from "attached but dead".
    //
    // `no_usable_display` is the host's observation that there is no screen
    // anybody could look at (see usable_display_count()). ★★ It is the ONLY
    // input besides the count: the frame clock used to be here too and was
    // removed in 0.7.21 - see decide_action() in virtual_display.cpp.
    // captured for kCaptureStarvedAfter, and it is the only signal that
    // survives a powered-off panel.
    enum class DisplayAction {
        None,     // leave the device as it is
        Enable,   // start the virtual display
        Disable,  // stop the virtual display
    };

    [[nodiscard]] static DisplayAction decide_action(std::uint32_t usable_displays,
                                                     bool virtual_up,
                                                     bool no_usable_display);

    // ★★★ 0.8.10 — what a client's "keep the virtual display up" request means, laid on top
    // of the policy's own answer.
    //
    // ★★ This is a separate, testable function because getting it HALF right is exactly what
    // 0.8.9 shipped, and half right looks like "the button does nothing" - the worst kind of
    // failure, because nothing errors and nothing is logged as wrong:
    //
    //   * "do not take it down" is only one half. A host with a physical monitor attached has
    //     the virtual display **down** (that is the whole point of --manage-vdd), so the request
    //     has to **bring it up** as well. Suppressing the disable on its own left the policy
    //     answering `None` every two seconds. Measured 2026-09-30 19:38: the request arrived and
    //     was logged ("client asked to keep it up for this session"), and then nothing happened
    //     for the rest of the session.
    //   * once it IS up, the request really is just a suppression: a physical monitor appearing
    //     must not end the virtual screen this session asked for.
    //
    // The request therefore means one thing - **"my state must be up"** - reached from either
    // direction, and it outranks the policy. It never means "bring it down".
    //
    // `virtual_up` is passed separately rather than read from the action because the two
    // directions need different answers from the same state: up + policy says Disable is a
    // suppression, down is an enable.
    [[nodiscard]] static DisplayAction apply_client_request(DisplayAction policy_action,
                                                            bool virtual_up,
                                                            bool client_keeps_virtual_display);
};

// Human-readable form of decide_action(), for the capture log. Returns a
// std::string rather than a literal because one branch names the number of
// outputs Windows still claims to have attached.
[[nodiscard]] std::string describe_display_action(VirtualDisplayManager::DisplayAction action,
                                                  std::uint32_t usable_displays,
                                                  bool virtual_up, bool no_usable_display);

} // namespace remoe

#if defined(REMOE_CPU_CAPTURE_HOST)
#include "gdi_capture.h"
#else
#include "desktop_capture.h"
#include "capture_fast_retry.h"
#endif
#if defined(REMOE_X264_HOST)
#include "x264_encoder.h"
#elif defined(REMOE_GDI_AV1_HOST)
#include "cpu_av1_encoder.h"
#else
#include "video_encoder.h"
#endif
#include "adaptive_stream_controller.h"
#include "paired_link_liveness.h"
#include "paired_encoder_recovery.h"
#include "paired_resolution.h"
#include "paired_display_policy.h"
#include "clipboard.h"
#include "encoded_video_frame.h"
#include "host_identity.h"
#include "host_setup.h"
#if defined(REMOE_HOST_PANEL) || defined(REMOE_ENABLE_PAIRED_DIRECT)
#include "paired_host_panel.h"
#endif
#if defined(REMOE_HOST_PANEL)
#include "physical_target.h"
#endif
#if defined(REMOE_ENABLE_PAIRED_DIRECT)
#include "direct_connection.h"
#endif
#include "protocol.h"
#include "paired_text.h"
#include "paired_wire.h"
#include "paired_hdr10.h"
#include "native_file_session.h"
#include "user_file_clipboard.h"
static_assert(remoe::paired_wire::kFileMagic == remoe::kFileClipboardMagic);
static_assert(remoe::paired_wire::kFileHeaderSize == sizeof(remoe::FileClipboardHeader));
#include "secure_desktop.h"
#include "input_desktop_thread.h"
#include "vhid_keyboard.h"
// ★ Automatic tscon: when an RDP client logs on to a locked PC, move that session back to the
//   physical console automatically (the one step of the unlock chain worth automating).
#include "auto_tscon.h"
#include "display_enum.h"
#include "virtual_display.h"
#include "webrtc_websocket_signaling.h"
#include "windows_service.h"

#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
#include "windows_audio.h"
#endif

#include <Windows.h>
#include <dxgi1_2.h>
#include <netfw.h>
#include <objbase.h>
#include <oleauto.h>
#include <shellapi.h>
#include <UserEnv.h>
#include <wtsapi32.h>
#include <wrl/client.h>

#if !defined(REMOE_X264_HOST)
#include <NvEncoder/NvEncoder.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
std::atomic_bool g_running{true};

bool encoder_session_failed(const std::exception& error) {
    if (remoe::paired_encoder_recovery::is_session_failure(error)) return true;
#if !defined(REMOE_X264_HOST)
    const auto* nvenc_error = dynamic_cast<const NVENCException*>(&error);
    if (!nvenc_error) return false;
    switch (nvenc_error->getErrorCode()) {
    case NV_ENC_ERR_NO_ENCODE_DEVICE:
    case NV_ENC_ERR_DEVICE_NOT_EXIST:
    case NV_ENC_ERR_ENCODER_NOT_INITIALIZED:
    case NV_ENC_ERR_GENERIC:
        return true;
    default:
        // Unsupported/invalid parameters, busy and other errors do not
        // warrant recreating the same session.
        return false;
    }
#else
    return false;
#endif
}

// Wall-clock milliseconds for clipboard-history timestamps. steady_clock is right for the
// capture loop but useless here: the panel shows "copied at ...", and a host restart would reset a
// monotonic clock to roughly zero.
std::uint64_t clipboard_now_ms() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}
constexpr wchar_t kFirewallRuleName[] = L"remoe host WebRTC UDP";
constexpr long kFirewallProfiles = NET_FW_PROFILE2_DOMAIN |
                                   NET_FW_PROFILE2_PRIVATE |
                                   NET_FW_PROFILE2_PUBLIC;

// How long capture may be held back by a congested video pacer before one frame is taken anyway.
//
// The pacer backlog check exists so the loop stops feeding frames faster than the link drains. But a
// backlog that never clears would otherwise stop capture for the whole session, leaving the client on
// a frozen frame — see the comment at the check in the session loop.
constexpr auto kMaxStarvedCapture = std::chrono::seconds(2);

// Capture-recovery backoff after acquire() fails (a display switch, a monitor
// going away, or a transient BitBlt/DuplicateOutput failure).
//
// kCaptureBackoffBase is doubled once per consecutive failure and clamped to
// kMaxCaptureBackoff, so a brief hiccup costs ~100ms while a display that is
// gone for good settles into a steady 2s retry instead of spinning the loop.
// kCaptureRebuildEveryN decides how often a rebuild is attempted while failing;
// rebuilding on every retry would repeatedly recreate the GDI surfaces during a
// flapping display for no benefit.
constexpr auto kCaptureBackoffBase = std::chrono::milliseconds(100);
constexpr auto kMaxCaptureBackoff = std::chrono::milliseconds(2000);
constexpr unsigned kCaptureRebuildEveryN = 5;
constexpr unsigned kCaptureFailureLogEveryN = 10;
// After a successful rebuild the display topology is often still settling:
// turning a monitor off makes Windows re-arrange the desktop in several steps,
// and every step invalidates the duplication again. Rebuilding as fast as
// possible then turns into a storm - the log filled with hundreds of
// "DuplicateOutput failed (0x80070057)" lines in two seconds, and each retry
// left the session without a frame, which the client reports as a disconnect.
// Hold off for this long after any rebuild, and swallow the failures in the
// meantime instead of counting them, so a topology change costs one rebuild
// rather than dozens.
constexpr auto kCaptureRebuildHoldoff = std::chrono::milliseconds(1500);
// How many consecutive capture failures mean "there is genuinely nothing left to
// capture" rather than "the desktop is mid-change".
//
// ★ This exists because a monitor whose POWER is switched off but whose cable
// is still plugged in cannot be detected from DXGI's attached flag: the GPU has
// no way to know the panel stopped listening, so DXGI keeps reporting that
// output as attached and --manage-vdd's attached-count test never reaches its
// enable branch. Measured 2026-09-27 on the DD host: a whole session of
// "virtual display keep disabled (a physical monitor is attached)" every two
// seconds while DuplicateOutput on that very output was failing with
// 0x80070057 / 0x80070005 the entire time.
//
// A failing capture, on the other hand, IS that observation - DuplicateOutput
// only succeeds when there is a desktop to duplicate. The threshold is set
// above the handful of failures any display transition produces (the rebuild
// path itself retries every kCaptureRebuildEveryN), so a resolution change
// alone never starts the virtual display, which would otherwise widen the
// desktop onto a phantom monitor on every switch.
//
// How long without a single good frame means the display is really gone.
//
// ★ Counting consecutive failures is not enough on its own. A monitor that is
// switched off does not always fail every single acquire forever: the capture
// is rebuilt every kCaptureRebuildEveryN failures, and a rebuild can briefly
// succeed against a desktop that is still half present. Measured 2026-09-27:
// the log read "capture recovered after 5 failure(s)", then 7, then 1, so the
// consecutive counter kept being reset before it could ever reach a threshold,
// and the virtual display was never started.
//
// The question the policy actually needs answered is not "how many in a row"
// but "has there been no usable frame for long enough". A wall-clock deadline
// since the last good frame answers that even when the failures are
// intermittent, and it is immune to exactly the reset behaviour above.
constexpr auto kCaptureStarvedAfter = std::chrono::seconds(6);

// ★★★ 0.8.12: 客户端**没说过**要不要把光标合成进画面时，用哪个值。
//
// ★ 两个后端的历史默认**不一样**，这不是疏忽，而是必须保持的既有事实：
//   GDI 从有它那天起就在画光标（`DrawIconEx`，`cursor_compositing_enabled_` 默认 true），
//   老客户端依赖这一点；
//   Desktop Duplication 从来没画过（DXGI 的桌面纹理不含光标），而客户端一直自己画一个。
// ⇒ **"没人说话"必须继续等于"什么都不变"。** 一旦在这里统一成一个值，就会替每一个
//   现有客户端多画（或少画）一个光标 —— 而多画的后果是**两个光标**（用户 2026-09-30
//   报的"两个都有"，出现在拖动窗口的时候）。
#if defined(REMOE_CPU_CAPTURE_HOST)
constexpr bool kDefaultCursorCompositing = true;
#else
constexpr bool kDefaultCursorCompositing = false;
#endif

// How many good frames in a row count as "the capture really works".
//
// ★ One is not enough. A display that has gone away still lets the occasional
// acquire through - measured 2026-09-27 with the monitor switched off, the log
// showed "capture recovered after 1 failure(s)", then 2, then 1, endlessly
// while the picture was frozen. Advancing last_good_frame on each of those
// single frames kept the starvation clock permanently fresh, so the policy
// never saw a starvation and never started the virtual display. Requiring a
// short run filters those out; at 60fps it costs 50ms to satisfy.
constexpr std::uint32_t kCaptureStableFrames = 3;

// How long to leave the virtual display alone after starting or stopping it.
//
// A pnputil device change is not instant and queues a WM_DISPLAYCHANGE that the
// session has to absorb, so acting on every two-second poll turns a single real
// change into a burst of device churn. Measured 2026-09-27: enable and disable
// alternated every four seconds four times over, and the fifth enable failed
// outright with "pnputil did not finish within 30s" - the device stack was
// still busy with the previous toggles. A quiet period after each change keeps
// one real event to one device action, which is the only rate the hardware can
// sustain.
constexpr auto kVirtualDisplaySettleAfter = std::chrono::seconds(8);

bool send_clipboard_text(remoe::WebRtcTransport& transport, std::string_view text,
                         std::uint32_t sequence) {
    auto message = remoe::make_clipboard_message(text, sequence);
    return transport.send_binary(message);
}

bool send_stream_status(remoe::WebRtcTransport& transport,
                        std::uint32_t media_bitrate_bps,
                        std::uint64_t pacing_bitrate_bps,
                        std::uint32_t encode_time_us = 0) {
    remoe::protocol::StreamStatus status;
    status.media_bitrate_bps = media_bitrate_bps;
    status.pacing_bitrate_bps = pacing_bitrate_bps;
    status.encode_time_us = encode_time_us;
    return transport.send_binary(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(&status), sizeof(status)));
}

std::optional<remoe::protocol::CursorState> query_cursor_state(
    std::int32_t output_left, std::int32_t output_top,
    std::uint32_t output_width, std::uint32_t output_height) {
    CURSORINFO cursor_info{sizeof(cursor_info)};
    if (!GetCursorInfo(&cursor_info) || output_width < 2 || output_height < 2) {
        return std::nullopt;
    }

    const std::int64_t relative_x = static_cast<std::int64_t>(cursor_info.ptScreenPos.x) -
        output_left;
    const std::int64_t relative_y = static_cast<std::int64_t>(cursor_info.ptScreenPos.y) -
        output_top;
    const bool inside_output = relative_x >= 0 && relative_y >= 0 &&
        relative_x < output_width && relative_y < output_height;

    remoe::protocol::CursorState state;
    if (inside_output) {
        state.flags |= remoe::protocol::kCursorInsideOutput;
    }
    if ((cursor_info.flags & CURSOR_SHOWING) != 0) {
        state.flags |= remoe::protocol::kCursorVisible;
    }
    const auto clamped_x = (std::clamp)(relative_x, std::int64_t{0},
                                         static_cast<std::int64_t>(output_width - 1));
    const auto clamped_y = (std::clamp)(relative_y, std::int64_t{0},
                                         static_cast<std::int64_t>(output_height - 1));
    state.x = static_cast<std::uint32_t>(clamped_x * 65535 / (output_width - 1));
    state.y = static_cast<std::uint32_t>(clamped_y * 65535 / (output_height - 1));
    return state;
}

bool send_cursor_state(remoe::WebRtcTransport& transport,
                       const remoe::protocol::CursorState& state) {
    return transport.send_binary(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(&state), sizeof(state)));
}

BOOL WINAPI console_handler(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT || event == CTRL_CLOSE_EVENT) {
        g_running = false;
        return TRUE;
    }
    return FALSE;
}

struct Options {
    std::uint32_t output = 0;
    // Zero means the operator did not configure a server-side limit.
    std::uint32_t max_fps = 0;
    std::uint32_t max_bitrate_mbps = 0;
    std::function<void()> on_online;
    std::string signaling_url;
    bool repair = false;
    bool legacy_invite = false;
    bool foreground_panel = false;
    std::wstring physical_target;
#if defined(REMOE_ENABLE_PAIRED_DIRECT)
    std::optional<remoe::HostPanelSelection> direct;
    std::string direct_key_file;
#endif
    bool enable_file_clipboard = false;
#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
    bool enable_system_audio = false;
#endif
    bool check_encoder = false;
    // Print the display topology (DXGI order and Win32 order) and exit. Read-only
    // helper for choosing --output, and for telling whether a monitor change
    // renumbered the outputs.
    bool list_displays = false;
    // Diagnostic: measure what a SYSTEM process in the interactive session can do
    // while the PC is locked (desktop attach, duplication, injection). Runs as the
    // service worker and writes to --secure-probe-output. Never part of a session.
    bool secure_probe = false;
    std::string secure_probe_output;
    // One-time step: copy the Host identity into the machine-scoped location,
    // encrypted so the LocalSystem worker can read it. Needed before the service
    // can authenticate with the existing binding instead of re-pairing.
    bool migrate_identity = false;
    // Diagnostic: try every SendInput form on the lock screen. Answers whether the
    // refusal is about the CALL (dwExtraInfo marker, scan-code form, extended flag)
    // or about the desktop - the question the host log cannot answer.
    bool injection_matrix = false;
    std::string injection_matrix_output;
    bool thread_arrangement = false;
    std::string thread_arrangement_output;
    // Keep the virtual display in step with the physical ones: up while no
    // monitor is attached, down while one is. Needs administrator rights.
    // --no-manage-vdd turns it off explicitly.
    bool manage_vdd = false;
};

struct StreamSettings {
    std::uint32_t fps = 60;
    std::uint32_t bitrate_bps = 20'000'000;
    std::uint32_t scale_percent = 100;
    remoe::protocol::VideoRateControl rate_control =
        remoe::protocol::VideoRateControl::Cbr;
    std::uint32_t quality = 28;
};

bool is_process_elevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        throw std::runtime_error("OpenProcessToken failed, Win32 error " +
                                 std::to_string(GetLastError()));
    }
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation,
                                        sizeof(elevation), &size);
    const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(token);
    if (!ok) {
        throw std::runtime_error("GetTokenInformation failed, Win32 error " +
                                 std::to_string(error));
    }
    return elevation.TokenIsElevated != 0;
}

std::wstring current_executable_path() {
    std::vector<wchar_t> executable(32768);
    const DWORD size = GetModuleFileNameW(nullptr, executable.data(),
                                         static_cast<DWORD>(executable.size()));
    if (size == 0 || size == executable.size()) {
        throw std::runtime_error("GetModuleFileNameW failed, Win32 error " +
                                 std::to_string(GetLastError()));
    }
    return std::wstring(executable.data(), size);
}

std::wstring quote_windows_argument(std::wstring_view argument) {
    if (argument.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
        return std::wstring(argument);
    }

    std::wstring quoted(1, L'\"');
    std::size_t backslashes = 0;
    for (wchar_t character : argument) {
        if (character == L'\\') {
            ++backslashes;
        } else if (character == L'\"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'\"');
            backslashes = 0;
        } else {
            quoted.append(backslashes, L'\\');
            backslashes = 0;
            quoted.push_back(character);
        }
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'\"');
    return quoted;
}

std::vector<std::wstring> wide_command_line_arguments() {
    int argument_count = 0;
    wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &argument_count);
    if (!arguments) {
        throw std::runtime_error("CommandLineToArgvW failed, Win32 error " +
                                 std::to_string(GetLastError()));
    }
    std::vector<std::wstring> result;
    result.reserve(static_cast<std::size_t>(argument_count));
    for (int index = 0; index < argument_count; ++index) {
        result.emplace_back(arguments[index]);
    }
    LocalFree(arguments);
    return result;
}

bool has_argument(int argc, char** argv, std::string_view requested) {
    for (int index = 1; index < argc; ++index) {
        if (std::string_view(argv[index]) == requested) return true;
    }
    return false;
}

std::vector<std::wstring> service_worker_arguments() {
    const auto arguments = wide_command_line_arguments();
    std::vector<std::wstring> result;
    for (std::size_t index = 1; index < arguments.size(); ++index) {
        const std::wstring_view argument(arguments[index]);
        if (argument == L"--admin" || argument == L"--install-service" ||
            argument == L"--uninstall-service" || argument == L"--service" ||
            argument == L"--system-worker") {
            continue;
        }
        if (argument == L"--service-stop-event") {
            if (++index >= arguments.size()) {
                throw std::runtime_error("missing value after --service-stop-event");
            }
            continue;
        }
        result.push_back(arguments[index]);
    }
    return result;
}

std::optional<std::wstring> service_stop_event_argument() {
    const auto arguments = wide_command_line_arguments();
    for (std::size_t index = 1; index < arguments.size(); ++index) {
        if (arguments[index] != L"--service-stop-event") continue;
        if (++index >= arguments.size()) {
            throw std::runtime_error("missing value after --service-stop-event");
        }
        return arguments[index];
    }
    return std::nullopt;
}

// Returns the elevated child's exit code when this process only acted as a
// launcher, or -1 when no relaunch was needed (this process should carry on).
//
// Returning the child's code - rather than a bare "did I launch something" bool
// - is what lets the launcher .bat print a truthful "Host exited with code N":
// the parent no longer detaches, it waits, so the number it reports is the real
// host's, not the stub's. See the comment on the WaitForSingleObject below.
int relaunch_as_admin_if_requested(bool setup = false) {
    int argument_count = 0;
    wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &argument_count);
    if (!arguments) {
        throw std::runtime_error("CommandLineToArgvW failed, Win32 error " +
                                 std::to_string(GetLastError()));
    }

    bool requested = setup;
    std::wstring parameters;
    for (int i = 1; i < argument_count; ++i) {
        const std::wstring_view argument(arguments[i]);
        if (argument == L"--admin") {
            requested = true;
            continue;
        }
        if (argument == L"--install-service" || argument == L"--uninstall-service") {
            requested = true;
        }
        if (!parameters.empty()) parameters.push_back(L' ');
        parameters += quote_windows_argument(arguments[i]);
    }
    LocalFree(arguments);

    if (!requested || is_process_elevated()) return -1;

    const std::wstring executable = current_executable_path();

    // ★ Carry the working directory across the elevation boundary.
    //
    // ShellExecuteExW without lpDirectory leaves the elevated child in
    // C:\Windows\System32 (the default for a runas launch), NOT in the directory
    // the .bat cd'd into. Everything this host writes with a relative path -
    // remoe_host_console.log, remoe_host_capture.log, remoe_host_text.log - then
    // lands in System32 instead of next to the executable, so the launcher's
    // logs stay empty and the run looks like it did nothing. Deliberately pass
    // the executable's own directory rather than the inherited CWD: the child
    // should behave the same however it was started.
    std::wstring working_directory = executable;
    const std::size_t last_separator = working_directory.find_last_of(L"\\/");
    if (last_separator != std::wstring::npos) {
        working_directory.resize(last_separator);
    } else {
        working_directory.clear();
    }

    SHELLEXECUTEINFOW execute{};
    execute.cbSize = sizeof(execute);
    execute.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    execute.lpVerb = L"runas";
    execute.lpFile = executable.c_str();
    execute.lpParameters = parameters.c_str();
    execute.lpDirectory = working_directory.empty() ? nullptr : working_directory.c_str();
    execute.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&execute)) {
        const DWORD error = GetLastError();
        if (error == ERROR_CANCELLED) {
            throw std::runtime_error("administrator request was cancelled");
        }
        throw std::runtime_error("ShellExecuteExW(runas) failed, Win32 error " +
                                 std::to_string(error));
    }

    // ★ Record the hand-off next to the executable, by ABSOLUTE path.
    //
    // This is the one log line that survives every failure mode seen so far:
    // the launcher .bat's ">" never reaches this process, and the elevated
    // child's own logs go to *its* working directory - which used to be
    // System32. Writing to <exe dir>\remoe_host_launch.log with a fully
    // qualified path means that whenever the window flashes and vanishes, this
    // file tells us whether an elevated host was actually started (and with
    // which parameters) or whether the hand-off itself failed.
    if (!working_directory.empty()) {
        const std::wstring log_path = working_directory + L"\\remoe_host_launch.log";
        const HANDLE log = CreateFileW(log_path.c_str(), FILE_APPEND_DATA,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                       OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (log != INVALID_HANDLE_VALUE) {
            SYSTEMTIME now{};
            GetLocalTime(&now);
            char line[1200] = {};
            const wchar_t* name = executable.c_str();
            for (const wchar_t* cursor = executable.c_str(); *cursor; ++cursor) {
                if (*cursor == L'\\' || *cursor == L'/') name = cursor + 1;
            }
            std::snprintf(line, sizeof(line),
                          "[%04u-%02u-%02u %02u:%02u:%02u] launched elevated: pid=%lu log=%ls\n",
                          static_cast<unsigned>(now.wYear), static_cast<unsigned>(now.wMonth),
                          static_cast<unsigned>(now.wDay), static_cast<unsigned>(now.wHour),
                          static_cast<unsigned>(now.wMinute), static_cast<unsigned>(now.wSecond),
                          static_cast<unsigned long>(GetProcessId(execute.hProcess)), name);
            DWORD written = 0;
            WriteFile(log, line, static_cast<DWORD>(std::strlen(line)), &written, nullptr);
            CloseHandle(log);
        }
    }

    // ★ Wait for the elevated child instead of returning immediately.
    //
    // Returning here detaches the two processes: the launcher .bat has already
    // finished its own process (it only ever captured the *unelevated* parent's
    // output, which is empty), so the window races on to "Host exited with code
    // 0" while the real host is still starting up - or dying - invisibly. From
    // the operator's side that reads as "the window flashed and vanished".
    // Waiting keeps the window, the log file and the host's lifetime bound
    // together, and lets the launcher's final "Host exited with code N" report
    // the child's real status.
    if (execute.hProcess) {
        WaitForSingleObject(execute.hProcess, INFINITE);
        DWORD child_exit_code = 0;
        const bool have_code = GetExitCodeProcess(execute.hProcess, &child_exit_code) != FALSE;
        CloseHandle(execute.hProcess);
        if (have_code) return static_cast<int>(child_exit_code);
    }
    return 0;
}

class ComInitialization {
public:
    ComInitialization() {
        status_ = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(status_) && status_ != RPC_E_CHANGED_MODE) {
            throw std::runtime_error("CoInitializeEx failed, HRESULT " +
                                     std::to_string(static_cast<unsigned long>(status_)));
        }
    }
    ~ComInitialization() {
        if (SUCCEEDED(status_)) CoUninitialize();
    }

private:
    HRESULT status_ = E_FAIL;
};

class ScopedBstr {
public:
    ScopedBstr() = default;
    explicit ScopedBstr(const wchar_t* value) : value_(SysAllocString(value)) {
        if (!value_) throw std::bad_alloc();
    }
    ~ScopedBstr() { SysFreeString(value_); }
    ScopedBstr(const ScopedBstr&) = delete;
    ScopedBstr& operator=(const ScopedBstr&) = delete;

    [[nodiscard]] BSTR get() const noexcept { return value_; }
    [[nodiscard]] BSTR* put() noexcept {
        SysFreeString(value_);
        value_ = nullptr;
        return &value_;
    }

private:
    BSTR value_ = nullptr;
};

Microsoft::WRL::ComPtr<INetFwPolicy2> firewall_policy() {
    Microsoft::WRL::ComPtr<INetFwPolicy2> policy;
    const HRESULT status = CoCreateInstance(__uuidof(NetFwPolicy2), nullptr,
                                            CLSCTX_INPROC_SERVER,
                                            IID_PPV_ARGS(&policy));
    if (FAILED(status)) {
        throw std::runtime_error("Unable to access Windows Firewall policy, HRESULT " +
                                 std::to_string(static_cast<unsigned long>(status)));
    }
    return policy;
}

bool firewall_rule_is_current() {
    ComInitialization com;
    const auto policy = firewall_policy();
    Microsoft::WRL::ComPtr<INetFwRules> rules;
    if (FAILED(policy->get_Rules(&rules))) return false;

    const ScopedBstr name(kFirewallRuleName);
    Microsoft::WRL::ComPtr<INetFwRule> rule;
    if (FAILED(rules->Item(name.get(), rule.GetAddressOf())) || !rule) return false;

    ScopedBstr application;
    NET_FW_RULE_DIRECTION direction{};
    NET_FW_ACTION action{};
    long protocol = 0;
    long profiles = 0;
    VARIANT_BOOL enabled = VARIANT_FALSE;
    const bool valid =
        SUCCEEDED(rule->get_ApplicationName(application.put())) &&
        SUCCEEDED(rule->get_Direction(&direction)) &&
        SUCCEEDED(rule->get_Action(&action)) &&
        SUCCEEDED(rule->get_Protocol(&protocol)) &&
        SUCCEEDED(rule->get_Profiles(&profiles)) &&
        SUCCEEDED(rule->get_Enabled(&enabled));
    const std::wstring executable = current_executable_path();
    return valid && application.get() &&
        _wcsicmp(application.get(), executable.c_str()) == 0 &&
        direction == NET_FW_RULE_DIR_IN && action == NET_FW_ACTION_ALLOW &&
        protocol == NET_FW_IP_PROTOCOL_UDP &&
        (profiles & kFirewallProfiles) == kFirewallProfiles &&
        enabled == VARIANT_TRUE;
}

int install_firewall_rule() {
    try {
        if (!is_process_elevated()) {
            throw std::runtime_error(
                "firewall rule installation requires administrator privileges");
        }
        ComInitialization com;
        const auto policy = firewall_policy();
        Microsoft::WRL::ComPtr<INetFwRules> rules;
        HRESULT status = policy->get_Rules(&rules);
        if (FAILED(status)) {
            throw std::runtime_error("INetFwPolicy2::get_Rules failed, HRESULT " +
                                     std::to_string(static_cast<unsigned long>(status)));
        }

        const ScopedBstr name(kFirewallRuleName);
        // Replace a disabled or stale rule left after moving the executable.
        (void)rules->Remove(name.get());

        Microsoft::WRL::ComPtr<INetFwRule> rule;
        status = CoCreateInstance(__uuidof(NetFwRule), nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&rule));
        if (FAILED(status)) {
            throw std::runtime_error("Unable to create Windows Firewall rule, HRESULT " +
                                     std::to_string(static_cast<unsigned long>(status)));
        }

        const std::wstring executable = current_executable_path();
        const ScopedBstr application(executable.c_str());
        const ScopedBstr description(
            L"Allows inbound WebRTC ICE/DTLS/SCTP UDP traffic for remoe host.");
        status = rule->put_Name(name.get());
        if (SUCCEEDED(status)) status = rule->put_Description(description.get());
        if (SUCCEEDED(status)) status = rule->put_ApplicationName(application.get());
        if (SUCCEEDED(status)) status = rule->put_Protocol(NET_FW_IP_PROTOCOL_UDP);
        if (SUCCEEDED(status)) status = rule->put_Direction(NET_FW_RULE_DIR_IN);
        if (SUCCEEDED(status)) status = rule->put_Action(NET_FW_ACTION_ALLOW);
        if (SUCCEEDED(status)) status = rule->put_Profiles(kFirewallProfiles);
        if (SUCCEEDED(status)) status = rule->put_EdgeTraversal(VARIANT_TRUE);
        if (SUCCEEDED(status)) status = rule->put_Enabled(VARIANT_TRUE);
        if (SUCCEEDED(status)) status = rules->Add(rule.Get());
        if (FAILED(status)) {
            throw std::runtime_error("Adding Windows Firewall rule failed, HRESULT " +
                                     std::to_string(static_cast<unsigned long>(status)));
        }
        std::cout << "Windows Firewall rule installed for remoe_host UDP\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Firewall setup error: " << error.what() << '\n';
        return 1;
    }
}

void ensure_firewall_rule() {
    if (firewall_rule_is_current()) return;

    std::cout << "WebRTC UDP firewall rule is missing; requesting administrator permission...\n"
              << std::flush;
    if (is_process_elevated()) {
        if (install_firewall_rule() != 0 || !firewall_rule_is_current()) {
            throw std::runtime_error("Windows Firewall rule installation failed");
        }
        return;
    }
    const std::wstring executable = current_executable_path();
    SHELLEXECUTEINFOW execute{};
    execute.cbSize = sizeof(execute);
    execute.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    execute.lpVerb = L"runas";
    execute.lpFile = executable.c_str();
    execute.lpParameters = L"--install-firewall-rule";
    execute.nShow = SW_HIDE;
    if (!ShellExecuteExW(&execute)) {
        const DWORD error = GetLastError();
        if (error == ERROR_CANCELLED) {
            throw std::runtime_error("Windows Firewall permission was cancelled");
        }
        throw std::runtime_error("Unable to launch firewall setup, Win32 error " +
                                 std::to_string(error));
    }
    if (!execute.hProcess) {
        throw std::runtime_error("Windows Firewall setup process did not start");
    }
    WaitForSingleObject(execute.hProcess, INFINITE);
    DWORD exit_code = 1;
    const BOOL got_exit_code = GetExitCodeProcess(execute.hProcess, &exit_code);
    CloseHandle(execute.hProcess);
    if (!got_exit_code || exit_code != 0) {
        throw std::runtime_error("Windows Firewall rule installation failed");
    }
    if (!firewall_rule_is_current()) {
        throw std::runtime_error("Windows Firewall rule was not installed correctly");
    }
    std::cout << "WebRTC UDP firewall rule is ready\n";
}

std::uint32_t parse_u32(std::string_view text, std::string_view name, std::uint32_t min,
                        std::uint32_t max) {
    std::size_t used = 0;
    unsigned long value = 0;
    try {
        value = std::stoul(std::string(text), &used, 10);
    } catch (...) {
        throw std::runtime_error("invalid value for " + std::string(name));
    }
    if (used != text.size() || value < min || value > max) {
        throw std::runtime_error("value for " + std::string(name) + " is out of range");
    }
    return static_cast<std::uint32_t>(value);
}

void print_help() {
#if defined(REMOE_X264_HOST)
    constexpr const char* description =
        "remoe_host_x264 - Windows GDI software H.264 streaming host\n\n";
    constexpr const char* executable = "remoe_host_x264";
#elif defined(REMOE_GDI_AV1_HOST)
    constexpr const char* description =
        "remoe_host_gdi - Windows GDI hardware AV1 streaming host\n\n";
    constexpr const char* executable = "remoe_host_gdi";
#else
    constexpr const char* description =
        "remoe_host - Windows desktop hardware AV1 streaming host\n\n";
    constexpr const char* executable = "remoe_host";
#endif
    std::cout <<
        description <<
        "Usage: " << executable << " [options]\n"
        "  --output <index>   Desktop output index (default: 0)\n"
        "  --max-fps <1-240>  Optional maximum client frame rate (default: unlimited)\n"
        "  --max-bitrate <Mbps> Optional maximum client bitrate (default: unlimited)\n"
        "  --signal-url <ws(s)://...> WebSocket signaling URL (unless using --direct)\n"
#if defined(REMOE_ENABLE_PAIRED_DIRECT)
        "  --direct           Direct IP mode; no account, DNS, SNI or public STUN\n"
        "  --bind <IP>        Direct listen address (default: 0.0.0.0, also IPv6)\n"
        "  --port <1-65535>   Direct TLS signaling port (default: 5000)\n"
        "  --direct-key-file <path> Required 64-hex PSK file in direct mode\n"
#endif
        "  --repair           Rebind this Host to an account and rotate its credential\n"
        "  --legacy-invite    Print an anonymous invite for the native client\n"
        "  --enable-file-clipboard  Allow native file clipboard and user-selected downloads\n"
#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
        "  --enable-system-audio  Allow Windows playback loopback for a receiving peer (off by default)\n"
#endif
        "  --check-encoder    Encode one test frame and exit (no signaling required)\n"
        "  --list-displays    Print the DXGI and Win32 display lists, then exit.\n"
        "                     Read-only; use it to pick --output and to check\n"
        "                     whether a monitor change renumbered the outputs.\n"
        "  --fps/--bitrate    Compatibility aliases for the two limits above\n"
        "  --manage-vdd       Keep the virtual display in step with the physical\n"
        "                     ones: up while no monitor is attached, down while one\n"
        "                     is. Needs --admin to change the device.\n"
        "  --no-manage-vdd    Never touch the virtual display (the default)\n"
        "  --admin            Relaunch with administrator privileges\n"
        "  --install-service  Install/start an automatic LocalSystem Host service\n"
        "  --uninstall-service Stop and remove the LocalSystem Host service\n"
        "  --help             Show this help\n";
}

Options parse_options(int argc, char** argv) {
    Options options;
#if defined(REMOE_ENABLE_PAIRED_DIRECT)
    bool direct = false;
    bool direct_arguments = false;
    remoe::HostPanelSelection endpoint;
    endpoint.connection = remoe::PanelConnection::Direct;
#endif
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            print_help();
            std::exit(0);
        }
        if (arg == "--admin" || arg == "--install-service" ||
            arg == "--uninstall-service" || arg == "--service" ||
            arg == "--system-worker") {
            continue; // Consumed by the process/service bootstrap.
        }
        if (arg == "--service-stop-event") {
            if (++i >= argc) throw std::runtime_error("missing value after " + std::string(arg));
            continue;
        }
#if defined(REMOE_ENABLE_PAIRED_DIRECT)
        if (arg == "--direct") { direct = true; continue; }
#endif
        if (arg == "--repair") {
            options.repair = true;
            continue;
        }
        if (arg == "--enable-file-clipboard") {
            options.enable_file_clipboard = true;
            continue;
        }
        if (arg == "--legacy-invite") {
            options.legacy_invite = true;
            continue;
        }
#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
        if (arg == "--enable-system-audio") {
            options.enable_system_audio = true;
            continue;
        }
#endif
        if (arg == "--check-encoder") {
            options.check_encoder = true;
            continue;
        }
        if (arg == "--list-displays") {
            options.list_displays = true;
            continue;
        }
        if (arg == "--secure-probe") {
            options.secure_probe = true;
            continue;
        }
        if (arg == "--migrate-identity") {
            options.migrate_identity = true;
            continue;
        }
        if (arg == "--injection-matrix") {
            options.injection_matrix = true;
            continue;
        }
        if (arg == "--thread-arrangement") {
            options.thread_arrangement = true;
            continue;
        }
        if (arg == "--thread-arrangement-output") {
            if (i + 1 >= argc) {
                throw std::runtime_error("--thread-arrangement-output requires a path");
            }
            options.thread_arrangement_output = argv[++i];
            continue;
        }
        if (arg == "--injection-output") {
            if (i + 1 >= argc) throw std::runtime_error("--injection-output requires a path");
            options.injection_matrix_output = argv[++i];
            continue;
        }
        if (arg == "--secure-probe-output") {
            if (i + 1 >= argc) throw std::runtime_error("--secure-probe-output requires a path");
            options.secure_probe_output = argv[++i];
            continue;
        }
        if (arg == "--manage-vdd") {
            options.manage_vdd = true;
            continue;
        }
        if (arg == "--no-manage-vdd") {
            options.manage_vdd = false;
            continue;
        }
        if (i + 1 >= argc) throw std::runtime_error("missing value after " + std::string(arg));
        const std::string_view value(argv[++i]);
        if (arg == "--output") options.output = parse_u32(value, arg, 0, 63);
        else if (arg == "--max-fps" || arg == "--fps") {
            options.max_fps = parse_u32(value, arg, 1, 240);
        } else if (arg == "--max-bitrate" || arg == "--bitrate") {
            options.max_bitrate_mbps = parse_u32(value, arg, 1, 1000);
        } else if (arg == "--signal-url") options.signaling_url = value;
#if defined(REMOE_ENABLE_PAIRED_DIRECT)
        else if (arg == "--bind") { endpoint.bind_address = value; direct_arguments = true; }
        else if (arg == "--port") {
            endpoint.port = static_cast<std::uint16_t>(parse_u32(value, arg, 1, 65535));
            direct_arguments = true;
        } else if (arg == "--direct-key-file") { options.direct_key_file = value; direct_arguments = true; }
#endif
        else throw std::runtime_error("unknown option: " + std::string(arg));
    }
#if defined(REMOE_ENABLE_PAIRED_DIRECT)
    if (direct) {
        if (!options.signaling_url.empty() || options.repair || options.legacy_invite || options.check_encoder)
            throw std::runtime_error("--direct cannot be combined with signaling/account/encoder options");
        if (options.direct_key_file.empty()) throw std::runtime_error("--direct requires --direct-key-file");
        if (!remoe::valid_direct_ip(endpoint.bind_address)) throw std::runtime_error("--bind must be a numeric IP");
        options.direct = std::move(endpoint);
    } else if (direct_arguments) {
        throw std::runtime_error("--bind/--port/--direct-key-file require --direct");
    }
    const bool needs_server = !options.direct;
#else
    constexpr bool needs_server = true;
#endif
    if (needs_server && options.signaling_url.empty() && !options.check_encoder &&
        !options.list_displays && !options.secure_probe && !options.migrate_identity &&
        !options.injection_matrix && !options.thread_arrangement) {
        throw std::runtime_error("--signal-url is required");
    }
    if (options.repair && options.legacy_invite) {
        throw std::runtime_error("--repair cannot be combined with --legacy-invite");
    }
    return options;
}

enum class VideoSendResult { Sent, Dropped, Failed };

VideoSendResult send_packet(remoe::WebRtcTransport& transport,
                            const remoe::EncodedVideoFrame& packet,
                            std::uint64_t timestamp_us) {
    const std::span<const std::uint8_t> encoded_video(packet.data);
    if (encoded_video.empty()) {
        return VideoSendResult::Failed;
    }
    return transport.send_video_frame(encoded_video, timestamp_us)
        ? VideoSendResult::Sent : VideoSendResult::Failed;
}

VideoSendResult send_webcodecs_packet(remoe::WebRtcTransport& transport,
                                      const remoe::EncodedVideoFrame& packet,
                                      std::uint64_t frame_number,
                                      std::uint64_t timestamp_us,
                                      std::size_t maximum_buffered_bytes,
                                      std::uint32_t flags = 0) {
    const std::span<const std::uint8_t> encoded_video(packet.data);
    if (encoded_video.empty() ||
        encoded_video.size() > (std::numeric_limits<std::uint32_t>::max)()) {
        return VideoSendResult::Failed;
    }
    if (transport.video_buffered_amount() > maximum_buffered_bytes) {
        return VideoSendResult::Dropped;
    }

    remoe::protocol::VideoChunkHeader header;
    header.flags = flags;
    header.frame_size = static_cast<std::uint32_t>(encoded_video.size());
    header.frame_number = frame_number;
    header.timestamp_us = timestamp_us;
    if (packet.key_frame) header.flags |= remoe::protocol::kFrameKey;
    std::vector<std::uint8_t> message(
        sizeof(header) + remoe::protocol::kVideoChunkPayloadSize);
    for (std::size_t offset = 0; offset < encoded_video.size();
         offset += remoe::protocol::kVideoChunkPayloadSize) {
        const std::size_t chunk_size = (std::min)(
            remoe::protocol::kVideoChunkPayloadSize, encoded_video.size() - offset);
        header.chunk_offset = static_cast<std::uint32_t>(offset);
        std::memcpy(message.data(), &header, sizeof(header));
        std::memcpy(message.data() + sizeof(header), encoded_video.data() + offset,
                    chunk_size);
        if (!transport.send_video_binary(std::span<const std::uint8_t>(
                message.data(), sizeof(header) + chunk_size))) {
            return VideoSendResult::Failed;
        }
    }
    return VideoSendResult::Sent;
}

bool validate_client_settings(const remoe::protocol::ClientConfig& request,
                              const Options& options, StreamSettings& settings) {
    const bool cbr = request.rate_control == remoe::protocol::VideoRateControl::Cbr;
    const bool fixed_quality =
        request.rate_control == remoe::protocol::VideoRateControl::FixedQuality;
    if (request.magic != remoe::protocol::kClientConfigMagic ||
        request.version != remoe::protocol::kVersion ||
        request.header_size != sizeof(request) || request.fps_den != 1 ||
        (request.flags & ~(remoe::protocol::kClientClipboardText |
                           remoe::protocol::kClientStreamStatus |
                           remoe::protocol::kClientLowLatencyVideo |
                           remoe::protocol::kClientCursorState |
                           remoe::protocol::kClientDisplayModes |
                           remoe::protocol::kClientCodecSelection)) != 0 ||
        request.fps_num == 0 || request.fps_num > 240 ||
        request.scale_percent < 10 || request.scale_percent > 100 ||
        (options.max_fps != 0 && request.fps_num > options.max_fps) ||
        (!cbr && !fixed_quality) ||
        (cbr && (request.bitrate_bps < 1'000'000u ||
                 request.bitrate_bps > 1'000'000'000u)) ||
        (fixed_quality && (request.bitrate_bps < 1'000'000u ||
                           request.bitrate_bps > 1'000'000'000u ||
                           request.quality < 1 || request.quality > 51)) ||
        (cbr && request.quality != 0) ||
#if defined(REMOE_X264_HOST)
        !cbr || request.bitrate_bps > 50'000'000u ||
#endif
        (options.max_bitrate_mbps != 0 &&
         request.bitrate_bps > options.max_bitrate_mbps * 1'000'000u)) {
        return false;
    }
    settings.fps = request.fps_num;
    settings.bitrate_bps = request.bitrate_bps;
    settings.scale_percent = request.scale_percent;
    settings.rate_control = request.rate_control;
    settings.quality = request.quality;
    return true;
}

std::uint32_t scaled_dimension(std::uint32_t source, std::uint32_t percent) {
    std::uint32_t scaled = static_cast<std::uint32_t>(
        static_cast<std::uint64_t>(source) * percent / 100);
    scaled = (std::max)(scaled, 2u);
    return scaled & ~1u;
}

DWORD mouse_button_flag(remoe::protocol::InputType type, bool release) {
    using remoe::protocol::InputType;
    switch (type) {
    case InputType::MouseLeft: return release ? MOUSEEVENTF_LEFTUP : MOUSEEVENTF_LEFTDOWN;
    case InputType::MouseRight: return release ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_RIGHTDOWN;
    case InputType::MouseMiddle: return release ? MOUSEEVENTF_MIDDLEUP : MOUSEEVENTF_MIDDLEDOWN;
    case InputType::MouseX1:
    case InputType::MouseX2: return release ? MOUSEEVENTF_XUP : MOUSEEVENTF_XDOWN;
    default: return 0;
    }
}

// Turns off the console's QuickEdit selection mode.
//
// With QuickEdit on — the Windows default — a *single click* inside the console window starts a text
// selection, and any thread that writes to the console then BLOCKS until the selection is cleared.
// This host prints from its capture loop, so one stray click on its own window was enough to freeze
// the picture: the capture loop stopped, while mouse and keyboard input kept working because
// injection runs on the control channel's own thread, and no new client could be accepted. Losing
// click-to-select is a small price for a host that cannot be frozen by clicking its window.
void disable_console_quick_edit() {
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    if (input == nullptr || input == INVALID_HANDLE_VALUE) return;
    DWORD mode = 0;
    // Fails when there is no console at all (running as a service, or output redirected), which is
    // exactly when there is nothing to protect against — so a failure here is not an error.
    if (!GetConsoleMode(input, &mode)) return;
    mode &= ~static_cast<DWORD>(ENABLE_QUICK_EDIT_MODE);
    mode |= ENABLE_EXTENDED_FLAGS;
    SetConsoleMode(input, mode);
}

// Records text-input diagnostics in a file in the working directory.
//
// Deliberately NOT the console: the console is shared with the capture loop (see
// disable_console_quick_edit) and a write from the control thread would stall *input* as well. A
// file has neither problem, and it survives the console being closed — so when typing misbehaves the
// user can simply send this file over.
void append_text_input_log(const std::string& line) {
    std::ofstream log("remoe_host_text.log", std::ios::app);
    if (!log) return;
    log << line << '\n';
}

// Records capture-recovery diagnostics in a file in the working directory.
//
// Same reasoning as append_text_input_log: never the console (a write from the
// capture loop can block on a QuickEdit selection), and a file survives the
// console being closed so the user can send it over when a display switch
// misbehaves. Every capture failure and rebuild is recorded here with a
// timestamp so "the picture froze" can be told apart from "capture died".
std::string capture_log_timestamp() {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char text[32]{};
    sprintf_s(text, "%02u:%02u:%02u.%03u", now.wHour, now.wMinute, now.wSecond,
              now.wMilliseconds);
    return text;
}

void append_capture_log(const std::string& line) {
    std::ofstream log("remoe_host_capture.log", std::ios::app);
    if (!log) return;
    log << capture_log_timestamp() << " " << line << '\n';
}

// ─────────────────────────────────────────────────────────────────────────────
// Everything written to std::cout / std::cerr is ALSO appended to capture.log.
//
// remoe_host_console.log has been 0 bytes for this project's entire life: the launcher redirects
// it, but the elevated child does not inherit that redirection, so every diagnostic that went to
// std::cerr — including the transport's "why did this session close" report — was thrown away.
// Rule 74 ("printed is not the same as recorded") is about exactly this, and it cost a whole
// debugging round tonight: the host refused a codec, said why, and nobody could read it.
//
// One tee buffer installed at startup closes that hole for every message at once.
// ─────────────────────────────────────────────────────────────────────────────
class MirroringStreamBuffer : public std::streambuf {
public:
    MirroringStreamBuffer(std::streambuf* original, std::ofstream* sink, const char* tag)
        : original_(original), sink_(sink), tag_(tag) {}

protected:
    int overflow(int character) override {
        if (character == EOF) return EOF;
        mirror(static_cast<char>(character));
        if (original_ == nullptr) return character;
        return original_->sputc(static_cast<char>(character));
    }

    std::streamsize xsputn(const char* data, std::streamsize size) override {
        for (std::streamsize index = 0; index < size; ++index) mirror(data[index]);
        if (original_ == nullptr) return size;
        return original_->sputn(data, size);
    }

    int sync() override {
        if (sink_ != nullptr && *sink_) sink_->flush();
        return original_ == nullptr ? 0 : original_->pubsync();
    }

private:
    void mirror(char character) {
        if (sink_ == nullptr || !*sink_) return;
        if (at_line_start_) {
            *sink_ << '[' << tag_ << "] ";
            at_line_start_ = false;
        }
        *sink_ << character;
        if (character == '\n') at_line_start_ = true;
    }

    std::streambuf* original_ = nullptr;
    std::ofstream* sink_ = nullptr;
    const char* tag_ = "?";
    bool at_line_start_ = true;
};

// Installed exactly once: re-wrapping a stream would make the buffer its own original and
// recurse forever, so the whole thing is a single static initialisation.
void install_console_mirror() {
    static const bool installed = [] {
        // Append mode, never truncate — capture.log belongs to another writer as well, and two
        // append-mode handles on one file are safe.
        static std::ofstream sink("remoe_host_capture.log", std::ios::app);
        static MirroringStreamBuffer out_buffer(std::cout.rdbuf(), &sink, "out");
        static MirroringStreamBuffer err_buffer(std::cerr.rdbuf(), &sink, "err");
        std::cout.rdbuf(&out_buffer);
        std::cerr.rdbuf(&err_buffer);
        return true;
    }();
    (void)installed;
}

// Narrow a device name for the capture log. The log is a diagnostic file the
// user may send over, so ASCII-approximating a name like "\\.\DISPLAY1" is
// fine; anything outside ASCII becomes '?' rather than tripping a lossy
// conversion warning on the way in.
std::string narrow_for_log(const std::wstring& wide) {
    std::string narrow;
    narrow.reserve(wide.size());
    for (wchar_t character : wide) {
        narrow.push_back(character >= 0 && character < 0x80
                             ? static_cast<char>(character)
                             : '?');
    }
    return narrow;
}

// The ordinary-desktop fallback has a limited HID character set. Reject
// unsupported characters without writing their code points to a log.
constexpr unsigned char kHidUsageBackspace = 0x2A;
// Modifier bitmap bits in a boot keyboard report.
constexpr unsigned char kHidModifierLeftShift = 0x02;

bool hid_usage_for_character(wchar_t character, unsigned char& usage, unsigned char& modifier) {
    modifier = 0;

    // Letters: the usage ids run a..z from 0x04. Upper case is the same key with Shift.
    if (character >= L'a' && character <= L'z') {
        usage = static_cast<unsigned char>(0x04 + (character - L'a'));
        return true;
    }
    if (character >= L'A' && character <= L'Z') {
        usage = static_cast<unsigned char>(0x04 + (character - L'A'));
        modifier = kHidModifierLeftShift;
        return true;
    }

    // Digits: 1..9 are 0x1E..0x26 and 0 is 0x27 - not contiguous with the letters.
    if (character >= L'1' && character <= L'9') {
        usage = static_cast<unsigned char>(0x1E + (character - L'1'));
        return true;
    }
    if (character == L'0') {
        usage = 0x27;
        return true;
    }

    // Punctuation, with the shift state each one needs on a US layout. These are the ones
    // that actually appear in passwords; anything else is reported by the caller.
    switch (character) {
    case L' ': usage = 0x2C; return true;
    case L'-': usage = 0x2D; return true;
    case L'_': usage = 0x2D; modifier = kHidModifierLeftShift; return true;
    case L'=': usage = 0x2E; return true;
    case L'+': usage = 0x2E; modifier = kHidModifierLeftShift; return true;
    case L'[': usage = 0x2F; return true;
    case L'{': usage = 0x2F; modifier = kHidModifierLeftShift; return true;
    case L']': usage = 0x30; return true;
    case L'}': usage = 0x30; modifier = kHidModifierLeftShift; return true;
    case L'\\': usage = 0x31; return true;
    case L'|': usage = 0x31; modifier = kHidModifierLeftShift; return true;
    case L';': usage = 0x33; return true;
    case L':': usage = 0x33; modifier = kHidModifierLeftShift; return true;
    case L'\'': usage = 0x34; return true;
    case L'"': usage = 0x34; modifier = kHidModifierLeftShift; return true;
    case L'`': usage = 0x35; return true;
    case L'~': usage = 0x35; modifier = kHidModifierLeftShift; return true;
    case L',': usage = 0x36; return true;
    case L'<': usage = 0x36; modifier = kHidModifierLeftShift; return true;
    case L'.': usage = 0x37; return true;
    case L'>': usage = 0x37; modifier = kHidModifierLeftShift; return true;
    case L'/': usage = 0x38; return true;
    case L'?': usage = 0x38; modifier = kHidModifierLeftShift; return true;
    case L'!': usage = 0x1E; modifier = kHidModifierLeftShift; return true;
    case L'@': usage = 0x1F; modifier = kHidModifierLeftShift; return true;
    case L'#': usage = 0x20; modifier = kHidModifierLeftShift; return true;
    case L'$': usage = 0x21; modifier = kHidModifierLeftShift; return true;
    case L'%': usage = 0x22; modifier = kHidModifierLeftShift; return true;
    case L'^': usage = 0x23; modifier = kHidModifierLeftShift; return true;
    case L'&': usage = 0x24; modifier = kHidModifierLeftShift; return true;
    case L'*': usage = 0x25; modifier = kHidModifierLeftShift; return true;
    case L'(': usage = 0x26; modifier = kHidModifierLeftShift; return true;
    case L')': usage = 0x27; modifier = kHidModifierLeftShift; return true;
    default: return false;
    }
}

// Ordinary-desktop fallback only. The login desktop uses Windows input
// validation and never sends the text through a second input path.
// ★ Backspaces come first, matching the order the client sends them in: the client describes
//   "N backspaces, then this text", which is how a text field is corrected.
bool type_text_via_virtual_keyboard(const remoe::protocol::TextInputHeader& header,
                                    std::span<const std::uint8_t> payload,
                                    remoe::VhidKeyboard& keyboard) {
    if (!keyboard.is_open()) return false;

    std::string error;
    for (std::uint32_t index = 0; index < header.backspaces; ++index) {
        if (!keyboard.tap(0, kHidUsageBackspace, error)) {
            append_capture_log("virtual keyboard: backspace failed - " + error);
            return false;
        }
    }

    if (payload.empty()) return true;

    const auto* bytes = reinterpret_cast<const char*>(payload.data());
    const int byte_count = static_cast<int>(payload.size());
    const int wide_length = MultiByteToWideChar(CP_UTF8, 0, bytes, byte_count, nullptr, 0);
    if (wide_length <= 0) {
        append_capture_log("virtual keyboard: text input was not valid UTF-8");
        return false;
    }
    std::wstring wide(static_cast<std::size_t>(wide_length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes, byte_count, wide.data(), wide_length);

    for (wchar_t character : wide) {
        unsigned char usage = 0;
        unsigned char modifier = 0;
        if (!hid_usage_for_character(character, usage, modifier)) {
            append_capture_log("virtual keyboard: unsupported character");
            return false;
        }
        if (!keyboard.tap(modifier, usage, error)) {
            append_capture_log("virtual keyboard: key failed - " + error);
            return false;
        }
    }
    return true;
}

// Injects UTF-8 text (and optional leading backspaces) with KEYEVENTF_UNICODE so
// characters the scan-code path cannot represent still reach the focused control.
bool inject_text_input(const remoe::protocol::TextInputHeader& header,
                       std::span<const std::uint8_t> payload,
                       bool& injection_warning_shown,
                       bool default_desktop,
                       remoe::VhidKeyboard& virtual_keyboard,
                       bool& virtual_keyboard_tried) {
    std::vector<INPUT> inputs;

    for (std::uint32_t index = 0; index < header.backspaces; ++index) {
        INPUT down{};
        down.type = INPUT_KEYBOARD;
        down.ki.wVk = VK_BACK;
        down.ki.dwExtraInfo = static_cast<ULONG_PTR>(remoe::protocol::kInjectedInputMarker);
        inputs.push_back(down);
        INPUT up = down;
        up.ki.dwFlags = KEYEVENTF_KEYUP;
        inputs.push_back(up);
    }

    if (!payload.empty()) {
        const auto* bytes = reinterpret_cast<const char*>(payload.data());
        const int byte_count = static_cast<int>(payload.size());
        const int wide_length = MultiByteToWideChar(CP_UTF8, 0, bytes, byte_count, nullptr, 0);
        if (wide_length > 0) {
            std::wstring wide(static_cast<std::size_t>(wide_length), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, bytes, byte_count, wide.data(), wide_length);
            for (wchar_t character : wide) {
                INPUT down{};
                down.type = INPUT_KEYBOARD;
                down.ki.wScan = static_cast<WORD>(character);
                down.ki.dwFlags = KEYEVENTF_UNICODE;
                down.ki.dwExtraInfo = static_cast<ULONG_PTR>(
                    remoe::protocol::kInjectedInputMarker);
                inputs.push_back(down);
                INPUT up = down;
                up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
                inputs.push_back(up);
            }
        } else {
            std::cerr << "Warning: remote text input was not valid UTF-8; nothing injected\n";
        }
    }

    if (inputs.empty()) return true;
    // InputDesktopThread has attached before dispatch. Never retarget a rejected batch.
    SetLastError(ERROR_SUCCESS);
    const UINT sent = SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
    if (sent == inputs.size()) return true;
    const DWORD paste_error = GetLastError();
    // Keep the existing fallback only on the ordinary desktop. Do not retry
    // partial input or forward login text through a second input method.
    if (default_desktop && sent == 0) {
        // Lazily opened only if ordinary desktop input failed.
        if (!virtual_keyboard_tried) {
            virtual_keyboard_tried = true;
            std::string open_error;
            if (virtual_keyboard.open(open_error)) {
                append_capture_log("virtual keyboard: opened for secure-desktop input");
            } else {
                append_capture_log("virtual keyboard: unavailable - " + open_error);
            }
        }
        if (virtual_keyboard.is_open()) {
            const bool typed = type_text_via_virtual_keyboard(header, payload, virtual_keyboard);
            append_capture_log(std::string("text input via virtual keyboard: ") +
                               (typed ? "ok" : "FAILED") + " desktop=" +
                               remoe::SecureDesktop::current_desktop_name());
            if (typed) return true;
        }
    }
    if (!injection_warning_shown) {
        append_capture_log("text input rejected; err=" + std::to_string(paste_error));
        injection_warning_shown = true;
    }
    return false;
}

bool inject_input_event(const remoe::protocol::InputEvent& event,
                        std::int32_t output_left, std::int32_t output_top,
                        std::uint32_t output_width, std::uint32_t output_height,
                        std::unordered_set<std::uint32_t>& pressed_keys,
                        std::unordered_set<remoe::protocol::InputType>& pressed_buttons,
                        bool& injection_warning_shown) {
    using remoe::protocol::InputType;
    INPUT input{};
    const bool release = (event.flags & remoe::protocol::kInputRelease) != 0;
    if (event.type == InputType::MouseMove) {
        if (event.flags != 0 || event.value1 < 0 || event.value1 > 65535 ||
            event.value2 < 0 || event.value2 > 65535) return false;
        const std::int64_t desktop_x = output_left +
            static_cast<std::int64_t>(event.value1) * (output_width - 1) / 65535;
        const std::int64_t desktop_y = output_top +
            static_cast<std::int64_t>(event.value2) * (output_height - 1) / 65535;
        const int virtual_left = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int virtual_top = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int virtual_width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const int virtual_height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (virtual_width <= 1 || virtual_height <= 1) return false;
        input.type = INPUT_MOUSE;
        input.mi.dx = static_cast<LONG>((desktop_x - virtual_left) * 65535 / (virtual_width - 1));
        input.mi.dy = static_cast<LONG>((desktop_y - virtual_top) * 65535 / (virtual_height - 1));
        input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    } else if (event.type == InputType::MouseMoveRelative) {
        if (event.flags != 0 || event.value1 < -32768 || event.value1 > 32767 ||
            event.value2 < -32768 || event.value2 > 32767) return false;
        input.type = INPUT_MOUSE;
        input.mi.dx = event.value1;
        input.mi.dy = event.value2;
        input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_MOVE_NOCOALESCE;
    } else if (event.type >= InputType::MouseLeft && event.type <= InputType::MouseX2) {
        if ((event.flags & ~remoe::protocol::kInputRelease) != 0) return false;
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = mouse_button_flag(event.type, release);
        if (event.type == InputType::MouseX1) input.mi.mouseData = XBUTTON1;
        if (event.type == InputType::MouseX2) input.mi.mouseData = XBUTTON2;
        if (release) pressed_buttons.erase(event.type);
        else pressed_buttons.insert(event.type);
    } else if (event.type == InputType::MouseWheel ||
               event.type == InputType::MouseHorizontalWheel) {
        if (event.flags != 0 || event.value1 < -32768 || event.value1 > 32767) return false;
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = event.type == InputType::MouseWheel ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
        input.mi.mouseData = static_cast<DWORD>(event.value1);
    } else if (event.type == InputType::Keyboard) {
        if ((event.flags & ~(remoe::protocol::kInputRelease |
                             remoe::protocol::kInputExtendedKey)) != 0 ||
            event.value1 <= 0 || event.value1 > 0x1FF) return false;

        // ★★★ Win+L, recognised HERE rather than forwarded as two keystrokes.
        //
        // WHY NOT JUST INJECT IT: win32k acts on a chord only while the modifier is genuinely
        // held, and "genuinely" is measured against a real keyboard's timing. The client's events
        // travel over a network, so a legitimate Win+L arrives as whatever the link delivered.
        // Measured 2026-10-25 on this machine, twice:
        //
        //     Win down .... 485 ms .... L down ... 11 ms ... L up .... 3.2 s .... Win up
        //
        // The L tap was too short and the machine typed a stray "L" into the remote desktop
        // instead of locking. Widening the client's gaps improved the common case but cannot fix
        // it in principle - the timing depends on the network, not on us.
        //
        // So the host recognises the intent and calls LockWorkStation(), which either locks or
        // does not; there is no timing to get wrong. This is also why it lives here and not in a
        // new protocol message: an older client that only knows how to send the chord keeps
        // working, unchanged.
        //
        // ★ Detection is "L pressed while Win is already down", using the pressed_keys set this
        //   function already maintains. It must fire on the L *press*, not the release: by the
        //   time the release arrives the user expects to be at the lock screen.
        static constexpr std::uint32_t kScanL = 0x26;
        static constexpr std::uint32_t kScanLeftWin = 0x5B | 0x10000u;   // extended
        static constexpr std::uint32_t kScanRightWin = 0x5C | 0x10000u;
        if (!release && event.value1 == kScanL &&
            (pressed_keys.count(kScanLeftWin) != 0 || pressed_keys.count(kScanRightWin) != 0)) {
            // ★★★ RELEASE ANY WIN STILL RECORDED AS HELD, BEFORE ASKING TO LOCK.
            //
            // The client sends the chord as four separate events: Win down, L down, L up, Win up,
            // 40 ms apart (RemoteKeySender.sendShortcut). There is no acknowledgement on the control
            // channel, so an event can simply be lost - and the Win *release* is the one whose loss
            // is invisible until much later: pressed_keys keeps the Win as held forever.
            //
            // Measured 2026-10-26 00:22, user pressing 锁屏 Win+L four times in a row:
            //
            //     00:21:34.420  Win down (flags=2)     <- its release never arrived
            //     00:22:01.140  L up   (flags=1)  x4   <- every L PRESS was lost; only releases came
            //     00:22:03.139  Win up (flags=3)       <- finally, 2 s after the chord
            //
            // Each of those four L releases still matched "Win is down" from the stale set, so the
            // branch fired four times in 1.4 s. LockWorkStation() returned TRUE every time and the
            // workstation never locked (no Security 4800 event). Windows decides whether to honour
            // the lock request against the REAL keyboard state, and a Win the OS still considers
            // physically held leaves the session in a state where the request is accepted and
            // dropped - the same "returns TRUE, does nothing" shape the project recorded for
            // LockWorkStation earlier tonight.
            //
            // Compare the run that DID lock (23:43:49): Win down arrived, then L down arrived, and
            // the lock happened 30 ms later. The difference is not the code, it is whether the
            // chord arrived intact.
            //
            // So: release every Win we still believe is down, and clear it, before locking. A real
            // Win-up for a key that is not down is a no-op in Windows, so this cannot break anything
            // - it only removes a lie we told ourselves.
            static constexpr WORD kScanWinCodes[2] = {0x5B, 0x5C};
            INPUT release_win[2]{};
            UINT release_count = 0;
            bool cleared_stale = false;
            for (const WORD scan : kScanWinCodes) {
                const std::uint32_t recorded =
                    static_cast<std::uint32_t>(scan) | 0x10000u;   // extended
                if (pressed_keys.count(recorded) == 0) continue;
                INPUT& key_up = release_win[release_count++];
                key_up.type = INPUT_KEYBOARD;
                key_up.ki.wScan = scan;
                key_up.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP;
                pressed_keys.erase(recorded);
                cleared_stale = true;
            }
            if (release_count != 0) {
                SendInput(release_count, release_win, sizeof(INPUT));
            }

            const BOOL locked = LockWorkStation();
            append_capture_log(std::string("lock: Win+L detected - ") +
                               (locked ? "LockWorkStation ok"
                                       : "LockWorkStation FAILED (no interactive desktop?)") +
                               (cleared_stale ? " (released a Win the client left held)" : ""));
            // ★ Swallowed on purpose: the chord was the request, not the keystroke. Injecting an
            //   "L" as well would leave a stray character in whatever had focus after the unlock.
            return true;
        }
        // ★ Also swallow the L RELEASE of a chord whose press we just consumed.
        //
        // The four events arrive separately and independently, so the release of a chord we already
        // acted on still arrives afterwards. Injecting it types nothing (a key-up alone is not a
        // character) but it does reach whatever now has focus, and after the lock that is the logon
        // UI or the first app restored. Measured 2026-10-26 00:22: all four L releases of four
        // attempted chords were injected into the desktop
        // ("[input] type=9 value1=38 flags=1 scan=0x26 injected=ok").
        //
        // Conditional on "Win is still down" so an ordinary 'L' typed and released on its own still
        // reaches the remote desktop untouched: without that guard, this would swallow the release
        // of every L the user ever types while a Win happens to be recorded as held.
        if (event.value1 == kScanL && pressed_keys.count(kScanLeftWin) != 0) return true;

        input.type = INPUT_KEYBOARD;
        input.ki.wScan = static_cast<WORD>(event.value1);
        input.ki.dwFlags = KEYEVENTF_SCANCODE;
        if (release) input.ki.dwFlags |= KEYEVENTF_KEYUP;
        if (event.flags & remoe::protocol::kInputExtendedKey) {
            input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        }
        const std::uint32_t key = static_cast<std::uint32_t>(event.value1) |
            ((event.flags & remoe::protocol::kInputExtendedKey) ? 0x10000u : 0u);
        if (release) pressed_keys.erase(key);
        else pressed_keys.insert(key);
    } else if (event.type == InputType::MouseMoveRelative) {
        // ★ The protocol reserved this value from the start — protocol.h calls it "signed mouse
        // deltas" — but it was never implemented, so the only way to move the pointer was
        // ABSOLUTE, over the whole virtual desktop. That is right for a desktop and wrong for a
        // 3D game: a game clips the cursor to its window and reads RELATIVE deltas, so absolute
        // injection just drifts inside the clip box. That is the reported "the mouse floats
        // freely". This branch is what makes client-side mouse capture possible.
        if (event.flags != 0 || event.value1 < -32768 || event.value1 > 32767 ||
            event.value2 < -32768 || event.value2 > 32767) return false;
        input.type = INPUT_MOUSE;
        input.mi.dx = event.value1;
        input.mi.dy = event.value2;
        input.mi.dwFlags = MOUSEEVENTF_MOVE; // relative — MOUSEEVENTF_ABSOLUTE must NOT be set
        // Button state is deliberately untouched: relative motion never changes it.
    } else {
        return false;
    }
    // ★★★ 2026-10-23 FIXED: the marker used to be written through the WRONG union member.
    //
    // INPUT is a union of MOUSEINPUT / KEYBDINPUT / HARDWAREINPUT, and dwExtraInfo sits at
    // a different offset in each (MOUSEINPUT 20, KEYBDINPUT 12). The old code always wrote
    // `input.mi.dwExtraInfo`, so for every KEYBOARD event it wrote 8 bytes at the mouse
    // offset - landing past the end of the keyboard member and corrupting whatever followed.
    //
    // Measured cost, from the lock-screen injection matrix on 2026-10-23 19:21:
    //     vk F24, no flags          -> ACCEPTED
    //     scan F24, no flags        -> ACCEPTED
    //     vk F24 + marker           -> refused (Win32 5)
    //     scan F24 + marker         -> refused (Win32 5)
    // Same desktop, same thread, same call - the ONLY difference is the marker. So the
    // marker was not merely decorative: it made otherwise-accepted keystrokes fail.
    //
    // It is still valuable (it identifies our own input so a same-machine client does not
    // echo it back), so it is set on the CORRECT member per event type below.
    const ULONG_PTR marker = static_cast<ULONG_PTR>(remoe::protocol::kInjectedInputMarker);
    // Set the marker on the member that matches the event type. See the long note above:
    // writing it through mi for a keyboard event corrupts the keyboard struct and makes
    // an otherwise-accepted keystroke fail with ERROR_ACCESS_DENIED.
    if (input.type == INPUT_KEYBOARD) {
        input.ki.dwExtraInfo = marker;
    } else {
        input.mi.dwExtraInfo = marker;
    }
    // Never replay an event on another desktop after an access failure.
    SetLastError(ERROR_SUCCESS);
    const bool injected = SendInput(1, &input, sizeof(input)) == 1;
    const DWORD injection_error = injected ? ERROR_SUCCESS : GetLastError();
    if (!injected && !injection_warning_shown) {
        // Never log scan codes, event values or login text.
        append_capture_log("remote input rejected; err=" + std::to_string(injection_error));
        injection_warning_shown = true;
    }
    return true;
}

void release_remote_inputs(std::unordered_set<std::uint32_t>& pressed_keys,
                           std::unordered_set<remoe::protocol::InputType>& pressed_buttons) {
    std::vector<INPUT> inputs;
    inputs.reserve(pressed_keys.size() + pressed_buttons.size());
    for (std::uint32_t key : pressed_keys) {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wScan = static_cast<WORD>(key & 0xFFFFu);
        input.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
        input.ki.dwExtraInfo = static_cast<ULONG_PTR>(
            remoe::protocol::kInjectedInputMarker);
        if (key & 0x10000u) input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        inputs.push_back(input);
    }
    for (auto button : pressed_buttons) {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = mouse_button_flag(button, true);
        input.mi.dwExtraInfo = static_cast<ULONG_PTR>(
            remoe::protocol::kInjectedInputMarker);
        if (button == remoe::protocol::InputType::MouseX1) input.mi.mouseData = XBUTTON1;
        if (button == remoe::protocol::InputType::MouseX2) input.mi.mouseData = XBUTTON2;
        inputs.push_back(input);
    }
    if (!inputs.empty()) {
        // The input worker releases on its previous desktop before leaving it.
        SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
    }
    pressed_keys.clear();
    pressed_buttons.clear();
}

// Keeps the virtual display in step with the physical ones when --manage-vdd is
// set: the virtual display is started while no physical monitor is attached (so
// a headless machine still has a desktop to capture) and stopped while one is
// (so the desktop is not widened onto a screen nobody can see).
//
// Called once at startup and again periodically from the session loop, which is
// what makes "turn the monitor off while a session is running" work. Every
// failure is logged and swallowed: a host that cannot manage the device keeps
// running and capturing whatever is present.
// What --manage-vdd would do right now, as a word. Kept next to
// apply_virtual_display_policy() and phrased from the same two inputs so the
// diagnostic printed by --list-displays cannot drift from the decision the
// session loop actually takes.
std::string virtual_display_decision(std::uint32_t usable, bool virtual_up,
                                     bool no_usable_display = false) {
    return remoe::describe_display_action(
        remoe::VirtualDisplayManager::decide_action(usable, virtual_up, no_usable_display),
        usable, virtual_up, no_usable_display);
}

std::string describe_virtual_display_decision() {
    // --list-displays is a one-shot read-only probe with no capture running, so
    // it can never report a starved capture. It passes false explicitly to keep
    // the printed wording honest about what it actually knows.
    return virtual_display_decision(
        remoe::VirtualDisplayManager::usable_display_count(),
        remoe::VirtualDisplayManager::virtual_display_present(),
        /*capture_starved=*/false);
}

// ---- ★★★ 0.7.23: give the virtual display the mode it is standing in for ----
//
// A freshly enabled virtual display comes up in whatever mode the driver, its
// EDID or the registry happens to name. Measured on this machine: 1920x1080.
// The desktop was then 16:9 while the stream announced the 21:9 size of the
// panel it replaced, so the phone stretched the picture AND mapped touches into
// the wrong coordinate space. Setting the mode by hand in Windows Settings fixed
// both - this does that step automatically.
//
// The mode to copy is the CAPTURE TARGET's: whatever --output points at is the
// screen the user actually wants to see, so that is the shape the virtual
// display should take when that screen goes away.
//
// ★ Only remembered while the virtual display is DOWN. Once it is up the capture
// target can BE the virtual display, and copying its mode back onto itself would
// make the value drift instead of holding a snapshot of the real panel.
namespace {

// \.\DISPLAYnn is ASCII, so a plain narrowing is exact; spelling it out keeps the
// compiler from warning (C4244) about construction from wide iterators.
inline std::string narrow_ascii(const std::wstring& text) {
    std::string out;
    out.reserve(text.size());
    for (const wchar_t c : text) out.push_back(static_cast<char>(c));
    return out;
}

// Real UTF-8 conversion, for text that leaves this process: a monitor's
// description can be non-ASCII ("通用即插即用监视器" and similar localised
// strings are normal), and narrow_ascii() would mangle it into a byte per
// character that the client cannot decode. Everything the client parses as a
// string goes through here.
inline std::string wide_to_utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
                                         static_cast<int>(text.size()), nullptr, 0,
                                         nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                        out.data(), size, nullptr, nullptr);
    return out;
}

struct PanelMode {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t refresh = 0;
    bool known = false;
};

PanelMode g_panel_mode;              // the screen being replaced, as last seen
bool g_apply_mode_pending = false;   // set by a successful enable
std::chrono::steady_clock::time_point g_apply_mode_deadline{};
std::vector<std::wstring> g_outputs_before_enable;

void remember_panel_mode(const Options& options) {
    // ★★ Which screen's shape should the virtual display take? THE LARGEST ONE
    // EVER SEEN, and never a smaller one afterwards.
    //
    // Measured 2026-09-27: the first attempt took the largest screen PRESENT, and
    // the result was 1920x1080 - because the user switches his 21:9 panel off
    // first, so by the time the policy runs there is nothing left but the small
    // secondary screen. The panel the virtual display is standing in for is the
    // one that just disappeared, and its size has to be remembered from before
    // that happened. Comparing against what is already remembered and keeping the
    // larger is enough: the 21:9 panel is seen while it is still on, and a later
    // glimpse of the 1080p screen can no longer overwrite it.
    //
    // ★ This also settles "the physical screen keeps its native resolution": the
    // remembered mode IS a real panel's, taken from Windows rather than invented.
    const auto outputs = remoe::enumerate_display_outputs();
    const remoe::DisplayOutput* best = nullptr;
    for (const auto& output : outputs) {
        if (!output.attached || !output.has_monitor) continue;
        if (output.width == 0 || output.height == 0) continue;
        if (!best || static_cast<std::uint64_t>(output.width) * output.height >
                         static_cast<std::uint64_t>(best->width) * best->height) {
            best = &output;
        }
    }
    (void)options;
    if (!best) return;
    const std::uint64_t candidate =
        static_cast<std::uint64_t>(best->width) * best->height;
    const std::uint64_t remembered =
        static_cast<std::uint64_t>(g_panel_mode.width) * g_panel_mode.height;
    if (g_panel_mode.known && candidate <= remembered) return;   // keep the bigger one
    // ★ Still worth keeping the monotonic rule: it costs nothing, and it means a
    // session that has SEEN the big panel can still promote the virtual display
    // to that size later even if the big panel is off by then.
    g_panel_mode.width = best->width;
    g_panel_mode.height = best->height;
    g_panel_mode.refresh = 0;   // let Windows pick a rate this panel really offers
    g_panel_mode.known = true;
}

// ★★★ 0.7.27 —— 用户给的三步法，而且"谁是主"这一点他说对了：
//
//   1. 现在实际输出的是什么分辨率？
//   2. 现在系统渲染的是什么分辨率？
//   3. 两者不一致 -> 把系统改成输出分辨率。
//
// 关键在于：**实体屏绝不能改**（系统说了算，流跟着它走 —— 那是 refresh_geometry 干的活），
// **而虚拟屏是我们的**（我们说了算，系统跟着我们走）。这两条方向相反，之前一直混在一起。
//
// 实测 2026-09-27：虚拟屏起来是 3440x1440（vdd_settings.xml 第一条），Windows 随后把
// 1080p 从注册表恢复回来（用户之前手动设过），于是桌面掉到 16:9，而上游都以为还是 21:9；
// 0.7.26 的"只往上调"在这种情形下等于什么都不做 —— 日志里连着三次 kept at，
// 系统分辨率在 1080p/3440x1440 之间来回跳。
//
// ★ 不会振荡：目标是**一次记住的固定数字**，不是"设了它就会变"的值。
struct VddIntent {
    std::wstring device_name;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool known = false;
};
VddIntent g_vdd_intent;

// ★★★ 0.8.8: 一把锁 + 一个共享的静默期，给"会话循环"和"空闲看门狗"两条线程用。
//
// 0.8.7 及以前，整套虚拟屏策略只有一个调用者（会话循环），所以 apply_virtual_display_policy()
// 里的 settle 计时可以是函数内的 static，g_vdd_intent 也不需要保护。0.8.8 加了第二个调用者
// （见 apply_idle_virtual_display_policy），两个线程会碰同一台显示设备、同一份
// g_vdd_intent / g_panel_mode —— 没有锁时一次并发的 enable/disable 就能把设备栈留在
// 半切换状态（正是 0.4.x 用 pnputil 时踩过的那个坑）。
//
// 静默期放在这里而不是留在函数内，是因为它必须**被两条路径共享**：会话里刚 enable 过的
// 设备，空闲侧不该在 2 秒后就去关它。一次真实事件对应一次设备动作，这条规矩不能因为
// 换了调用者就放宽。
std::mutex g_vdd_policy_mutex;
std::chrono::steady_clock::time_point g_vdd_last_action_at{};

// ★★★ 0.8.9: 此刻有没有一块"人能走过去看"的**实体屏**？
//
// 与 usable_display_count() 只差一件事：**把虚拟屏自己减掉**。这正好是
// DisplayModesHeader 的 kDisplayModesPhysicalPresent 要回答的问题 —— 客户端靠它决定
// "开启虚拟屏"那个入口该不该出现（用户 2026-09-30 的选择：没有实体屏就隐藏）。
//
// ★ 判据与 decide_action() 里的 `others` 同源（attached && has_monitor，再减去虚拟屏），
//   不在这里另写一套 —— 两处判据漂移过一次就是"日志说 A、行为是 B"的老问题。
//
// g_vdd_intent 只在虚拟屏**被认领之后**才有效；未认领时它当然不在枚举结果里，
// 所以 `known == false` 时不减任何东西也是对的。
bool physical_display_present() {
    for (const auto& output : remoe::enumerate_display_outputs()) {
        if (!output.attached || !output.has_monitor) continue;
        if (g_vdd_intent.known && output.device_name == g_vdd_intent.device_name) continue;
        return true;
    }
    return false;
}

// ★★★ 0.8.11: 把"要抓哪块屏"解析成一个**当前有效**的输出下标。
//
// 为什么需要它 —— 真机证据（2026-09-30 21:11-21:12，host 0.8.10）：
//
//   capture rebuild failed: display output index is out of range
//   capture still failing: 270 consecutive failures, backing off 2000ms
//
// **270 次连续失败，一直在重试同一个越界下标，从不回落。** 成因链：
//   ① `capture_output_index` 是 run() 级变量 —— **跨会话保持**；
//   ② 上一次会话里客户端把画面切到了虚拟屏 ⇒ 这个下标变成了虚拟屏的；
//   ③ 会话结束 ⇒ 空闲看门狗（0.8.8）把虚拟屏收走（那时有实体屏）⇒ 输出变少；
//   ④ 那个下标指向了不存在的东西 ⇒ 重建永远失败 ⇒ 黑屏。
//   而注入坐标仍在用**旧 capture 的 left/top**（虚拟屏的位置）⇒ 用户看到的正是
//   "黑屏 ＋ 鼠标在原虚拟屏的位置移动"。两个症状，一个失效的下标。
//
// ★★ 判据：**下标不是身份**（技术实现 §3.7 的不变量）—— 拓扑一变它就可能指到别的屏
//   或者什么都不指。所以"失效"必须是一次**可恢复事件**，而不是永远重试同一个数字。
//
// 回落顺序：想要的 → `fallback`（= options.output，操作员在 bat 里指定的那块）
// → 第一块"有人能看的"输出。
// ★ 不猜用户想要哪块：他想要的那块**已经不在了**，这里唯一正确的动作是**给一张画面**。
//   一块可用屏都没有时原样返回 —— 让构造失败去报出真实状态，别把"真的没屏"伪装成别的。
std::uint32_t resolve_capture_target(std::uint32_t wanted, std::uint32_t fallback) {
    const auto outputs = remoe::enumerate_display_outputs();
    const auto usable = [&outputs](std::uint32_t index) {
        for (const auto& output : outputs) {
            if (output.flat_index == index) return output.attached && output.has_monitor;
        }
        return false;
    };
    if (usable(wanted)) return wanted;
    if (wanted != fallback && usable(fallback)) return fallback;
    for (const auto& output : outputs) {
        if (output.attached && output.has_monitor) return output.flat_index;
    }
    return wanted;
}

void enforce_output_size(const char* trigger) {
    if (!g_vdd_intent.known || g_vdd_intent.device_name.empty()) return;
    for (const auto& output : remoe::enumerate_display_outputs()) {
        if (!output.attached || !output.has_monitor) continue;
        if (output.device_name != g_vdd_intent.device_name) continue;
        // 1) 我们输出的尺寸   2) 系统渲染的尺寸
        const std::uint32_t out_w = g_vdd_intent.width;
        const std::uint32_t out_h = g_vdd_intent.height;
        const std::uint32_t sys_w = output.width;
        const std::uint32_t sys_h = output.height;
        if (sys_w == out_w && sys_h == out_h) return;   // 3) 一致 -> 不动
        remoe::set_display_geometry(output.device_name, out_w, out_h, 0);
        append_capture_log(
            std::string("[") + trigger + "] virtual display: system renders " +
            std::to_string(sys_w) + "x" + std::to_string(sys_h) + " but the output is " +
            std::to_string(out_w) + "x" + std::to_string(out_h) +
            ", asked Windows to render the output size");
        return;
    }
}

void note_enable_for_mode_apply() {
    // Remember which outputs exist now, so the one that appears later can be
    // identified as the virtual display. ★ Never identify it by index: the DXGI
    // order changes when an output comes and goes, which is the whole reason
    // this file keeps flagging index-vs-identity confusion.
    g_outputs_before_enable.clear();
    for (const auto& output : remoe::enumerate_display_outputs()) {
        g_outputs_before_enable.push_back(output.device_name);
    }
    g_apply_mode_pending = g_panel_mode.known;
    g_apply_mode_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
}

// Runs on later polls: the device takes a moment to produce its output, so this
// cannot be done in the same call as enable().
void apply_panel_mode_to_new_display(const char* trigger) {
    if (!g_apply_mode_pending) return;
    if (std::chrono::steady_clock::now() > g_apply_mode_deadline) {
        g_apply_mode_pending = false;
        return;
    }
    for (const auto& output : remoe::enumerate_display_outputs()) {
        if (!output.attached || !output.has_monitor || output.device_name.empty()) continue;
        bool seen_before = false;
        for (const auto& name : g_outputs_before_enable) {
            if (name == output.device_name) { seen_before = true; break; }
        }
        if (seen_before) continue;

        // This is the display the enable brought up.
        g_apply_mode_pending = false;
        // ★★★ 用户的三步法（0.7.27）：把虚拟屏【自己起来时的尺寸】记成"我们的输出尺寸"。
        // 那就是 vdd_settings.xml 第一条给的值（本机 3440x1440），也是我们有意选的尺寸。
        // 之后只要系统渲染和它不一致，就把它改回来 —— 见 enforce_output_size()。
        g_vdd_intent.device_name = output.device_name;
        g_vdd_intent.width = output.width;
        g_vdd_intent.height = output.height;
        g_vdd_intent.known = true;

        // ★★★ ONLY EVER MAKE IT BIGGER. The mode the virtual display comes up in
        // is our own driver default (vdd_settings.xml's first entry - 3440x1440 on
        // this machine) and that is already the right answer most of the time.
        // Overwriting it with a smaller remembered mode is a downgrade: measured
        // 2026-09-27 the host came up at 3440x1440 and this code then set it to
        // 1920x1080, because the only panel left when the snapshot was taken was
        // the small secondary one. The user's own reading was right - that
        // 3440x1440 came from the driver default, not from anything the host
        // worked out about his screens.
        //
        // So: the virtual display may be promoted to the size of a bigger panel,
        // and may never be demoted below what it already is.
        const std::uint64_t wanted =
            static_cast<std::uint64_t>(g_panel_mode.width) * g_panel_mode.height;
        const std::uint64_t current =
            static_cast<std::uint64_t>(output.width) * output.height;
        if (wanted <= current) {
            append_capture_log(
                std::string("[") + trigger + "] virtual display kept at " +
                std::to_string(output.width) + "x" + std::to_string(output.height) +
                " (already at least the largest screen this session has seen)");
            return;
        }
        const bool ok = remoe::set_display_geometry(output.device_name, g_panel_mode.width,
                                                    g_panel_mode.height, g_panel_mode.refresh);
        append_capture_log(
            std::string("[") + trigger + "] virtual display " +
            (ok ? "mode set to " : "mode request REJECTED, wanted ") +
            std::to_string(g_panel_mode.width) + "x" + std::to_string(g_panel_mode.height) +
            " on " + narrow_ascii(output.device_name) +
            (ok ? " (copied from the screen it replaces)" : ""));
        return;
    }
}

// ★★★ 0.7.31 —— 认领兜底：把"虚拟屏当前是哪个输出"认出来。
//
// apply_panel_mode_to_new_display() 靠"启用前后的输出名差集"识别虚拟屏，这有两个
// 覆盖不到的情形：
//   ① 本进程启动时虚拟屏**已经在跑**（上一轮退出时没关、或用户在别处开的）
//      —— 从来没有过"启用前"的集合，差集无从谈起；
//   ② 设备起来得比 note 还快 —— 差集里两边都有它，等于没差集。
// 这两种情况下 g_vdd_intent 都不会被填，而它是 enforce_output_size() 与
// 客户端分辨率功能共同的地基。所以补一条保守的兜底。
//
// 判据（刻意保守，宁可认不出来也不要认错）：
//   虚拟屏设备在运行 + **可用的显示器恰好只剩一个** ⇒ 那一个只能是虚拟屏。
// 理由与 decide_action() 的 `others == 0` 同源：Parsec / Oray / Meta 这些软件
// 适配器没启用时不会 attached，实体屏关掉电源后它的输出也带不上监视器设备
// （has_monitor=false）—— 所以"唯一可用"和"只剩虚拟屏"在这台机器上是一回事，
// 日志里的 `keep enabled (it is the only display left)` 就是这个状态。
//
// ★ 为什么认错也不至于改真屏：调用方在真正改分辨率前还要求
//   `virtual_display_present()` 为真、且目标输出仍 attached && has_monitor。
//   而虚拟屏**每次启用都会换一个 \\.\DISPLAYnn**，旧名字在它关掉后不可能再指向它。
void adopt_virtual_display_when_alone(const char* trigger) {
    if (g_vdd_intent.known) return;
    if (!remoe::VirtualDisplayManager::virtual_display_present()) return;
    const auto outputs = remoe::enumerate_display_outputs();
    const remoe::DisplayOutput* only = nullptr;
    std::uint32_t usable = 0;
    for (const auto& output : outputs) {
        if (!output.attached || !output.has_monitor) continue;
        ++usable;
        only = &output;
    }
    // ★ 不打印"我看到几个"那一行：这个函数每轮都会跑，只在真认领时才说话。
    //   （宁可安静，也不要把 capture.log 淹掉。）
    if (usable != 1 || only == nullptr || only->device_name.empty()) return;
    if (only->width == 0 || only->height == 0) return;
    g_vdd_intent.device_name = only->device_name;
    g_vdd_intent.width = only->width;
    g_vdd_intent.height = only->height;
    g_vdd_intent.known = true;
    append_capture_log(std::string("[") + trigger +
                       "] virtual display adopted as the only usable display: " +
                       narrow_ascii(only->device_name) + " at " +
                       std::to_string(only->width) + "x" + std::to_string(only->height));
}

} // namespace

void apply_virtual_display_policy(const Options& options, const char* trigger,
                                  bool no_usable_display,
                                  bool client_keeps_virtual_display = false) {
    if (!options.manage_vdd) return;

    // ★★★ 0.8.8: 这条策略现在有两个调用者 —— 本会话循环，以及无关会话的空闲看门狗
    // （见 apply_idle_virtual_display_policy）。两者操作同一台显示设备和同一份
    // g_vdd_intent / g_panel_mode，所以整个函数体在锁里跑。
    std::lock_guard policy_lock(g_vdd_policy_mutex);

    // ★★ Refuse to touch the device again until the previous change has
    // settled. Without this the policy can act on every poll, and a device
    // start/stop takes seconds: the log showed enable/disable alternating four
    // times, after which an enable failed outright. One real event must map to
    // one device action. The decision is still
    // recomputed every poll (and still logged), so the operator can see what
    // the host wants while it waits.
    //
    // ★ 0.8.8: the timestamp moved out of this function (g_vdd_last_action_at)
    // so the idle watchdog honours the SAME settle window. Two threads each
    // holding their own idea of "the last action" would hand the device twice
    // the transitions for one real event.
    const auto now_for_settle = std::chrono::steady_clock::now();
    const bool settled = now_for_settle - g_vdd_last_action_at >= kVirtualDisplaySettleAfter;

    // ★★ How many display outputs were attached the last time the virtual
    // display was DOWN, i.e. how many real screens this machine had before we
    // brought the virtual display up.
    //
    // decide_action() needs it because a powered-off panel whose cable is still
    // plugged in keeps its DXGI output attached: the count alone cannot say
    // whether the monitor came back or is simply dead, and "frames are flowing"
    // cannot either - they flow because the virtual display is what the capture
    // ends up grabbing. Comparing against this baseline does: no increase means
    // no real screen ever appeared, so the virtual display stays up.
    //
    // Only meaningful while the virtual display is down, so it is refreshed on
    // every poll in which it is, and frozen (deliberately) while it is up.
    const std::uint32_t usable = remoe::VirtualDisplayManager::usable_display_count();
    const bool virtual_up = remoe::VirtualDisplayManager::virtual_display_present();
    std::string error;

    // ★★★ 0.7.23: keep a snapshot of the screen the virtual display will stand
    // in for (only while it is down - see the note on remember_panel_mode), and
    // give the mode to a virtual display that has just appeared.
    if (!virtual_up) {
        // 虚拟屏不在：忘掉上一轮的意图（设备名每次启用都会变）
        g_vdd_intent.known = false;
        // ★★★ 0.7.31 —— 这一句曾经漏了，而且漏得很安静：
        // remember_panel_mode() 还在（函数体完好），但**全文件没有任何调用点**。
        // 后果链：g_panel_mode.known 恒为 false
        //        ⇒ note_enable_for_mode_apply() 里 g_apply_mode_pending = false
        //        ⇒ apply_panel_mode_to_new_display() 每轮第一行就 early-return
        //        ⇒ g_vdd_intent 永远是 unknown。
        // 而 g_vdd_intent 同时是两样东西的地基：
        //   ① enforce_output_size()（0.7.27 的三步法）—— 一直在空转；
        //   ② 客户端自选分辨率 —— 面板永远报"不可调"。
        // ★ 上一版之所以"看起来没问题"，是因为 vdd_settings.xml 第一条本来就
        //   是 3440x1440，正好等于它想设的值，所以空转看不出来。
        // "被取代的那块屏"只能在虚拟屏**关着**的时候记 —— 就是这里。
        remember_panel_mode(options);
    }
    apply_panel_mode_to_new_display(trigger);
    // ★ 差集没认出来时的兜底（启动时虚拟屏已在跑、或设备起来得比 note 还快）。
    adopt_virtual_display_when_alone(trigger);
    if (virtual_up) enforce_output_size(trigger);   // ★ 用户的三步法，每轮都查一次

    // The decision itself lives in VirtualDisplayManager::decide_action() so it
    // can be unit tested without a desktop; this function only carries it out.
    const auto policy_action = remoe::VirtualDisplayManager::decide_action(
        usable, virtual_up, no_usable_display);

    // ★★★ 0.8.10: 客户端请求"保持虚拟屏"的**完整**语义（开 ＋ 按住）在
    //   VirtualDisplayManager::apply_client_request() 里 —— 它是一个**可单测的纯函数**，
    //   因为"写一半"正是 0.8.9 犯的错（只按住、没开起来），而这种错的表现是
    //   "按了按钮完全没反应"，没有任何报错、日志里也看不出错。
    //
    // `enable_for_client` 在这里单独留一份，**只是为了日志措辞** —— 不加这一份，
    // 日志会把刚做的 enable 印成 "keep disabled (a physical monitor is attached ...)"。
    const bool enable_for_client = client_keeps_virtual_display && !virtual_up;
    const auto action = remoe::VirtualDisplayManager::apply_client_request(
        policy_action, virtual_up, client_keeps_virtual_display);

    // ★★★ 0.8.9: 客户端明确要求"这次会话把虚拟屏留着" ⇒ 覆盖 Disable 分支。
    //
    // 位置刻意放在**判据之后、动作之前**：判据照常算，日志里仍然看得到"主机本来想关"，
    // 只是不执行。这样"主机认为该怎么办"和"实际做了什么"在日志里是分开的两件事，
    // 排查时不会互相掩盖 —— 这个项目已经因为"日志说了 A、行为是 B"难过好几次了。
    //
    // ★ 只在**状态变化**时记一行。这个函数在会话里每 2 秒跑一次，每轮都写会把
    //   capture.log 淹掉（铁律：宁可安静，也别把唯一的证据淹了）。
    //
    // ★ 空转（虚拟屏已经关了、或实体屏消失了）时 suppressing 自然变 false，
    //   于是"回到自动策略"也会留下一条记录 —— 那正是需要看见的时刻。
    // ★ 判据用 **policy_action**（策略原本想干什么），**不是** action（已被请求改过的结果）：
    //   这一行要说的是"策略本来要关、被请求按住了"。
    const bool suppressing =
        client_keeps_virtual_display &&
        policy_action == remoe::VirtualDisplayManager::DisplayAction::Disable;
    static bool last_suppressed = false;
    if (suppressing != last_suppressed) {
        last_suppressed = suppressing;
        append_capture_log(
            suppressing
                ? std::string("[") + trigger +
                      "] virtual display: NOT taking it down - the client asked for it to stay "
                      "up for this session (the policy alone would have said: " +
                      virtual_display_decision(usable, virtual_up, no_usable_display) + ")"
                : std::string("[") + trigger +
                      "] virtual display: back on the automatic policy (the client's request no "
                      "longer applies)");
    }
    if (suppressing) return;

    if (action == remoe::VirtualDisplayManager::DisplayAction::Disable) {
        if (!settled) {
            // Still absorbing the previous change. Log the intent so a reader
            // can tell "waiting" from "nothing to do", and leave the device up
            // meanwhile: a redundant virtual display is far less harmful than a
            // device left half-toggled.
            append_capture_log(std::string("[") + trigger +
                               "] virtual display want to disable, waiting for the previous "
                               "change to settle");
            return;
        }
        if (!remoe::VirtualDisplayManager::disable(error)) {
            append_capture_log(std::string("[") + trigger +
                               "] virtual display disable failed: " + error);
            return;
        }
        g_vdd_last_action_at = std::chrono::steady_clock::now();
        append_capture_log(std::string("[") + trigger + "] virtual display " +
                           virtual_display_decision(usable, virtual_up, no_usable_display));
        return;
    }
    if (action == remoe::VirtualDisplayManager::DisplayAction::Enable) {
        if (!settled) {
            append_capture_log(std::string("[") + trigger +
                               "] virtual display want to enable, waiting for the previous "
                               "change to settle");
            return;
        }
        if (!remoe::VirtualDisplayManager::enable(error)) {
            append_capture_log(std::string("[") + trigger +
                               "] virtual display enable failed: " + error);
            // Count the failed attempt as an action so the next poll does not
            // immediately retry against a device stack that is still busy -
            // that is precisely how "pnputil did not finish within 30s" happens.
            g_vdd_last_action_at = std::chrono::steady_clock::now();
            return;
        }
        g_vdd_last_action_at = std::chrono::steady_clock::now();
        note_enable_for_mode_apply();
        // Say which reason fired. Both reach here, and they mean different
        // things: "nothing attached" is the ordinary headless case, while
        // "starved with N outputs attached" means Windows still believes a
        // screen is there. The wording comes from the same helper the no-op
        // path uses so the two can never drift apart.
        //
        // ★ 0.8.10: the client-requested enable needs its own sentence. Feeding it through
        // virtual_display_decision() would print "keep disabled (a physical monitor is attached
        // and the capture is healthy)" — i.e. the log would say "left alone" about the one action
        // it just took. Contradictory log lines are exactly what this file keeps warning about.
        append_capture_log(
            std::string("[") + trigger + "] virtual display " +
            (enable_for_client
                 ? std::string("enable (the client asked for the virtual screen)")
                 : virtual_display_decision(usable, virtual_up, no_usable_display)));
        return;
    }
    // The two remaining states need no action:
    //   virtual_up && attached == 1  -> only the virtual display is attached,
    //                                   which is the headless case it exists for;
    //   !virtual_up && attached >= 1 -> a real monitor is attached already.
    // Kept in step with virtual_display_decision() above, which --list-displays
    // prints; see the note there.
    append_capture_log(std::string("[") + trigger + "] virtual display " +
                       virtual_display_decision(usable, virtual_up, no_usable_display));
}

// ★★★ 0.8.8 —— 没有客户端连接时的虚拟屏策略：**只关，不开**。
//
// 为什么需要它
// ------------
// 0.8.7 及以前，这套策略只在两个地方跑：进程启动时一次，以及**会话循环里每 2 秒**一次。
// 第二个地方是问题的全部：没有客户端连进来时，host 阻塞在 establish_managed_host_webrtc()
// 里等对端的 offer —— 那个 while (session_running && control_channel->is_open()) 循环
// 根本没进入。于是"host 挂着但没人连 + 用户打开实体屏电源"这个组合没有任何轮询，
// 虚拟屏就一直留在桌面上，非要等到下次有人远程连进来才被会话循环收走。
// 这正是用户 2026-09-30 报告的现象，也解释了为什么它只在"未远程连接状态"下发生。
//
// 为什么只关不开
// --------------
// 用户的选择（2026-09-30，明确回答）：无连接时不主动开虚拟屏。开着的虚拟屏会把桌面
// 拉宽、把窗口挤到一块看不见的屏上，而"人在电脑前、没在远程"的时候没有任何理由承担
// 这个代价。开虚拟屏这件事仍然只在远程连接里发生（会话循环，见上）。
// 关的那一半则是无条件正确的：实体屏已经回来了，虚拟屏就是多余的。
//
// 判据直接复用 decide_action()，把 no_usable_display 固定传 false —— 那正是"永不走
// Enable 分支"的表达方式（Enable 只在 no_usable_display 为真时返回，见
// virtual_display.cpp）。这条契约由 tests/virtual_display_decision_test.cpp 钉住，
// 别在这里另写一份判定。
//
// 日志：这个函数每 2 秒跑一次，所以只在**状态发生变化**或**真的动了设备**时说话。
// capture.log 是这台机器上唯一能读的证据，把它淹掉比少说几句糟得多。
void apply_idle_virtual_display_policy(const Options& options, const char* trigger) {
    if (!options.manage_vdd) return;

    // 与会话循环共用同一把锁、同一个静默期（见 g_vdd_last_action_at 的注释）。
    std::lock_guard policy_lock(g_vdd_policy_mutex);

    const std::uint32_t usable = remoe::VirtualDisplayManager::usable_display_count();
    const bool virtual_up = remoe::VirtualDisplayManager::virtual_display_present();

    // ★ 只有 (usable, virtual_up) 真的变了才说一句话。静默在这里不是偷懒，是必需的：
    //   一个每 2 秒跑一次的函数若每轮都打一行，一晚上就是几万行。
    static std::uint32_t reported_usable = 0;
    static bool reported_virtual_up = false;
    static bool reported_once = false;
    const bool state_changed =
        !reported_once || reported_usable != usable || reported_virtual_up != virtual_up;
    reported_once = true;
    reported_usable = usable;
    reported_virtual_up = virtual_up;
    if (state_changed) {
        append_capture_log(std::string("[") + trigger +
                           "] displays while no session is connected: usable=" +
                           std::to_string(usable) + " virtual=" + (virtual_up ? "up" : "down"));
    }

    const auto action = remoe::VirtualDisplayManager::decide_action(
        usable, virtual_up, /*no_usable_display=*/false);
    if (action != remoe::VirtualDisplayManager::DisplayAction::Disable) return;

    // 静默期：一次真实事件对应一次设备动作，和会话循环共用同一个起点。
    const auto now = std::chrono::steady_clock::now();
    if (now - g_vdd_last_action_at < kVirtualDisplaySettleAfter) return;

    std::string error;
    if (!remoe::VirtualDisplayManager::disable(error)) {
        // 同一个失败只说一次，否则一个持续的权限问题会每 2 秒刷一行。
        static std::string reported_error;
        if (reported_error != error) {
            reported_error = error;
            append_capture_log(std::string("[") + trigger +
                               "] virtual display disable failed: " + error);
        }
        return;
    }
    g_vdd_last_action_at = std::chrono::steady_clock::now();
    append_capture_log(std::string("[") + trigger +
                       "] virtual display disabled: a physical monitor is back and no session "
                       "needs the virtual one (usable=" + std::to_string(usable) + ")");
}

// Dumps the display topology as the host's capture actually sees it.
//
// Two enumerations are printed side by side because they are NOT the same list:
//   * DXGI (EnumAdapters1 -> EnumOutputs) is the order --output indexes into,
//     and it is what DesktopCapture walks.
//   * Win32 EnumDisplayMonitors is the order the _enum_displays helper script
//     reports, which is what an operator reads when picking an index.
// When a monitor is added or removed (the virtual display coming and going is
// the usual case) the two can disagree, and that mismatch is precisely how an
// --output index ends up pointing at the wrong screen after a switch. Printing
// both makes the disagreement visible instead of a guess.
//
// Read-only: it never opens a duplication or moves the cursor.
// ★★★ 0.8.16 probe (2026-10-23): what a process can actually see on the locked desktop.
//
// The reported symptom is "the phone shows a frozen lock screen and cannot enter the PIN".
// The host log proved the mechanism - DuplicateOutput returns E_ACCESSDENIED and SendInput is
// REJECTED once Windows switches the input desktop to Winlogon - but it did NOT prove which of
// the possible fixes works. This probe answers that by measurement instead of by assumption:
//
//   1. can this process even OPEN the input desktop, and what is it called?
//   2. can a thread be switched to it (SetThreadDesktop refuses threads that own windows)?
//   3. can Desktop Duplication be created ON that desktop?
//   4. can SendInput reach it?
//
// It is a diagnostic mode, not part of the session path: no capture is installed, no signaling
// connection is made, nothing is written. Run it from a SYSTEM context (the service worker) while
// the machine is locked; an ordinary elevated process will fail step 1, and that failure is itself
// the answer to "does this need the service?".
int list_displays() {
    std::cout << "--- DXGI adapters and outputs (the order --output uses) ---\n";
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        std::cout << "  CreateDXGIFactory1 failed\n";
        return 1;
    }    std::uint32_t global_index = 0;
    for (UINT adapter_index = 0;; ++adapter_index) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(adapter_index, &adapter) == DXGI_ERROR_NOT_FOUND) break;

        DXGI_ADAPTER_DESC1 adapter_desc{};
        if (SUCCEEDED(adapter->GetDesc1(&adapter_desc))) {
            std::wcout << L"  adapter " << adapter_index << L": " << adapter_desc.Description
                       << L"  (vendor 0x" << std::hex << adapter_desc.VendorId << std::dec
                       << (adapter_desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE ? L", software" : L"")
                       << L")\n";
        }
        for (UINT local_output = 0;; ++local_output) {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(local_output, &output) == DXGI_ERROR_NOT_FOUND) break;

            DXGI_OUTPUT_DESC desc{};
            if (FAILED(output->GetDesc(&desc))) continue;
            const auto width = desc.DesktopCoordinates.right - desc.DesktopCoordinates.left;
            const auto height = desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top;
            std::wcout << L"    --output " << global_index << L"  " << desc.DeviceName << L"  "
                       << width << L"x" << height << L" @(" << desc.DesktopCoordinates.left
                       << L"," << desc.DesktopCoordinates.top << L")"
                       << (desc.AttachedToDesktop ? L" attached" : L" detached")
                       << L", rotation " << static_cast<int>(desc.Rotation) << L"\n";
            ++global_index;
        }
    }
    if (global_index == 0) std::cout << "  (no outputs)\n";
    std::cout << "  Both hosts resolve --output through this list. The GDI host used\n"
                 "  to index EnumDisplayMonitors instead, which is a different order -\n"
                 "  that is what made a GDI capture follow the wrong screen.\n";

    std::cout << "--- Win32 monitors (for reference only; not an --output order) ---\n";
    int monitor_index = 0;
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR monitor, HDC, LPRECT, LPARAM context) -> BOOL {
            auto* index = reinterpret_cast<int*>(context);
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (GetMonitorInfoW(monitor, &info)) {
                const auto width = info.rcMonitor.right - info.rcMonitor.left;
                const auto height = info.rcMonitor.bottom - info.rcMonitor.top;
                std::wcout << L"    [" << *index << L"] " << info.szDevice << L"  " << width << L"x"
                           << height << L" @(" << info.rcMonitor.left << L"," << info.rcMonitor.top
                           << L")" << ((info.dwFlags & MONITORINFOF_PRIMARY) ? L" PRIMARY" : L"")
                           << L"\n";
            }
            ++*index;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&monitor_index));
    if (monitor_index == 0) std::cout << "  (no monitors)\n";

    std::cout << "--- virtual display ---\n";
    std::cout << "  virtual present: "
              << (remoe::VirtualDisplayManager::virtual_display_present() ? "yes" : "no") << "\n";
    std::cout << "  usable displays: "
              << remoe::VirtualDisplayManager::usable_display_count()
              << "  (0 means no screen is attached at all)\n";
    std::cout << "  elevated: " << (remoe::VirtualDisplayManager::can_manage() ? "yes" : "no")
              << "\n";
    std::cout << "  vdd decision: "
              << describe_virtual_display_decision() << "\n";
    std::cout << "--- display-class devices (SetupAPI) ---\n";
    remoe::VirtualDisplayManager::dump_devices(std::cout);
    return 0;
}

// ★ One host per machine, across BOTH builds.
//
// The launchers guard themselves with `tasklist /FI "IMAGENAME eq remoe_host.exe"`,
// which only sees its own file name. remoe_host.exe (Desktop Duplication) and
// remoe_host_gdi.exe (GDI) are two different images, so either one starts happily
// while the other is already running. Two hosts then fight over the same invite
// and, worse, the operator cannot tell which picture is on screen: after switching
// a monitor off, the *other* host - still capturing the old screen - is what they
// end up watching. That produced a report of "the picture is still 3440x1440 and
// the mouse is offset" against a GDI host that had never actually taken over.
//
// A named mutex shared by both builds is the reliable answer; the name is global
// so it also spans an elevated and a non-elevated host.
//
// Returns true when this process owns the singleton. The handle is deliberately
// leaked: the mutex must live for the whole process, and there is nothing to
// clean up at exit that the OS does not do itself.
bool acquire_host_singleton(bool fail_closed) {
    // Global\ so a session running as another user cannot start a second host
    // either; this is a machine-wide resource, like the firewall rule.
    static HANDLE singleton = CreateMutexW(nullptr, TRUE, L"Global\\remoe_host_singleton");
    if (singleton == nullptr) {
        if (fail_closed) return false;
        // The mutex could not be created at all (a locked-down session). This is
        // not worth failing the run over: fall through and behave as before.
        append_capture_log("host singleton unavailable, continuing without it");
        return true;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        return false;
    }
    return true;
}

int run(const Options& options) {
    SetConsoleCtrlHandler(console_handler, TRUE);
    if (options.list_displays) return list_displays();
    // ★ Diagnostic mode: no capture, no signaling, no session. It has to run before
    //   the singleton check, because the operator typically has a host running and
    //   the probe is started through the service - two processes, one machine.
    if (options.injection_matrix) {
        const std::string path = options.injection_matrix_output.empty()
                                     ? "C:\\ProgramData\\remoe\\injection_matrix.txt"
                                     : options.injection_matrix_output;
        return remoe::run_injection_matrix(path);
    }
    // ★ Explicit, one-shot credential step; must run before anything opens a
    //   session. See migrate_host_identity_to_machine_scope() for why it is not
    //   automatic.
    if (options.migrate_identity) {
        std::cout << "Host identity locations:\n"
                  << "  machine (SYSTEM-readable): "
                  << remoe::machine_identity_path_for_log() << "\n"
                  << "  legacy  (user-scoped)    : "
                  << remoe::legacy_identity_path_for_log() << "\n";
        std::string message;
        const bool ok = remoe::migrate_host_identity_to_machine_scope(message);
        std::cout << (ok ? "ok: " : "failed: ") << message << '\n';
        return ok ? 0 : 1;
    }
    // ★ Refuse to run a second host. See acquire_host_singleton(): the launchers
    // only detect their own image name, so a GDI host could start on top of a
    // running DD host and make every later observation meaningless.
    if (!acquire_host_singleton(options.foreground_panel)) {
        std::cerr << "Another remoe host is already running (either remoe_host.exe or\n"
                     "remoe_host_gdi.exe). Close it first: two hosts share one monitor\n"
                     "and fight over the same invite.\n" << std::flush;
        return 1;
    }
    // Bring the virtual display into the state this run needs BEFORE the capture
    // is created, because a capture cannot be built against a desktop with no
    // displays at all. Without --manage-vdd this is a no-op and the host behaves
    // exactly as before.
    if (options.manage_vdd) {
        // No capture exists yet, so the frame-based starved signal is
        // unavailable - but the display-based one is not, and it is the more
        // useful of the two here.
        //
        // ★★ Start the virtual display at startup when there is no usable
        // display, instead of waiting for a session to prove it. The old
        // hard-coded `false` assumed the session loop would notice within its
        // six-second window - but the check only runs while a client is
        // connected, and on 2026-09-27 the user's sessions were shorter than
        // that: he connected, saw nothing, and closed the app, so the enable
        // never fired and the feature looked broken.
        //
        // `usable_display_count()` is already a steady-state observation (an
        // output with no monitor device under it means nobody can see it), so it
        // does not need the settle window the frame clock uses. If a display
        // turns out to be usable after all, decide_action() takes the virtual
        // display back down as soon as one appears.
        const std::uint32_t usable_at_startup =
            remoe::VirtualDisplayManager::usable_display_count();
        apply_virtual_display_policy(options, "startup", /*no_usable_display=*/usable_at_startup == 0);
    }

    // ★★★ 0.8.8: 进程级虚拟屏看门狗 —— 和有没有客户端连接无关。
    //
    // 会话循环里的那次轮询只在客户端连上之后才跑（那是它的循环条件），而正是这一点
    // 卡住了用户报告的那件事：host 挂着但没人连的时候，他把实体屏电源打开，虚拟屏
    // 不会被收走。这个线程补上那一半 —— 每 2 秒看一眼，只在确认实体屏回来了、并且
    // 当前没有会话在跑的时候把虚拟屏关掉。它从不打开虚拟屏，理由见
    // apply_idle_virtual_display_policy()。
    //
    // 为什么不直接把会话循环那段挪出来：会话里那段依赖 capture 的饥饿计时
    // （last_usable_display），而空闲时根本没有 capture 可言。两者的判据本来就不同，
    // 合成一条路径只会让它们互相污染 —— 0.7.11/0.7.21 那两次自激振荡就是这么来的。
    // ★★★ 0.8.15: 进程级文本剪贴板历史（用户 2026-10-23 要求：最近 50 条 / 10 MB / 可落盘）。
    //
    // 放在会话循环**外面**：历史属于这台主机，不属于某一次连接；客户端断开再连、甚至
    // 换一台手机，看到的都应该是同一份。加载失败（文件不存在/损坏）不是错误 —— 从空历史
    // 开始即可，剪贴板本身的功能不受影响。
    //
    // ★ 只在**有客户端订阅**时才记录吗？不是。用户要的是"电脑上复制过的东西，之后连上也能
    //   看到"；如果只在会话期间记录，那恰好丢掉最需要的历史。记录是常驻的，发送才是按需的
    //   （见 session 循环里的 clipboard_history_enabled）。
    remoe::ClipboardHistory clipboard_history;
    // ★ The watchdog thread and the session loop both record into this history. Every access is
    // guarded; the lock is never held across a WebRTC send (see the session loop), because a slow
    // control channel must not be able to stall the clipboard observer.
    std::mutex clipboard_history_mutex;
    const std::filesystem::path clipboard_history_file = remoe::clipboard_history_path();
    if (!remoe::load_clipboard_history(clipboard_history_file, clipboard_history)) {
        // Missing file on first run is the common case; only a *present but unreadable* file is
        // worth a line, and even that is informational.
        std::error_code exists_error;
        if (std::filesystem::exists(clipboard_history_file, exists_error) && !exists_error) {
            append_capture_log("[clipboard] history file exists but could not be read; starting empty");
        }
    }
    bool clipboard_history_dirty = false;
    // Throttles the on-disk write inside the session loop. Process-scoped, so reconnecting does not
    // reset the throttle and produce a burst of writes.
    Clock::time_point last_clipboard_history_save{};

    std::atomic_bool session_connected{false};
    // ★★★ 0.8.15: 剪贴板历史看门狗。
    //
    // 会话循环里那份轮询只在有客户端连着时才跑；而"host 挂着没人连的时候复制了什么"
    // 恰恰是之后连上看历史时最需要的内容。所以补一个常驻线程，只在**无会话**时记录
    // （会话期间交给会话循环做，避免两个线程同时 OpenClipboard 抢剪贴板）。
    //
    // 2 秒一次：剪贴板变化不是实时性需求，而 OpenClipboard 会短暂锁住剪贴板，
    // 高频轮询只会给别的程序添麻烦。
    std::thread clipboard_history_watchdog;
    clipboard_history_watchdog = std::thread([&] {
        while (g_running.load()) {
            for (int tick = 0; tick < 20 && g_running.load(); ++tick) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (!g_running.load()) break;
            if (session_connected.load()) continue;
            auto text = remoe::read_clipboard_text();
            if (!text) continue;
            bool changed = false;
            {
                std::lock_guard lock(clipboard_history_mutex);
                changed = clipboard_history.record(*text, clipboard_now_ms());
                if (changed) {
                    clipboard_history_dirty = true;
                    if (!remoe::save_clipboard_history(clipboard_history_file,
                                                       clipboard_history)) {
                        append_capture_log("[clipboard] could not save the history file");
                    } else {
                        clipboard_history_dirty = false;
                    }
                }
            }
            (void)changed;
        }
    });
    std::thread vdd_watchdog;
    if (options.manage_vdd) {
        vdd_watchdog = std::thread([&options, &session_connected] {
            while (g_running.load()) {
                // 100ms 一格地睡：这样即将退出的进程最多多等 100ms，而不是整整 2 秒。
                for (int tick = 0; tick < 20 && g_running.load(); ++tick) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                if (!g_running.load()) break;
                // 会话在跑的时候由会话循环负责，这里让开。两条路径同时动同一台显示
                // 设备只会把设备栈留在半切换状态（0.4.x 用 pnputil 时踩过）。
                if (session_connected.load()) continue;
                apply_idle_virtual_display_policy(options, "idle");
            }
        });
    }

    // ★★★ 0.8.15: 进程级文本剪贴板历史（用户 2026-10-23 要求：最近 50 条 / 10 MB / 可落盘）。
    //
    // 放在会话循环**外面**：历史属于这台主机，不属于某一次连接；客户端断开再连、甚至
    // 换一台手机，看到的都应该是同一份。加载失败（文件不存在/损坏）不是错误 —— 从空历史
    // 开始即可，剪贴板本身的功能不受影响。
    //
    // ★ 只在**有客户端订阅**时才记录吗？不是。用户要的是"电脑上复制过的东西，之后连上也能
    //   看到"；如果只在会话期间记录，那恰好丢掉最需要的历史。记录是常驻的，发送才是按需的
    //   （见 session 循环里的 history_enabled）。
    // ★★ The screen actually being captured. `options.output` is only the
    // STARTING value: a client can switch it mid-session, so every capture
    // construction below reads THIS variable instead. It is a plain uint32 and
    // not an atomic on purpose - only the session loop ever writes it, and it is
    // written before the new capture is installed, never from the WebRTC thread.
    //
    // ★ And it is an index only because the capture back ends take one. The
    // client never sends an index: it sends a device instance id, which this
    // loop re-resolves into the CURRENT index at the moment of the switch (see
    // the display-switch block in the session loop). An index is a name that
    // goes stale the moment any output appears or disappears.
    std::uint32_t capture_output_index = options.output;
#if defined(REMOE_HOST_PANEL)
    // Like --output, this chooses the initial capture only. SCRN owns later switches.
    if (!options.physical_target.empty()) {
        const auto output = remoe::resolve_physical_target(options.physical_target);
        if (!output) throw std::runtime_error("Selected physical display is no longer available");
        capture_output_index = *output;
    }
#endif
    const std::uint32_t initial_output = capture_output_index;
#if defined(REMOE_X264_HOST)
    std::cout << "remoe_host_x264 " << REMOE_VERSION << " (protocol v"
              << remoe::protocol::kVersion << ")\n";
    using CaptureType = remoe::GdiCapture;
    auto capture = std::make_unique<CaptureType>(capture_output_index);
#elif defined(REMOE_GDI_AV1_HOST)
    std::cout << "remoe_host_gdi " << REMOE_VERSION << " (protocol v"
              << remoe::protocol::kVersion << ")\n" << std::flush;
    // Held by unique_ptr so the session loop can rebuild it in place when a
    // display switch invalidates the capture handle. GdiCapture is not movable,
    // so reset(new ...) is the only way to swap it; a stack object could not be
    // reassigned at all. See the capture-recovery block in the session loop.
    using CaptureType = remoe::GdiCapture;
    auto capture = std::make_unique<CaptureType>(capture_output_index);
    std::cerr << "[gdi] capture ready: " << capture->width() << 'x' << capture->height()
              << '\n' << std::flush;
    append_capture_log("capture initialised: output=" + std::to_string(capture_output_index) +
                       " size=" + std::to_string(capture->width()) + "x" +
                       std::to_string(capture->height()) + " device=" +
                       narrow_for_log(capture->device_name()));
#else
    std::cout << "remoe_host " << REMOE_VERSION << " (protocol v"
              << remoe::protocol::kVersion << ")\n";
    using CaptureType = remoe::DesktopCapture;
    auto capture = std::make_unique<CaptureType>(capture_output_index);
#if defined(REMOE_HOST_PANEL)
    if (!options.physical_target.empty() && (!capture->topology_current() ||
        !remoe::capture_matches_physical_target(options.physical_target, capture->device_name())))
        throw std::runtime_error("Initial display changed before capture started");
#endif
#endif
    if (options.check_encoder) {
        const std::uint32_t width = scaled_dimension(capture->width(), 100);
        const std::uint32_t height = scaled_dimension(capture->height(), 100);
        // ★ The RTP packetizers want a **bare** elementary stream: start-code separated for
        // H.264/H.265, raw OBUs for AV1. AV1 is the only codec the NVENC sample wraps in an IVF
        // container (NvEncoder.cpp:657), so a non-AV1 frame that does *not* begin with a start code
        // means the packing changed under us — and the packetizer would happily send a container
        // header as if it were a slice. Cheaper to fail here than to debug a black screen later.
        const auto require_bare_bitstream = [](remoe::VideoCodec codec,
                                               const remoe::EncodedVideoFrame& frame) {
            if (codec == remoe::VideoCodec::Av1) return;
            const auto& data = frame.data;
            const bool annex_b = data.size() >= 4 && data[0] == 0 && data[1] == 0 &&
                                 (data[2] == 1 || (data[2] == 0 && data[3] == 1));
            if (!annex_b) {
                throw std::runtime_error(
                    std::string(remoe::codec_name(codec)) +
                    " frame is not Annex-B (no start code): a container or a new packing format has "
                    "appeared — the RTP packetizer would send it as garbage");
            }
        };
#if defined(REMOE_X264_HOST)
        auto encoder = remoe::create_x264_h264_encoder(width, height, 30, 8'000'000);
        bool no_frame = false;
        if (!capture->acquire(std::chrono::milliseconds(250), no_frame)) {
            throw std::runtime_error("GDI desktop capture failed during H.264 check");
        }
        auto frames = encoder->encode(
            std::span<const std::uint8_t>(
                capture->pixels(),
                static_cast<std::size_t>(capture->buffer_stride()) * capture->height()),
            capture->width(), capture->height(), capture->stride(), true);
        if (frames.empty()) frames = encoder->drain();
        if (frames.empty() || frames.front().data.empty()) {
            throw std::runtime_error("x264 produced no H.264 test frame");
        }
        if (!encoder->reconfigure_bitrate(4'000'000)) {
            throw std::runtime_error("x264 rejected runtime bitrate reconfiguration");
        }
        std::cout << "H.264 encoder check passed: " << frames.front().data.size()
                  << " bytes, " << (frames.front().key_frame ? "key frame" : "frame")
                  << "; runtime bitrate update passed\n";
        return 0;
#elif defined(REMOE_GDI_AV1_HOST)
        bool no_frame = false;
        if (!capture->acquire(std::chrono::milliseconds(250), no_frame)) {
            // This back end never reports no_frame - BitBlt re-reads the pixels
            // every call - so any false here is a genuine failure.
            throw std::runtime_error("GDI desktop capture failed during the encoder check");
        }
        const std::span<const std::uint8_t> bgra(
            capture->pixels(),
            static_cast<std::size_t>(capture->buffer_stride()) * capture->height());
        // One capture, every codec: this check is about the encoders, so the screen is read once and
        // each codec is asked to turn that same BGRA buffer into a key frame. A codec this GPU
        // cannot encode is reported as SKIPPED rather than aborting the run — the point is to see
        // all three answers, not the first failure.
        std::size_t passed = 0;
        for (const remoe::VideoCodec codec :
             {remoe::VideoCodec::Av1, remoe::VideoCodec::H265, remoe::VideoCodec::H264}) {
            try {
                auto encoder = remoe::create_cpu_video_encoder(
                    codec, width, height, 30, 8'000'000);
                auto frames = encoder->encode(bgra, capture->width(), capture->height(),
                                              capture->stride(), true);
                if (frames.empty()) frames = encoder->drain();
                if (frames.empty() || frames.front().data.empty()) {
                    throw std::runtime_error("produced no test frame");
                }
                if (!encoder->reconfigure_bitrate(10'000'000)) {
                    throw std::runtime_error("rejected runtime bitrate reconfiguration");
                }
                require_bare_bitstream(codec, frames.front());
                std::cout << remoe::codec_name(codec) << " encoder check passed: "
                          << frames.front().data.size() << " bytes, "
                          << (frames.front().key_frame ? "key frame" : "frame")
                          << "; runtime bitrate update passed\n";
                ++passed;
            } catch (const std::exception& error) {
                std::cout << remoe::codec_name(codec) << " encoder check SKIPPED: "
                          << error.what() << '\n';
            }
        }
        if (passed == 0) throw std::runtime_error("no encoder could be checked");
        return 0;
#else
        // Printed for the record. The per-codec checks below still try all three on purpose: a probe
        // at 640x360 does not prove the encoder works at the real capture size, and a codec that
        // only fails here is exactly the kind of thing worth seeing.
        remoe::probe_host_encoders(capture->device());
        // One pass per codec, because the input texture belongs to the encoder: each encoder owns its
        // own D3D11 texture, so the desktop has to be re-read for each of them.
        std::size_t passed = 0;
        for (const remoe::VideoCodec codec :
             {remoe::VideoCodec::Av1, remoe::VideoCodec::H265, remoe::VideoCodec::H264}) {
            try {
                auto encoder = remoe::create_video_encoder(
                    codec, capture->device(), width, height, 60, 20'000'000);
                capture->use_device(encoder->device());
                bool encoded = false;
                for (int attempt = 0; attempt < 12 && !encoded; ++attempt) {
                    ID3D11Texture2D* texture = encoder->input_texture();
                    // ★ A motionless desktop produces no frames at all - measured
                    // 2026-09-27, even the FIRST AcquireNextFrame after DuplicateOutput
                    // waits for a change on this machine - so this self check must not
                    // declare the host broken just because nobody is touching the screen.
                    // A genuine capture failure still aborts; running out of patience
                    // does not, it just checks the encoder with the texture as it stands.
                    bool no_frame = false;
                    const bool got = capture->acquire(texture, width, height,
                                                      std::chrono::milliseconds(250), no_frame);
                    if (!got && !no_frame) {
                        encoder->discard_input();
                        throw std::runtime_error("desktop capture failed");
                    }
                    if (no_frame) {
                        if (attempt + 1 < 12) {
                            encoder->discard_input();
                            continue;
                        }
                        std::cout << "note: nothing on the desktop changed for 3s; checking the "
                                     "encoder with the texture as it stands\n";
                    }
                    auto frames = encoder->encode(true);
                    if (frames.empty()) frames = encoder->drain();
                    if (frames.empty() || frames.front().data.empty()) {
                        throw std::runtime_error("produced no test frame");
                    }
                    if (!encoder->reconfigure_bitrate(10'000'000)) {
                        throw std::runtime_error("rejected runtime bitrate reconfiguration");
                    }
                    require_bare_bitstream(codec, frames.front());
                    std::cout << remoe::codec_name(codec) << " encoder check passed: "
                              << frames.front().data.size() << " bytes, "
                              << (frames.front().key_frame ? "key frame" : "frame")
                              << "; runtime bitrate update passed\n";
                    encoded = true;
                }
                if (!encoded) throw std::runtime_error("desktop capture timed out");
                ++passed;
            } catch (const std::exception& error) {
                std::cout << remoe::codec_name(codec) << " encoder check SKIPPED: "
                          << error.what() << '\n';
            }
        }
        if (passed == 0) throw std::runtime_error("no encoder could be checked");
        return 0;
#endif
    }
    // Never elevate, install firewall rules, or overwrite an identity for a panel run.
    if (!options.foreground_panel) ensure_firewall_rule();
    std::optional<remoe::ManagedHostIdentity> host_identity;
    std::string signaling_invite;
#if defined(REMOE_ENABLE_PAIRED_DIRECT)
    std::unique_ptr<remoe::DirectHostListener> listener;
    std::string direct_key;
    if (options.direct) {
        direct_key = options.direct_key_file.empty() ? options.direct->key
                                                    : remoe::load_direct_key_file(options.direct_key_file);
        listener = std::make_unique<remoe::DirectHostListener>(options.direct->bind_address, options.direct->port);
        std::cout << "Listening for authenticated Windows direct connections (Ctrl+C to stop)\n" << std::flush;
    } else
#endif
    if (options.legacy_invite) {
        signaling_invite = remoe::create_webrtc_signaling_invite(options.signaling_url);
    } else {
        std::optional<remoe::ManagedHostIdentity> saved_identity;
        try {
            if (!options.foreground_panel) saved_identity = remoe::load_host_identity();
        } catch (const std::exception& error) {
            if (!options.repair) throw;
            std::cerr << "Ignoring unusable saved Host identity: " << error.what() << '\n';
        }
        if (options.repair || !saved_identity) {
            std::cout << "\nWaiting for account pairing...\n" << std::flush;
            host_identity = remoe::pair_managed_webrtc_host(
                options.signaling_url, options.repair ? saved_identity : std::nullopt,
                [](std::string code) {
                    std::cout << "Pairing code: " << code
                              << "\nEnter this code on the remoe web page within 10 minutes.\n"
                              << std::flush;
                }, [] { return !g_running.load(); });
            if (!options.foreground_panel) {
                remoe::save_host_identity(*host_identity);
                std::cout << "Host paired and credential protected with Windows DPAPI.\n";
            } else {
                std::cout << "Paired for this run only. No identity saved.\n";
            }
        } else {
            host_identity = *saved_identity;
        }
    }
    std::cout << "Display " << capture_output_index << ": " << capture->width() << 'x'
              << capture->height();
#if defined(REMOE_CPU_CAPTURE_HOST)
    std::wcout << L" (GDI " << capture->device_name() << L")";
#endif
    std::cout << "\nClient FPS limit: ";
    if (options.max_fps) std::cout << options.max_fps;
    else std::cout << "unlimited";
    std::cout << "\nClient bitrate limit: ";
    if (options.max_bitrate_mbps) std::cout << options.max_bitrate_mbps << " Mbps";
    else std::cout << "unlimited";
    std::cout << '\n';
    std::cout << "\nRegistering with signaling server...\n" << std::flush;

    const auto epoch = Clock::now();
    std::optional<Clock::time_point> released_silent_peer;
    bool first_registration = true;
    bool invite_printed = false;

    // ★ What this build can encode, probed **once**, in preference order (AV1 → H265 → H264 — the
    // order the probes return).
    //
    // Two consumers need this list, and they have to agree or the session breaks in a way nothing
    // reports:
    //   1. `WebRtcTransport` picks the codec from the peer's offer ∩ this list (`pick_video_codec`),
    //      which is what decides the SDP line, the RTP packetizer and the encoder;
    //   2. the negotiation below intersects it with what the client reported it can decode.
    // Probing here also removes a per-session NVENC/VPL query that used to run inside the loop.
    std::vector<remoe::VideoCodec> host_encodable;
    std::uint32_t host_hardware_mask = 0;
    const auto note_support = [&](const remoe::HostEncoderSupport& entry) {
        if (!entry.available()) return;
        host_encodable.push_back(entry.codec);
        if (entry.nvenc || entry.onvpl) {
            host_hardware_mask |= remoe::protocol::codec_bit(remoe::codec_wire_value(entry.codec));
        }
    };
#if defined(REMOE_X264_HOST)
    host_encodable.push_back(remoe::VideoCodec::H264);  // this build is software H.264 only
#elif defined(REMOE_GDI_AV1_HOST)
    for (const auto& entry : remoe::probe_cpu_host_encoders()) note_support(entry);
#else
    for (const auto& entry : remoe::probe_host_encoders(capture->device())) note_support(entry);
#endif
    if (host_encodable.empty()) {
        // ★ An empty list means "no video track" to the transport, and the session would come up
        // with no picture and no explanation. Naming AV1 keeps the track — and the client's error
        // path — intact, so the encoder factory fails with a message that says what is missing.
        host_encodable.push_back(remoe::VideoCodec::Av1);
    }

    // ★★★ 0.8.11: 目标下标失效就回落。抽成 lambda，因为**三个地方**要用同一个判据：
    //   每次会话开始、失败重建、几何重建 —— 见 resolve_capture_target() 里的真机证据
    //   （270 次连续失败，一直在重试同一个越界下标）。
    //
    // ★ 日志只在这里打一处，三个调用点不各写一份措辞（同一件事两处措辞是这个项目
    //   难过好几次的老毛病）。
    const auto ensure_capture_target = [&] {

        const std::uint32_t target = resolve_capture_target(capture_output_index, initial_output);
        if (target == capture_output_index) return false;
        append_capture_log(
            "capture target: output " + std::to_string(capture_output_index) +
            " is no longer there (the screen it named is gone), falling back to output " +
            std::to_string(target));
        capture_output_index = target;
        return true;
    };

    while (g_running) {

        auto session_flag = std::make_shared<std::atomic_bool>(true);
        auto& session_running = *session_flag;
        remoe::PairedLinkLiveness link_liveness;
        std::atomic_bool key_frame_requested{false};
        std::atomic_bool cursor_state_refresh_requested{false};
        std::atomic_bool clipboard_enabled{false};
        // Capture keeps its own desktop and does not inject input.
        remoe::SecureDesktop secure_desktop;
        remoe::VhidKeyboard virtual_keyboard;
        bool virtual_keyboard_tried = false;
        // ★ 0.8.15: 客户端是否要历史列表（RequestClipboardHistory）。会话级：断连即回到
        //   "不要"，与虚拟屏请求同一种语义。WebRTC 线程只 store，会话循环只 load。
        std::atomic_bool clipboard_history_requested{false};
        std::atomic<DWORD> clipboard_sequence{GetClipboardSequenceNumber()};
        std::atomic_uint32_t outbound_clipboard_sequence{0};
        // ★ Client-requested display size. The control callback runs on the
        // WebRTC thread, while the capture, the encoder and the virtual-display
        // bookkeeping all belong to the session loop - the same split
        // key_frame_requested already follows. Changing a display mode is a
        // device call that invalidates the duplication, so doing it from the
        // callback would race the session loop's own capture rebuild (the
        // use-after-free this file keeps warning about). The callback stores
        // the request; the loop carries it out.
        std::atomic_uint32_t requested_display_width{0};
        std::atomic_uint32_t requested_display_height{0};
        std::atomic_bool display_request_ignored{false};
        // ★★★ 0.8.9: 客户端要求"这次会话把虚拟屏留着"（InputType::RequestVirtualDisplay）。
        //
        // **会话级**：每轮回到 while (g_running) 都重新从 false 开始 ⇒ 连接一断就自动回到
        // "检测到实体屏就关虚拟屏"。这正是用户 2026-09-30 选的语义，顺带保证 0.8.8 的
        // 空闲看门狗在断连后照常工作（请求不留owner，就不是一条没人记得的例外）。
        //
        // WebRTC 线程只 store，会话循环只 load —— 与 requested_display_width 同一套规矩。
        std::atomic_bool virtual_display_requested{false};
        // ★★★ 0.8.12: 客户端要不要把系统光标合成进画面（InputType::SetCursorCompositing）。
        //   **-1 = 没说过**（用后端的历史默认，见 kDefaultCursorCompositing）、
        //   0 = 明确不要、1 = 明确要。会话级 ⇒ 每个会话从"没说过"开始。
        //   WebRTC 线程只 store，会话循环只 load。
        std::atomic_int cursor_compositing_request{-1};
        // 会话级：客户端要求开虚拟屏之后，"把画面切过去"只做一次，不做成每 2 秒一次的
        // 重复请求（切屏要重建 capture + 重发 StreamHeader，重复做就是画面反复重建）。
        bool auto_switch_to_virtual_display_done = false;
        // Which telemetry the client asked for **right now** (InputType::SetTelemetry). Zero means
        // it is displaying none of it, and the host then neither measures nor sends any.
        std::atomic_uint32_t telemetry_flags{0};
        // Encode-time accumulator, drained into `StreamStatus::encode_time_us` once a second. Only
        // touched while the corresponding telemetry bit is set.
        std::uint64_t encode_time_accumulator_us = 0;
        std::uint64_t encode_time_samples = 0;
        Clock::time_point last_telemetry_time{};
        // ★ Client-requested screen switch. The target is a device instance id,
        // i.e. a string, so it cannot live in an atomic; input_mutex guards it -
        // the control callback already holds that lock when it writes here and
        // the session loop takes it briefly to read. Same rule as everything
        // else that arrives on the WebRTC thread: store here, act in the loop.
        std::string pending_display_instance;
        std::atomic_bool display_switch_rejected{false};
        std::string last_display_targets_signature;
        std::chrono::steady_clock::time_point next_display_targets_push{};
        // Signature of the last DisplayModes report sent, so a report goes out
        // only when something actually changed rather than on every poll.
        std::string last_display_modes_signature;
        std::chrono::steady_clock::time_point next_display_modes_push{};
        bool display_modes_supported = false;
        std::mutex input_mutex;
        std::unordered_set<std::uint32_t> pressed_keys;
        std::unordered_set<remoe::protocol::InputType> pressed_buttons;
        bool injection_warning_shown = false;
        // Scope the worker to the session. Its before-leave callback also runs on
        // teardown, before the pressed-state containers above are destroyed.
        remoe::InputDesktopThread input_thread([&] {
            release_remote_inputs(pressed_keys, pressed_buttons);
            injection_warning_shown = false;
        }, {}, remoe::InputDesktopThread::kInputAccess | DESKTOP_CREATEWINDOW, "input");
        struct InputBounds {
            std::int32_t left, top;
            std::uint32_t width, height;
        };
        const auto current_bounds = [&]() -> InputBounds {
            return {capture->left(), capture->top(), capture->width(), capture->height()};
        };
        // Only the capture loop reads the capture object. Publish one coherent
        // rectangle to the control callback, even while replacing the encoder.
        std::atomic<InputBounds> input_bounds{current_bounds()};
        std::atomic<remoe::WebRtcTransport*> active_transport{nullptr};
        remoe::paired_text::Inbound paired_text_inbound;
        remoe::NativeFileSession native_files;
        std::mutex adaptive_controller_mutex;
        std::shared_ptr<remoe::AdaptiveStreamController> adaptive_controller;

        const auto current_adaptive_controller = [&] {
            std::lock_guard lock(adaptive_controller_mutex);
            return adaptive_controller;
        };

        struct SessionHandshake {
            std::mutex mutex;
            std::condition_variable changed;
            std::optional<remoe::protocol::ClientConfig> request;
            // The client's codec offer (bit mask), if it advertised kClientCodecSelection. Stored
            // here because it arrives through the same callback as ClientConfig and has to be read
            // before the encoder is built.
            std::optional<std::uint32_t> codec_offer;
            bool video_open = false;
            bool video_data_open = false;
            bool client_ready = false;
        } handshake;

        remoe::WebRtcTransport::Callbacks control_callbacks;
        control_callbacks.paired_control = true;
        control_callbacks.paired_file = options.enable_file_clipboard;
#if !defined(REMOE_CPU_CAPTURE_HOST)
        control_callbacks.paired_hdr10 = true;
        remoe::paired_hdr10::Upgrade hdr_upgrade;
#endif
#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
        control_callbacks.allow_system_audio_send = options.enable_system_audio;
#endif
        control_callbacks.on_local_candidate = [](auto candidate) {
            if (candidate.candidate.find(" typ srflx ") != std::string::npos) {
                std::cout << "WebRTC STUN reflexive candidate gathered\n";
            }
        };
        control_callbacks.on_open = [] {
            std::cout << "WebRTC control DataChannel connected\n";
        };
        control_callbacks.on_video_open = [&] {
            {
                std::lock_guard lock(handshake.mutex);
                handshake.video_open = true;
            }
            handshake.changed.notify_all();
            std::cout << "WebRTC standard video track connected\n";
        };
        control_callbacks.on_video_data_open = [&] {
            {
                std::lock_guard lock(handshake.mutex);
                handshake.video_data_open = true;
            }
            handshake.changed.notify_all();
            std::cout << "WebRTC low-latency video DataChannel connected\n";
        };
        control_callbacks.on_video_keyframe_requested = [&] {
            key_frame_requested = true;
        };
        control_callbacks.on_video_feedback = [&](auto feedback) {
            link_liveness.received(Clock::now());
            if (auto controller = current_adaptive_controller()) {
                remoe::AdaptiveStreamController::NetworkFeedback observation;
                observation.receiver_report = feedback.receiver_report;
                observation.loss_fraction = feedback.loss_fraction;
                observation.nack_packets = feedback.nack_packets;
                observation.delivered_bps = feedback.delivered_bps;
                observation.delay_overuse = feedback.delay_overuse;
                controller->observe_network(observation);
            }
        };
        control_callbacks.on_video_pacing_overflow = [&] {
            key_frame_requested = true;
        };
        control_callbacks.on_binary = [&](std::vector<std::uint8_t> message) {
            const auto host_receive_us = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - epoch).count());
            if (!session_running) return;
            link_liveness.received(Clock::now());
            if (remoe::paired_wire::retired_unlock(message)) return;
#if !defined(REMOE_CPU_CAPTURE_HOST)
            if (message.size() == sizeof(remoe::paired_wire::HdrMessage) &&
                remoe::paired_wire::read_u32(message, 0) == remoe::paired_wire::kHdrMagic) {
                remoe::paired_wire::HdrMessage reply;
                std::memcpy(&reply, message.data(), sizeof(reply));
                // HostControl already checked negotiated flags, size, version and direction.
                hdr_upgrade.reply(reply);
                return;
            }
#endif
            if (remoe::paired_wire::valid_file_header(message)) {
                native_files.receive(message);
                return;
            }
            std::lock_guard lock(input_mutex);
            if (!session_running) return;
            if (message.size() == sizeof(remoe::protocol::ClockSyncRequest)) {
                remoe::protocol::ClockSyncRequest request;
                std::memcpy(&request, message.data(), sizeof(request));
                auto* transport = active_transport.load();
                if (request.magic == remoe::protocol::kClockSyncMagic &&
                    request.version == remoe::protocol::kVersion &&
                    request.header_size == sizeof(request) && request.reserved == 0 &&
                    transport) {
                    if (transport->paired_version() == remoe::paired_wire::kPairedVersion) {
                        link_liveness.clock_request(request.sequence, request.client_send_us, Clock::now());
                    }
                    remoe::protocol::ClockSyncResponse response;
                    response.sequence = request.sequence;
                    response.client_send_us = request.client_send_us;
                    response.host_receive_us = host_receive_us;
                    response.host_send_us = static_cast<std::uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            Clock::now() - epoch).count());
                    if (!transport->send_binary(std::span<const std::uint8_t>(
                            reinterpret_cast<const std::uint8_t*>(&response), sizeof(response)))) {
                        session_running = false;
                        handshake.changed.notify_all();
                    }
                    return;
                }
            }
            // Normalize both text formats before synchronous desktop dispatch.
            if (const auto* transport = active_transport.load()) {
                if (paired_text_inbound.normalize(message, transport->paired_version(),
                                                  transport->paired_client_flags()) ==
                    remoe::paired_text::Disposition::Drop) return;
            } else if (paired_text_inbound.normalize(message, 0, 0) ==
                       remoe::paired_text::Disposition::Drop) return;
            if (message.size() >= sizeof(remoe::protocol::TextInputHeader)) {
                remoe::protocol::TextInputHeader header;
                std::memcpy(&header, message.data(), sizeof(header));
                if (header.magic == remoe::protocol::kTextInputMagic) {
                    if (!remoe::paired_text::valid_edit(header, message.size())) {
                        // ★ Diagnose and IGNORE. An earlier revision tore the session down here
                        // (`session_running = false`), which turned a single malformed text message
                        // into a dead session: the picture froze, input kept working (injection runs
                        // on this thread), and no new client could connect — the exact symptom the
                        // user hit. A bad message must never take down a working session; the details
                        // go to the log so the mismatch can actually be fixed on the client side.
                        append_text_input_log(
                            "REJECTED text input: size=" + std::to_string(message.size()) +
                            " expected=" +
                            std::to_string(sizeof(header) + header.payload_size) +
                            " version=" + std::to_string(header.version) +
                            " header_size=" + std::to_string(header.header_size) +
                            " backspaces=" + std::to_string(header.backspaces) +
                            " payload_size=" + std::to_string(header.payload_size));
                        return;
                    }
                    // An empty payload with backspaces is a valid edit. Do not queue
                    // login text behind a frame or log the contents of the edit.
                    input_thread.dispatch_input([&](remoe::InputDesktopThread::State desktop) {
                        if (!session_running) return;
                        inject_text_input(header, std::span<const std::uint8_t>(message).subspan(sizeof(header)),
                                          injection_warning_shown, desktop.default_desktop,
                                          virtual_keyboard, virtual_keyboard_tried);
                    });
                    return;
                }
            }
            if (message.size() >= sizeof(remoe::protocol::ClipboardHeader)) {
                remoe::protocol::ClipboardHeader header;
                std::memcpy(&header, message.data(), sizeof(header));
                if (header.magic == remoe::protocol::kClipboardMagic) {
                    const bool valid = header.version == remoe::protocol::kVersion &&
                        header.header_size == sizeof(header) &&
                        header.payload_size <= remoe::protocol::kMaxClipboardTextSize &&
                        message.size() == sizeof(header) + header.payload_size &&
                        clipboard_enabled.load();
                    if (!valid) {
                        std::cerr << "Invalid clipboard message over WebRTC\n";
                        session_running = false;
                        handshake.changed.notify_all();
                        return;
                    }
                    const std::string_view text(
                        reinterpret_cast<const char*>(message.data() + sizeof(header)),
                        header.payload_size);
                    if (remoe::write_clipboard_text(text)) {
                        clipboard_sequence = GetClipboardSequenceNumber();
                    } else {
                        std::cerr << "Could not update the Windows clipboard\n";
                    }
                    return;
                }
            }
            if (message.size() == sizeof(remoe::protocol::ClientConfig)) {
                remoe::protocol::ClientConfig request;
                std::memcpy(&request, message.data(), sizeof(request));
                if (request.magic == remoe::protocol::kClientConfigMagic) {
                    {
                        std::lock_guard handshake_lock(handshake.mutex);
                        if (handshake.request) {
                            session_running = false;
                        } else {
                            handshake.request = request;
                        }
                    }
                    handshake.changed.notify_all();
                    return;
                }
            }
            // ★ The codec offer has to be seen before the encoder is built, so it is taken out of the
            // input path here rather than queued as an input event. Same reason SelectDisplay is
            // handled below: the InputEvent check further down ends the session for anything it
            // does not recognise as an event.
            if (message.size() == sizeof(remoe::protocol::InputEvent)) {
                remoe::protocol::InputEvent event;
                std::memcpy(&event, message.data(), sizeof(event));
                if (event.magic == remoe::protocol::kInputMagic &&
                    event.type == remoe::protocol::InputType::ReportVideoCodecs) {
                    const auto offer = static_cast<std::uint32_t>(event.value1);
                    {
                        std::lock_guard handshake_lock(handshake.mutex);
                        handshake.codec_offer = offer;
                    }
                    handshake.changed.notify_all();
                    std::cout << "codec negotiation: client offers "
                              << remoe::protocol::codec_mask_summary(offer) << '\n';
                    return;
                }
            }
            if (message.size() == sizeof(remoe::protocol::StreamReady)) {
                remoe::protocol::StreamReady ready;
                std::memcpy(&ready, message.data(), sizeof(ready));
                if (ready.magic == remoe::protocol::kStreamReadyMagic &&
                    ready.version == remoe::protocol::kVersion &&
                    ready.header_size == sizeof(ready)) {
                    {
                        std::lock_guard handshake_lock(handshake.mutex);
                        handshake.client_ready = true;
                    }
                    handshake.changed.notify_all();
                    return;
                }
            }
            // ★ A SelectDisplay request carries a variable-length payload, so it
            // is not an InputEvent and has to be recognised BEFORE the size check
            // below - that check treats anything that is not exactly one
            // InputEvent as a protocol violation and ends the session.
            if (message.size() >= sizeof(remoe::protocol::SelectDisplayHeader)) {
                remoe::protocol::SelectDisplayHeader select;
                std::memcpy(&select, message.data(), sizeof(select));
                if (select.magic == remoe::protocol::kSelectDisplayMagic) {
                    const bool shape_ok =
                        select.version == remoe::protocol::kVersion &&
                        select.header_size == sizeof(select) &&
                        select.payload_size > 0 &&
                        select.payload_size <= remoe::protocol::kMaxDisplayInstanceIdSize &&
                        message.size() == sizeof(select) + select.payload_size;
                    if (!shape_ok) {
                        // ★ Same reasoning as the resolution request: a bad
                        // screen id is a user-action problem (a picker entry that
                        // went stale), not a broken peer - record it and let the
                        // loop say so. Ending the session over it would be absurd.
                        display_switch_rejected = true;
                    } else {
                        pending_display_instance.assign(
                            reinterpret_cast<const char*>(message.data()) + sizeof(select),
                            select.payload_size);
                    }
                    return;
                }
            }
            if (message.size() != sizeof(remoe::protocol::InputEvent)) {
                std::cerr << "Invalid WebRTC control message size\n";
                session_running = false;
                handshake.changed.notify_all();
                return;
            }

            remoe::protocol::InputEvent event;
            std::memcpy(&event, message.data(), sizeof(event));
            const bool valid_header = event.magic == remoe::protocol::kInputMagic &&
                event.version == remoe::protocol::kVersion &&
                event.header_size == sizeof(event);
            if (valid_header &&
                event.type == remoe::protocol::InputType::RequestKeyFrame) {
                if (event.flags != 0 || event.value1 != 0 || event.value2 != 0) {
                    std::cerr << "Invalid key-frame request over WebRTC\n";
                    session_running = false;
                    handshake.changed.notify_all();
                } else {
                    key_frame_requested = true;
                }
                return;
            }
            if (valid_header &&
                event.type == remoe::protocol::InputType::RequestCursorState) {
                if (event.flags != 0 || event.value1 != 0 || event.value2 != 0) {
                    std::cerr << "Invalid cursor-state request over WebRTC\n";
                    session_running = false;
                    handshake.changed.notify_all();
                } else {
                    cursor_state_refresh_requested = true;
                }
                return;
            }
            if (valid_header &&
                event.type == remoe::protocol::InputType::SetDisplayResolution) {
                // ★ Deliberately NOT fatal, unlike the two requests above.
                // Those are host-driven housekeeping where a malformed message
                // means the peer is broken, so ending the session is right.
                // This one is a person picking a size from a list: an
                // out-of-range value is far more likely to be a newer client's
                // idea of a valid dimension than an attack, and the driver will
                // refuse anything it does not offer anyway. Drop it - loudly,
                // through the loop - instead of killing the session over it.
                constexpr std::int32_t kMinDimension = 2;
                constexpr std::int32_t kMaxDimension = 16384;
                if (event.flags == 0 && event.value1 >= kMinDimension &&
                    event.value1 <= kMaxDimension && event.value2 >= kMinDimension &&
                    event.value2 <= kMaxDimension) {
                    requested_display_width.store(static_cast<std::uint32_t>(event.value1));
                    requested_display_height.store(static_cast<std::uint32_t>(event.value2));
                } else {
                    display_request_ignored = true;
                }
                return;
            }
            if (valid_header &&
                event.type == remoe::protocol::InputType::SetTelemetry) {
                // Not fatal, for the same reason SetDisplayResolution is not: this is a presentation
                // preference from a newer client, not a protocol violation. Unknown bits are masked
                // off so a future client asking for more than this host produces cannot have its
                // request misread as something else.
                if (event.flags == 0) {
                    telemetry_flags.store(static_cast<std::uint32_t>(event.value1) &
                                          remoe::protocol::kAllTelemetryFlags);
                }
                return;
            }
            if (valid_header &&
                event.type == remoe::protocol::InputType::RequestVirtualDisplay) {
                // ★★★ 0.8.9: 客户端要求"这次会话把虚拟屏留着"。
                //
                // 非致命，与 SetDisplayResolution / SetTelemetry 同策略：这是新客户端的一个
                // 请求，不是协议违规。只有 1 和 0 有意义，别的值当没看见（将来要扩展也得
                // 明着加，不能让一个未知值被读成"关"）。
                //
                // ★ 这里只置一个标志，真正的动作（压制 Disable、必要时把画面切过去）在会话
                //   循环里做 —— 它要和 capture 的重建放在同一条线程上，否则就是那个
                //   "回调线程碰 capture" 的 use-after-free。
                if (event.flags == 0 && (event.value1 == 0 || event.value1 == 1)) {
                    const bool requested = event.value1 == 1;
                    if (virtual_display_requested.exchange(requested) != requested) {
                        append_capture_log(
                            requested
                                ? "virtual display: client asked to keep it up for this session"
                                : "virtual display: client withdrew the request to keep it up");
                    }
                }
                return;
            }
            if (valid_header &&
                event.type == remoe::protocol::InputType::SetCursorCompositing) {
                // ★★★ 0.8.12: 画面里要不要带系统光标。
                //
                // 非致命，与上面几条同策略。只有 0 和 1 有意义，别的值当没看见 —— 一个未知值
                // 绝不能被读成"要"，那会凭空多出一个光标。
                //
                // ★ 为什么必须由客户端说了算：两头都画就是两个光标。本客户端平时自己画一个
                //   （跟着手指走的虚拟指针），而"不勾虚拟光标"时它要靠画面里那个真实的
                //   —— 而 DXGI 的纹理不含光标，所以要由这里打开。
                if (event.flags == 0 && event.value2 == 0 &&
                    (event.value1 == 0 || event.value1 == 1)) {
                    const int requested = event.value1 == 1 ? 1 : 0;
                    if (cursor_compositing_request.exchange(requested) != requested) {
                        append_capture_log(
                            requested == 1
                                ? "cursor: client wants the system cursor in the picture"
                                : "cursor: client wants the picture WITHOUT the system cursor");
                    }
                }
                return;
            }
            if (valid_header &&
                event.type == remoe::protocol::InputType::RequestClipboardHistory) {
                // ★★★ 0.8.15: 客户端订阅/退订剪贴板历史。
                //
                // 非致命，与上面几条同策略。value1 只认 0/1；flags 必须为 0。
                // ★ 这里只置标志，真正的发送在会话循环里做 —— 那个循环已经持有
                //   clipboard_history_mutex 的读取路径和 control_channel，回调线程不该碰。
                if (event.flags == 0 && event.value2 == 0 &&
                    (event.value1 == 0 || event.value1 == 1)) {
                    const bool requested = event.value1 == 1;
                    if (clipboard_history_requested.exchange(requested) != requested) {
                        append_capture_log(
                            requested
                                ? "clipboard: client subscribed to the history"
                                : "clipboard: client unsubscribed from the history");
                    }
                }
                return;
            }
            if (valid_header && event.type == remoe::protocol::InputType::SendSas) {
                // ★ Ctrl+Alt+Del. Not a keystroke: Windows swallows the combination
                // from user mode by design and only a service (or a uiAccess process)
                // may ask for it, through sas.dll!SendSAS. This is also the ONLY way
                // to reach the "switch user / sign out / change password" menu on the
                // lock screen, which is what a person stuck there actually needs.
                //
                // Non-fatal like SetDisplayResolution: a malformed value is a newer
                // client's idea of a parameter, not a broken peer.
                if (event.flags == 0 && event.value1 == 1 && event.value2 == 0) {
                    std::string reason;
                    const bool sent = remoe::SecureDesktop::send_sas(reason);
                    append_capture_log(std::string("sas: client requested Ctrl+Alt+Del - ") +
                                       (sent ? "" : "FAILED, ") + reason);
                } else {
                    append_capture_log("sas: client sent a malformed Ctrl+Alt+Del request");
                }
                return;
            }
            if (valid_header && event.type == remoe::protocol::InputType::LockWorkstation) {
                // ★★★ Lock the PC on request.
                //
                // Replaces the client's Win+L chord emulation, which could not be made reliable:
                // win32k only acts on the chord while the modifier is genuinely held, and the gap
                // between "Win down" and "L down" is whatever the network delivers. Measured
                // 2026-10-25: two separate attempts produced a stray "L" typed into the remote
                // desktop instead of a lock (the host log showed L down and L up 11 ms apart).
                //
                // LockWorkStation() is the documented call, it either locks or does not, and there
                // is no timing to get wrong. Non-fatal like the other presentation requests.
                if (event.flags == 0 && event.value1 == 1 && event.value2 == 0) {
                    // ★ Must happen on the thread that owns the interactive window station, which
                    //   is this worker (SYSTEM, session 1). LockWorkStation has no parameters and no
                    //   failure mode worth retrying: a false return means the session cannot be
                    //   locked at all (for example no interactive desktop yet).
                    const BOOL locked = LockWorkStation();
                    append_capture_log(std::string("lock: client requested a screen lock - ") +
                                       (locked ? "ok" : "FAILED (no interactive desktop?)"));
                } else {
                    append_capture_log("lock: client sent a malformed lock request");
                }
                return;
            }
            if (!valid_header) {
                std::cerr << "Invalid remote input event over WebRTC\n";
                session_running = false;
                handshake.changed.notify_all();
                return;
            }
            input_thread.dispatch_input([&](remoe::InputDesktopThread::State) {
                if (!session_running) return;
                const auto bounds = input_bounds.load();
                if (!bounds.width || !bounds.height) return;
                inject_input_event(event, bounds.left, bounds.top, bounds.width, bounds.height,
                                   pressed_keys, pressed_buttons, injection_warning_shown);
            });
            return;
        };
        control_callbacks.on_closed = [&] {
            // ★ Logged. When a session dies before the stream header, this is the ONLY place the
            // host can record that anything happened at all: the transport never reached the
            // session loop, so there is no [session] line, and on_error never fired because
            // nobody reported an error — the transport was simply closed. That silence is what
            // made tonight unreadable: the client said "closed before the stream header" and the
            // host looked like it had never been contacted.
            append_capture_log("[webrtc] transport closed (session loop not reached or finished)");
            session_running = false;
            handshake.changed.notify_all();
        };
        control_callbacks.on_error = [&](std::string error) {
            std::cerr << "WebRTC control error: " << error << '\n';
            // ★ This error tears the session down (`session_running = false`), so it is the single
            // most important thing to keep after the fact — and `cerr` does not survive the elevated
            // re-launch. Without this line a failed negotiation leaves the user with a black screen
            // and the host with no record of why.
            append_capture_log("[webrtc] control error: " + error);
            session_running = false;
            handshake.changed.notify_all();
        };

        std::unique_ptr<remoe::WebRtcTransport> control_channel;
        try {
            auto on_registered = [&] {
                if (options.legacy_invite) {
                    if (!invite_printed) {
                        std::cout << "WebRTC invite URL: " << signaling_invite << '\n';
                        invite_printed = true;
                    } else {
                        std::cout << "Signaling reconnected\n";
                    }
                } else if (first_registration) {
                    std::cout << "Host is online in the account device list\n";
                    if (options.on_online) options.on_online();
                    first_registration = false;
                } else {
                    std::cout << "Signaling reconnected\n";
                }
                if (released_silent_peer) {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                        Clock::now() - *released_silent_peer).count();
                    append_capture_log("[webrtc] host registered after silent peer release ms=" +
                                       std::to_string(elapsed));
                    released_silent_peer.reset();
                }
                std::cout << "Waiting for client (Ctrl+C to stop)\n" << std::flush;
            };
#if defined(REMOE_ENABLE_PAIRED_DIRECT)
            if (listener) {
                control_channel = listener->accept(direct_key, std::move(control_callbacks),
                    [] { return !g_running.load(); }, host_encodable);
                if (!control_channel) break;
            } else
#endif
            if (options.legacy_invite) {
                control_channel = remoe::establish_webrtc_over_websocket(
                    remoe::WebRtcTransport::Role::Answerer, signaling_invite,
                    std::move(control_callbacks), (std::chrono::milliseconds::max)(),
                    [] { return !g_running.load(); }, std::move(on_registered),
                    host_encodable);
            } else {
                control_channel = remoe::establish_managed_host_webrtc(
                    options.signaling_url, *host_identity, std::move(control_callbacks),
                    (std::chrono::milliseconds::max)(),
                    [] { return !g_running.load(); }, std::move(on_registered),
                    host_encodable, session_flag);
            }
            active_transport = control_channel.get();
        } catch (const std::exception& error) {
            session_running = false;
            if (!g_running) break;
            std::cerr << "Client WebRTC setup failed: " << error.what()
                      << "\nHost remains available\n";
            // ★★★ Keep this in the capture log, not only on the console (2026-10-05).
            //
            //   The whole afternoon of 2026-10-05 was spent on a "TLS handshake failed: EOF"
            //   that appeared only in the console window. The durable log — the one that
            //   survives the elevated re-launch and can be read after the fact — had *nothing*
            //   about it, so there was no way to tell "never contacted the server" from
            //   "contacted and was cut off". One line here would have answered it immediately.
            //
            //   ★ Rate-limited on purpose: a phone hotspot reproduced this failure every ~50 ms,
            //     and an unthrottled line would have buried the log. Log when the reason changes,
            //     otherwise at most once a minute.
            static std::string last_signaling_error;
            static std::chrono::steady_clock::time_point last_signaling_log{};
            const auto now = std::chrono::steady_clock::now();
            const std::string reason = error.what();
            if (reason != last_signaling_error ||
                now - last_signaling_log >= std::chrono::seconds(60)) {
                last_signaling_error = reason;
                last_signaling_log = now;
                append_capture_log("[signaling] setup failed: " + reason);
                // ★ Point at the one cause this environment actually hits (2026-10-05).
                //
                //   The signaling hostname is reachable **only over IPv6** here: its IPv4 path is
                //   cut by the cloud provider's "domain not filed" interception, and the client sees
                //   exactly this — a TLS read that gets EOF. Without this line the log says "TLS
                //   failed" and leaves the reader to guess; the real question to ask is "does this
                //   machine have a working IPv6 at all?".
                //
                //   This is a *hint*, not a diagnosis: it is emitted whenever the failure looks
                //   transport-level, because verifying IPv6 availability cheaply would need
                //   iphlpapi (not currently linked) and this must not add a build dependency.
                if (reason.find("TLS") != std::string::npos ||
                    reason.find("EOF") != std::string::npos ||
                    reason.find("timed out") != std::string::npos) {
                    append_capture_log(
                        "[signaling] hint: if this machine has no usable IPv6, that hostname cannot "
                        "be reached at all (its IPv4 is intercepted and shows up as a TLS EOF). "
                        "Check the router/ISP IPv6 first.");
                }
            }
            continue;
        }

        remoe::protocol::ClientConfig request;
        {
            std::unique_lock lock(handshake.mutex);
            while (g_running && session_running &&
                   !(handshake.request.has_value() && handshake.video_open)) {
                handshake.changed.wait_for(lock, std::chrono::milliseconds(250));
            }
            if (!g_running || !session_running) {
                control_channel->close();
                continue;
            }
            request = *handshake.request;
        }

        StreamSettings settings;
        // Extended flags belong only to a locked v12 control stream. Preserve the legacy validator.
        auto legacy_settings = request;
        const auto paired_version = control_channel->paired_version();
        if (paired_version == remoe::paired_wire::kPairedVersion) {
            legacy_settings.flags &= remoe::paired_wire::kLegacyClientFlags;
        }
        if ((paired_version != remoe::paired_wire::kLegacyVersion &&
             paired_version != remoe::paired_wire::kPairedVersion) ||
            request.flags != control_channel->paired_client_flags() ||
            !validate_client_settings(legacy_settings, options, settings)) {
            std::cerr << "Client rejected: invalid paired stream request\n";
            control_channel->close();
            continue;
        }

        // ── Codec negotiation ───────────────────────────────────────────────────────────────────
        // The RTP codec is fixed by SDP. Independently negotiated VCHK frames go
        // only over the data channel and are described by CodecSupport + StreamHeader.

        const bool codec_selection_supported =
            (request.flags & remoe::protocol::kClientCodecSelection) != 0;
        const bool channel_codec = (request.flags & remoe::paired_wire::kClientChannelCodec) != 0;
        // Pre-negotiation default: the only codec every client of this protocol version can decode.
        std::uint32_t client_codec_mask = remoe::protocol::kCodecBitAv1;
        if (codec_selection_supported) {
            std::unique_lock lock(handshake.mutex);
            handshake.changed.wait_for(lock, std::chrono::milliseconds(500),
                                       [&] { return handshake.codec_offer.has_value(); });
            if (handshake.codec_offer) {
                client_codec_mask = channel_codec ? *handshake.codec_offer :
                    (*handshake.codec_offer & remoe::protocol::kAllCodecBits);
            } else if (channel_codec) {
                client_codec_mask = 0;  // never infer an independent decoder from a missing report
            } else {
                // It promised a capability and then did not use it. Rather than guessing which codec
                // it wanted, assume it can decode whatever it was going to ask about.
                std::cerr << "codec negotiation: client advertised kClientCodecSelection but sent "
                             "no offer within 500ms; assuming it can decode anything\n";
                client_codec_mask = remoe::protocol::kAllCodecBits;
            }
        }

        // Derived from the process-wide probe taken before the loop, so the negotiation and the
        // transport are answering from the same facts. `host_hardware_mask` is filled there too.
        std::uint32_t host_codec_mask = 0;
        for (const auto codec : host_encodable) {
            host_codec_mask |= remoe::protocol::codec_bit(remoe::codec_wire_value(codec));
        }
        const auto track_wire = remoe::codec_wire_value(control_channel->negotiated_video_codec());
        const auto chosen_wire = remoe::paired_wire::stream_codec(
            {paired_version, request.flags}, client_codec_mask, host_codec_mask, track_wire);
        std::optional<remoe::VideoCodec> chosen_codec =
            remoe::video_codec_from_wire(chosen_wire);
        if (!chosen_codec) {
            std::cerr << "codec negotiation failed: client offers "
                      << remoe::protocol::codec_mask_summary(client_codec_mask)
                      << ", this host can encode "
                      << remoe::protocol::codec_mask_summary(host_codec_mask)
                      << " — closing rather than sending a codec the client cannot decode\n";
            control_channel->close();
            continue;
        }
        if (!channel_codec && chosen_wire !=
            remoe::protocol::choose_shared_codec(client_codec_mask, host_codec_mask)) {
            append_capture_log("[codec] MISMATCH: following negotiated RTP track");
        } else if (channel_codec) {
            append_capture_log("[codec] independent data channel; RTP track=" +
                std::string(remoe::codec_name(control_channel->negotiated_video_codec())));
        }

        std::cout << "codec negotiation: client="
                  << remoe::protocol::codec_mask_summary(client_codec_mask) << " host="
                  << remoe::protocol::codec_mask_summary(host_codec_mask) << " chosen="
                  << remoe::codec_name(*chosen_codec) << '\n';
        // ★ Mirrored into the capture log on purpose. `remoe_host_console.log` is opened by the
        // launcher, and an elevated re-launch cannot inherit that handle — so every `std::cout`
        // line above is lost in exactly the configuration people actually run (`--admin`).
        // The capture log is the one file that is demonstrably written, so anything needed to
        // diagnose a session has to appear here too. (2026-09-28: the codec actually chosen was
        // invisible, which is why the H265/H264 failures had to be re-derived from the client.)
        append_capture_log(std::string("[codec] negotiation: client=") +
                           std::string(remoe::protocol::codec_mask_summary(client_codec_mask)) +
                           " host=" +
                           std::string(remoe::protocol::codec_mask_summary(host_codec_mask)) +
                           " chosen=" + std::string(remoe::codec_name(*chosen_codec)));

        // Tell the client what we can do, so its picker shows the real options — including the
        // unusable ones with their flags clear, rather than quietly omitting them.
        if (codec_selection_supported) {
            std::vector<std::uint8_t> support_payload(
                sizeof(remoe::protocol::CodecSupportHeader) +
                sizeof(remoe::protocol::CodecSupportEntry) * remoe::protocol::kCodecPreferenceCount);
            auto* support =
                reinterpret_cast<remoe::protocol::CodecSupportHeader*>(support_payload.data());
            *support = remoe::protocol::CodecSupportHeader{};
            support->count = static_cast<std::uint32_t>(remoe::protocol::kCodecPreferenceCount);
            support->current = chosen_wire;
            auto* entries = reinterpret_cast<remoe::protocol::CodecSupportEntry*>(
                support_payload.data() + sizeof(*support));
            for (std::size_t index = 0; index < remoe::protocol::kCodecPreferenceCount; ++index) {
                const std::uint32_t codec = remoe::protocol::kCodecPreferenceOrder[index];
                const std::uint32_t bit = remoe::protocol::codec_bit(codec);
                entries[index].codec = codec;
                if ((host_codec_mask & bit) != 0) {
                    entries[index].flags |= remoe::protocol::kCodecSupported;
                }
                if ((host_hardware_mask & bit) != 0) {
                    entries[index].flags |= remoe::protocol::kCodecHardware;
                }
            }
            if (!control_channel->send_binary(support_payload)) {
                std::cerr << "codec negotiation: could not send the codec list\n";
            }
        }

        const bool low_latency_video =
            (request.flags & remoe::protocol::kClientLowLatencyVideo) != 0;
        if (low_latency_video) {
            std::unique_lock lock(handshake.mutex);
            while (g_running && session_running && !handshake.video_data_open) {
                handshake.changed.wait_for(lock, std::chrono::milliseconds(250));
            }
            if (!g_running || !session_running) {
                control_channel->close();
                continue;
            }
        }
        clipboard_enabled = (request.flags & remoe::protocol::kClientClipboardText) != 0;
        const bool stream_status_enabled =
            (request.flags & remoe::protocol::kClientStreamStatus) != 0;
        const bool cursor_state_enabled =
            (request.flags & remoe::protocol::kClientCursorState) != 0;
        display_modes_supported =
            (request.flags & remoe::protocol::kClientDisplayModes) != 0;
        // ★★★ 0.8.12: 光标合成 —— 客户端说过的听客户端的，**没说过就用这个后端的历史默认**。
        //
        // ★ 为什么不再是 `!cursor_state_enabled`：那个推导把"GDI 的默认"硬编进了两端，而
        //   DD 的默认恰好相反。照它改的话，某个客户端只要声明了光标能力，DD 就会**开始**
        //   画光标（它以前从没画过）—— 一个没人要求的行为变化，而且表现为"突然多一个光标"。
        //   见 kDefaultCursorCompositing。
        //
        // ★ 与虚拟屏那条请求同族：客户端在收到 kDisplayModesCursorCompositing 之前不会发
        //   这条消息（旧主机对不认识的 input type 是结束会话）。
        // ★★★ 0.8.13: 这里只设**初值**，真正的对齐在会话循环里（见那段注释）。
        //
        // ★★ 0.8.12 的错就在这：把这里当成"应用客户端选择"的地方，而客户端那条请求是在
        //   **会话开始之后**才到的（它要等 DisplayModes 到达才敢发）。于是这里取到的永远是
        //   `-1`（"没说过"）⇒ 用了后端默认值，而此后**再没有人把请求应用上去**。
        //   真机证据（2026-09-30 21:40）：
        //     21:40:06.888 cursor: client wants the system cursor in the picture   ← 请求到了
        //     21:40:08.886 cursor: compositing=off pipeline=ok cursor=none yet     ← 但仍是 off
        const int cursor_request = cursor_compositing_request.load();
        capture->set_cursor_compositing_enabled(
            cursor_request < 0 ? kDefaultCursorCompositing : cursor_request != 0);
        {
            std::lock_guard lock(adaptive_controller_mutex);
            adaptive_controller.reset();
        }

        const bool repair_video = !low_latency_video && control_channel->video_repair_negotiated();
        const bool weak_network = repair_video || (paired_version == remoe::paired_wire::kPairedVersion &&
            (request.flags & remoe::paired_wire::kClientWeakNetwork) != 0);
        std::uint32_t working_bitrate_bps = settings.bitrate_bps;
        std::uint64_t pacing_bitrate_bps = low_latency_video ? 0 :
            static_cast<std::uint64_t>(settings.bitrate_bps) * 2u;
        std::chrono::milliseconds pacing_interval{2};
        if (!low_latency_video &&
            settings.rate_control == remoe::protocol::VideoRateControl::Cbr) {
            auto controller = std::make_shared<remoe::AdaptiveStreamController>(
                settings.bitrate_bps, settings.fps,
                weak_network ? remoe::AdaptiveStreamController::Policy::WeakNetwork
                             : remoe::AdaptiveStreamController::Policy::Classic);
            const auto initial = controller->initial_decision();
            working_bitrate_bps = initial.media_bitrate_bps;
            pacing_bitrate_bps = initial.pacing_bitrate_bps;
            pacing_interval = initial.pacing_interval;
            {
                std::lock_guard lock(adaptive_controller_mutex);
                adaptive_controller = std::move(controller);
            }
        }
        if (!low_latency_video &&
            (!control_channel->configure_video_pacing(pacing_bitrate_bps) ||
             !control_channel->update_video_pacing(pacing_bitrate_bps, pacing_interval))) {
            std::cerr << "Could not configure the WebRTC RTP video pacer\n";
            control_channel->close();
            continue;
        }
        if (low_latency_video) {
            std::cout << "WebCodecs low-latency channel: immediate frame delivery; media "
                      << working_bitrate_bps / 1'000'000.0 << " Mbps\n";
        } else {
            std::cout << "Adaptive RTP pacing: " << pacing_bitrate_bps / 1'000'000.0
                      << " Mbps, " << pacing_interval.count() << " ms; media starts at "
                      << working_bitrate_bps / 1'000'000.0 << " Mbps, client ceiling "
                      << settings.bitrate_bps / 1'000'000.0 << " Mbps\n";
        }

        // Mutable: a display switch inside the session may change the captured
        // geometry, and the encoder, the StreamHeader and the texture the DD
        // capture renders into all have to be rebuilt for the new size (see the
        // hot-resize block in the recovery path below).
#if defined(REMOE_GDI_AV1_HOST)
        // The GDI upload path does not rescale frames, so encode at the captured
        // display size; the real size is reported back through StreamHeader.
        const int encode_scale_percent = 100;
#else
        const int encode_scale_percent = settings.scale_percent;
#endif
        std::uint32_t encoded_width = scaled_dimension(capture->width(), encode_scale_percent);
        std::uint32_t encoded_height = scaled_dimension(capture->height(), encode_scale_percent);

        // The control boundary only exposes bit 8 on a validated v12 Config.
        const bool paired_desktop_geometry = paired_version == remoe::paired_wire::kPairedVersion &&
            (request.flags & remoe::paired_wire::kClientDesktopGeometry) != 0;
#if !defined(REMOE_CPU_CAPTURE_HOST)
        std::uint32_t resolution_budget = working_bitrate_bps;
        std::optional<remoe::paired_resolution::ResolutionLadder> resolution_ladder;
        const bool client_requested_resize = paired_desktop_geometry &&
            (request.flags & remoe::paired_wire::kClientDynamicResolution) != 0;
        if (remoe::paired_resolution::can_adapt(client_requested_resize || repair_video,
                *chosen_codec == remoe::VideoCodec::Av1,
                static_cast<bool>(current_adaptive_controller()))) {
            resolution_ladder.emplace(
                remoe::paired_resolution::Size{encoded_width, encoded_height},
                settings.bitrate_bps);
        }
#endif

        // The CAPTURE geometry the encoder above was sized for. Kept separately
        // from encoded_width/height because the two differ by scale_percent, and
        // because the geometry watch compares against the capture, not against
        // the encoder. Updated by install_capture() alongside the encoder.
        std::uint32_t encoded_source_width = capture->width();
        std::uint32_t encoded_source_height = capture->height();
        std::int32_t encoded_source_left = capture->left();
        std::int32_t encoded_source_top = capture->top();

#if defined(REMOE_X264_HOST)
        auto encoder = remoe::create_x264_h264_encoder(
            encoded_width, encoded_height, settings.fps, working_bitrate_bps);
#elif defined(REMOE_GDI_AV1_HOST)
        auto encoder = remoe::create_cpu_video_encoder(*chosen_codec,
            encoded_width, encoded_height, settings.fps, working_bitrate_bps,
            settings.rate_control, settings.quality);
#else
        auto encoder = remoe::create_video_encoder(*chosen_codec,
            capture->device(), encoded_width, encoded_height,
            settings.fps, working_bitrate_bps,
            settings.rate_control, settings.quality);
        capture->use_device(encoder->device());
#endif
        std::cout << "Client requested: " << settings.fps << " fps, ";
        if (settings.rate_control == remoe::protocol::VideoRateControl::FixedQuality) {
            std::cout << "fixed quality " << settings.quality;
        } else {
            std::cout << settings.bitrate_bps / 1'000'000.0 << " Mbps CBR";
        }
        std::cout << ", " << settings.scale_percent << "% resolution ("
                  << encoded_width << 'x' << encoded_height << ")\n";
        append_capture_log(std::string("[codec] encoder=") + std::string(encoder->name()) +
                           " codec=" + std::string(remoe::codec_name(*chosen_codec)) + " " +
                           std::to_string(encoded_width) + "x" + std::to_string(encoded_height) +
                           "@" + std::to_string(settings.fps));

        remoe::protocol::StreamHeader stream_header;
        // ★ The codec actually in use — announced rather than assumed. The client compares this with
        // what it offered instead of trusting that its request was honoured, so a negotiation
        // mistake surfaces as a mismatch on its side rather than as garbage on the screen.
        stream_header.codec = chosen_wire;
#if defined(REMOE_X264_HOST)
        stream_header.codec_profile = encoder->profile_level_id();
#endif
        const auto initial_header_size = remoe::paired_resolution::stream_header_size(
            paired_desktop_geometry, {encoded_source_width, encoded_source_height},
            {encoded_width, encoded_height});
        stream_header.width = initial_header_size.width;
        stream_header.height = initial_header_size.height;
        stream_header.fps_num = settings.fps;
        stream_header.bitrate_bps = settings.bitrate_bps;
        stream_header.rate_control = settings.rate_control;
        stream_header.quality = settings.quality;
        // ★ Every field the client validates, in the log that is actually written — so a rejected
        // StreamHeader can be answered by reading one line instead of re-deriving the host's
        // behaviour from the client's error string. (This is the line that would have shown
        // `profile=0` for H.264 immediately; the client demanded 1..0xffffff and closed the session.)
        append_capture_log("[codec] stream header: codec=" +
                           std::string(remoe::codec_name(*chosen_codec)) + " profile=" +
                           std::to_string(stream_header.codec_profile) + " rate_control=" +
                           std::to_string(static_cast<std::uint32_t>(stream_header.rate_control)) +
                           " quality=" + std::to_string(stream_header.quality));
        if (!control_channel->send_binary(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(&stream_header), sizeof(stream_header)))) {
            continue;
        }
        if (stream_status_enabled &&
            !send_stream_status(*control_channel,
                settings.rate_control == remoe::protocol::VideoRateControl::Cbr
                    ? working_bitrate_bps : 0,
                pacing_bitrate_bps,
                // No frame has been encoded yet, so there is no average to report.
                0)) {
            continue;
        }

        {
            std::unique_lock lock(handshake.mutex);
            while (g_running && session_running && !handshake.client_ready) {
                handshake.changed.wait_for(lock, std::chrono::milliseconds(250));
            }
        }
        if (!g_running || !session_running) {
            control_channel->close();
            continue;
        }

        // Start only after both endpoints agree and the stream is ready. The receiver
        // outlives callbacks; the workers must be stopped before the transport is destroyed.
        struct StopFiles {
            remoe::NativeFileSession& files;
            ~StopFiles() { files.stop(); }
        } stop_files{native_files};
        if (options.enable_file_clipboard && paired_version == remoe::paired_wire::kPairedVersion &&
            (request.flags & remoe::paired_wire::kClientFile) != 0) {
            try {
                native_files.start(*control_channel);
            } catch (const std::exception&) {
                std::cerr << "File transport unavailable for this session\n";
            }
        }

#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
        // The authorized offer and client-ready control handshake are both required.
        // No endpoint is opened for listeners, old peers, or rejected audio tracks.
        std::jthread audio_worker;
        const auto audio_bitrate = control_channel->audio_send_bitrate_bps();
        if (options.enable_system_audio && audio_bitrate != 0) {
            try {
                audio_worker = std::jthread([&, audio_bitrate](std::stop_token stop) {
                    const auto session_active = [&] {
                        return g_running.load() && session_running.load() && control_channel->is_open();
                    };
                    const auto audio_active = [&] {
                        return session_active() && control_channel->is_audio_open() &&
                            control_channel->state() == remoe::WebRtcTransport::State::Connected;
                    };
                    while (!stop.stop_requested() && session_active()) {
                        if (!audio_active()) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(50));
                            continue;
                        }
                        remoe::capture_system_audio(stop, audio_active,
                            [&](std::span<const std::uint8_t> packet, std::uint64_t time_us) {
                                if (audio_active()) (void)control_channel->send_audio_frame(packet, time_us);
                            }, [](const char* error) { std::cerr << "System audio: " << error << '\n'; },
                            audio_bitrate);
                        if (audio_active()) break; // Endpoint failure, not a transient ICE interruption.
                    }
                });
            } catch (const std::exception& error) {
                std::cerr << "Could not start optional system audio worker: " << error.what() << '\n';
            }
        }
#endif

        bool first_input = true;
        bool first_clipboard_poll = true;
        std::optional<remoe::protocol::CursorState> last_cursor_state;
        std::uint32_t outbound_cursor_sequence = 0;
        std::uint64_t frame_number = 0;
        // Consecutive acquire() failures, reset on the first good frame. Drives
        // the backoff and the "still failing" logging in the recovery block.
        // Declared for every back end: the capture-recovery guard is shared.
        unsigned capture_failures = 0;
#if !defined(REMOE_CPU_CAPTURE_HOST)
        remoe::CaptureFastRetry fast_retry;
#endif
        // When a frame was last captured successfully. Drives the
        // virtual-display starvation test: see kCaptureStarvedAfter. Seeded to
        // "now" so a session that has not yet produced a frame is not instantly
        // treated as starved.
        //
        // ★ Only advanced once kCaptureStableFrames good frames have arrived in
        // a row. A screen that has been switched off does not fail every
        // acquire: measured 2026-09-27 the log read
        //   "capture rebuild failed ... 0x80070057"
        //   "capture recovered after 1 failure(s)"
        //   "capture rebuild failed ... 0x80070005"
        //   "capture recovered after 2 failure(s)"
        // i.e. one or two frames succeed between failures, forever. Advancing
        // this timestamp on any single good frame therefore kept resetting the
        // starvation clock (the log never left "frames are flowing" while the
        // picture was frozen), and the virtual display was never started.
        // Requiring a short unbroken run is what separates "the capture works"
        // from "the capture occasionally manages a stale frame".
        // When a real frame last arrived. Drives the virtual-display starvation
        // test: see kCaptureStarvedAfter.
        //
        // ★★★ Deliberately NOT refreshed by acquire()'s no_frame. "No new frame"
        // and "the capture is broken" are different questions, and this clock
        // answers only the second one - by counting actual frames.
        //
        // 0.7.13 refreshed it on no_frame too, reasoning that a duplication which
        // answers at all must be alive. That broke the virtual display: with the
        // panel switched off but its cable still in, the output stays attached
        // and AcquireNextFrame just times out forever, so the clock never went
        // stale, capture_starved never became true, and the virtual display was
        // never started (reported by the user on 0.7.14). A powered-off panel and
        // an idle desktop are indistinguishable from the capture API, so the
        // clock has to err towards calling it starved: a desktop that is one
        // screen too wide is usable, a frozen picture is not.
        //
        // ★ Only advanced once kCaptureStableFrames good frames have arrived in
        // a row. A screen that has been switched off does not fail every
        // acquire: measured 2026-09-27 the log read
        //   "capture rebuild failed ... 0x80070057"
        //   "capture recovered after 1 failure(s)"
        //   "capture rebuild failed ... 0x80070005"
        //   "capture recovered after 2 failure(s)"
        // i.e. one or two frames succeed between failures, forever. Advancing
        // this timestamp on any single good frame therefore kept resetting the
        // starvation clock (the log never left "frames are flowing" while the
        // picture was frozen), and the virtual display was never started.
        // Requiring a short unbroken run is what separates "the capture works"
        // from "the capture occasionally manages a stale frame".
        // When a display somebody could actually look at was last present.
        //
        // ★★ The second, independent way for the capture to be useless, and the
        // one that took longest to find. A panel that has been switched off does
        // not necessarily stop the capture: on this machine its output lingers in
        // a fallback 1920x1080 mode, Windows keeps compositing that desktop, and
        // AcquireNextFrame happily returns a frame every time anything moves - so
        // "no frames" never fires and the virtual display is never started.
        // Measured 2026-09-27 with the panel off: \\.\DISPLAY1 attached and
        // PRIMARY at 1920x1080, the capture producing frames, and NO monitor
        // device under the output. Requiring "no usable display" as well catches
        // that case, and does it without the false positives the frame clock has
        // (an idle desktop still has a monitor).
        auto last_usable_display = Clock::now();
        // Do not rebuild the capture before this instant. Set after every
        // rebuild so a display topology that is still settling (each step of a
        // monitor being turned off invalidates duplication again) costs one
        // rebuild instead of a storm. See kCaptureRebuildHoldoff.
        auto capture_rebuild_hold_until = Clock::now();
        // Guards the "capture recovered" line so it is written once per outage
        // rather than once per good frame. capture_failures is deliberately left
        // non-zero inside the hold-off window (that is what keeps the rebuild
        // throttle working), so the counter alone cannot tell "just recovered"
        // from "still recovering".
        bool capture_recovery_logged = false;
        const std::size_t low_latency_buffer_limit = (std::clamp)(
            static_cast<std::size_t>(settings.bitrate_bps / 8u / 40u),
            std::size_t{64 * 1024}, std::size_t{512 * 1024});
        bool can_reconfigure_bitrate = true;
        remoe::paired_encoder_recovery::Recovery encoder_recovery;
        std::string recovery_encoder_name;
        std::uint32_t recovery_codec_profile = 0;
#if !defined(REMOE_CPU_CAPTURE_HOST)
        // The SDR encoder and negotiated RTP track remain intact. Never send a PQ
        // frame to them, even while the first HDR frame is being prepared.
        bool hdr_pending = (request.flags & remoe::paired_wire::kClientHdr10) != 0;
        const bool hdr_switch = (request.flags & remoe::paired_wire::kClientHdrSwitch) != 0;
        std::uint32_t hdr_round = hdr_switch ? 1u : 0u;
        bool hdr_offered = false;
        std::unique_ptr<remoe::VideoEncoder> hdr_encoder;
        struct StopHdrCapture {
            std::unique_ptr<CaptureType>& source;
            std::unique_ptr<remoe::VideoEncoder>& active;
            ~StopHdrCapture() { if (active && source) source->end_hdr_capture(); }
        } stop_hdr_capture{capture, hdr_encoder};
        std::uint64_t hdr_frame = 0;
        const auto send_hdr_control = [&](const remoe::paired_wire::HdrMessage& msg) {
            return control_channel->send_binary(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(&msg), sizeof(msg)));
        };
        const auto send_hdr_stop = [&] {
            remoe::paired_wire::HdrMessage stop;
            stop.codecs = hdr_round << 16;
            send_hdr_control(stop);
        };
        const auto restore_sdr = [&](const char* reason) {
            if (!hdr_offered) return;
            hdr_offered = false;
            if (hdr_encoder) {
                hdr_encoder->discard_input();
                hdr_encoder.reset();
                key_frame_requested = true;
                if (capture) capture->end_hdr_capture();
            }
            send_hdr_stop();
            append_capture_log(std::string("[hdr] SDR/RTP: ") + reason);
        };
        auto check_output_at = Clock::time_point{};
        bool offered_on_hdr_output = false;
        remoe::paired_hdr10::Recovery hdr_recovery;
        const auto next_hdr_round = [&](bool new_target = true) {
            if (new_target) hdr_recovery.reset();
            if (!hdr_switch || hdr_round >= 0xffffu) return false;
            hdr_upgrade.replace_display();
            ++hdr_round;
            hdr_frame = 0;
            hdr_pending = true;
            append_capture_log("[hdr] recheck display: round=" + std::to_string(hdr_round));
            return true;
        };
        const auto offer_hdr = [&] {
            hdr_pending = false;
            const auto info = capture->color_info();
            append_capture_log("[hdr] HDR check: DXGI=" + std::to_string(info.source) +
                " snapshot=" + std::to_string(info.snapshot) +
                " white_known=" + std::to_string(info.white_known) +
                " inverse_white=" + std::to_string(info.inverse_white));
            remoe::paired_wire::HdrMessage msg;
            offered_on_hdr_output = capture->hdr10_output();
            if (offered_on_hdr_output && !capture->cursor_compositing_enabled()) {
                msg.codecs = remoe::nvenc_hdr10_mask(capture->device(), encoded_width, encoded_height);
            }
            msg.width = encoded_width;
            msg.height = encoded_height;
            msg.codecs |= hdr_round << 16;
            if (!(msg.codecs & remoe::paired_wire::kHdrMask) || ((encoded_width | encoded_height) & 1u) ||
                encoded_width > 8192 || encoded_height > 8192 || !hdr_upgrade.offer(msg)) {
                append_capture_log(!offered_on_hdr_output ? "[hdr] SDR only: output not PQ" :
                    capture->cursor_compositing_enabled() ? "[hdr] SDR only: system cursor" :
                    "[hdr] SDR only: encoder or geometry unavailable");
                send_hdr_stop();
                return;
            }
            hdr_offered = send_hdr_control(msg);
        };
        const auto retry_hdr = [&](const char* reason) {
            restore_sdr(reason);
            if (hdr_switch) hdr_recovery.schedule(Clock::now());
        };
        const auto select_video_path = [&] {
            if (hdr_recovery.take(Clock::now()) && !hdr_offered && !hdr_pending &&
                next_hdr_round(false)) offer_hdr();
            if (!hdr_offered) return;
            const auto choice = hdr_upgrade.selection(encoded_width, encoded_height);
            if (!choice || capture->cursor_compositing_enabled()) {
                const bool retry = hdr_upgrade.retry_requested();
                if (retry) {
                    // A real Surface loss can recur on every foreground transition. The
                    // client limits decoder retries separately; do not exhaust the host budget.
                    hdr_recovery.reset();
                    retry_hdr("client paused HDR");
                } else restore_sdr("client, geometry or cursor mode changed");
                return;
            }
            if (!*choice) return;
            if (!control_channel->is_video_data_open()) {
                restore_sdr("optional video channel unavailable");
                return;
            }
            if (hdr_encoder) return;
            const auto codec = *choice == remoe::protocol::kCodecBitAv1
                ? remoe::VideoCodec::Av1 : remoe::VideoCodec::H265;
            try {
                hdr_encoder = remoe::create_nvenc_hdr10_encoder(codec, capture->device(),
                    encoded_width, encoded_height, settings.fps, working_bitrate_bps,
                    settings.rate_control, settings.quality);
                capture->request_replay();
                key_frame_requested = true;
                append_capture_log(std::string("[hdr] selected P010 BT.2020 PQ limited: ") +
                    std::string(remoe::codec_name(codec)));
            } catch (const std::exception&) {
                restore_sdr("10-bit encoder unavailable");
            }
        };
#endif
        const auto encoder_failed = [&](const char* stage, const std::exception& error) {
#if !defined(REMOE_CPU_CAPTURE_HOST)
            restore_sdr("encoder recovery");
#endif
            if (encoder) {
                recovery_encoder_name = encoder->name();
                recovery_codec_profile = encoder->profile_level_id();
#if !defined(REMOE_CPU_CAPTURE_HOST)
                encoder->discard_input();
#endif
                // Never drain an invalid encoder or retain its old access units.
                encoder.reset();
            }
            const bool retry = encoder_recovery.failed(Clock::now());
            append_capture_log(std::string("encoder ") + stage + " failed (" +
                std::to_string(encoder_recovery.failures()) + "/" +
                std::to_string(remoe::paired_encoder_recovery::Recovery::kMaxFailures) +
                "): " + error.what());
            return retry;
        };
        auto frame_interval =
            std::chrono::microseconds(1'000'000 / settings.fps);
        auto next_frame = Clock::now();
        auto next_adaptive_update = Clock::now() + std::chrono::milliseconds(250);
        // Next virtual-display policy check (see the loop body). Only meaningful
        // with --manage-vdd.
        auto next_vdd_check = Clock::now() + std::chrono::seconds(2);
        // ★ 0.8.12: 光标合成的可观测点（见循环里那个检查）。四个值：下次检查时刻，以及
        //   "上一次报过的状态"—— 只在变化时说话，避免每 2 秒一行把 capture.log 淹掉。
        auto next_cursor_check = Clock::now() + std::chrono::seconds(2);
        bool cursor_reported = false;
        bool cursor_report_wanted = false;
        bool cursor_report_failed = false;
        bool cursor_report_ready = false;
        // When the pacer's backlog first blocked capture; time_point{} means "not blocked".
        auto starved_since = Clock::time_point{};
        //
        // ---- last-resort session guard ---------------------------------------
        //
        // The capture-recovery block below handles the expected failure (a
        // display switch invalidating the capture handle). This outer try is the
        // backstop for anything else that throws inside a session: a capture
        // failure on a path that has no recovery of its own (the Desktop
        // Duplication host), an encoder rejection, or a bug. Without it, any
        // such throw propagates out of run() to main()'s catch, prints "Error:"
        // and returns 1 — the host process exits and the client cannot
        // reconnect, which is far worse than losing one session.
        //
        // Ending the session and returning to the accept loop is the correct
        // blast radius: the host stays alive and the next client can connect.
        try {
        // ★ 0.8.8: 从这个会话循环开始到它结束为止，空闲看门狗让位 —— 会话期间由下面
        //   每 2 秒的那次调用全权负责，它拿得到 capture 的饥饿计时，而空闲侧没有。
        session_connected = true;
        // 会话级：历史列表只在会话开始发一次、之后每次历史变化再发。用"最后发送的签名"
        // 而不是布尔，因为复制新内容后要更新列表；签名取 (条数, 最新时间戳, 最新长度)，
        // 足够区分一次真实变化，又不必把整份文本比较一遍。
        // ★ 初值取"不可能出现的签名"，保证会话开始**一定**发一次（哪怕是空历史）——
        //   否则客户端会一直显示上一台主机/上一次会话的旧列表。
        std::uint64_t last_clipboard_history_signature = ~0ull;
        // 订阅的上升沿用同一个"不可能签名"重置：面板关掉再打开时，历史没变也必须重发一次，
        // 否则那一次打开会显示空列表（客户端刚重建面板，手里没有旧数据）。
        bool clipboard_history_was_requested = false;
        // ★★★ 0.8.11: 每次会话开始都确认一次"要抓的那块屏还在"。
        //   这正是"重连时不要还想着上次那块虚拟屏"的直接实现：虚拟屏会在**会话之间**
        //   被空闲看门狗收走，而 capture_output_index 是跨会话保持的。只改下标不改
        //   capture 对象（此刻 encoder 还没建，重建不了）—— 第一次 acquire 失败会走
        //   失败重建路径，那时用新下标就成功了。
        ensure_capture_target();

        while (g_running && session_running && control_channel->is_open()) {
            if (link_liveness.expired(Clock::now())) {
                released_silent_peer = Clock::now();
                append_capture_log("[webrtc] confirmed paired heartbeat loss; releasing session");
                break;
            }
            if (encoder_recovery.pending()) {
                if (!encoder_recovery.ready(Clock::now())) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    continue;
                }
                try {
                    std::lock_guard lock(input_mutex);
#if defined(REMOE_X264_HOST)
                    auto candidate = remoe::create_x264_h264_encoder(
                        encoded_width, encoded_height, settings.fps, working_bitrate_bps);
#elif defined(REMOE_GDI_AV1_HOST)
                    auto candidate = remoe::create_cpu_video_encoder(*chosen_codec,
                        encoded_width, encoded_height, settings.fps, working_bitrate_bps,
                        settings.rate_control, settings.quality);
#else
                    // Stage a replacement binding only if the device changes.
                    // Reuse the current output; a concurrent geometry change
                    // belongs to the existing capture/resize path, not this one.
                    const auto stage_capture = [&] {
                        capture->release_output();
                        auto staged = std::make_unique<CaptureType>(capture_output_index);

                        if (staged->device_name() != capture->device_name() ||
                            staged->width() != encoded_source_width ||
                            staged->height() != encoded_source_height ||
                            staged->left() != encoded_source_left ||
                            staged->top() != encoded_source_top) {
                            throw std::runtime_error("desktop changed during encoder recovery");
                        }
                        staged->set_cursor_compositing_enabled(capture->cursor_compositing_enabled());
                        return staged;
                    };
                    std::unique_ptr<CaptureType> rebound;
                    if (FAILED(capture->device()->GetDeviceRemovedReason())) rebound = stage_capture();
                    auto* device = rebound ? rebound->device() : capture->device();
                    auto candidate = recovery_encoder_name.starts_with("NVIDIA NVENC hardware ")
                        ? remoe::create_nvenc_encoder(*chosen_codec, device, encoded_width,
                            encoded_height, settings.fps, working_bitrate_bps,
                            settings.rate_control, settings.quality)
                        : remoe::create_video_encoder(*chosen_codec, device, encoded_width,
                            encoded_height, settings.fps, working_bitrate_bps,
                            settings.rate_control, settings.quality);
#endif
                    if (candidate->name() != recovery_encoder_name ||
                        candidate->profile_level_id() != recovery_codec_profile) {
                        throw std::runtime_error("encoder backend or profile changed during recovery");
                    }
#if !defined(REMOE_CPU_CAPTURE_HOST)
                    if (!rebound && candidate->device() != device) rebound = stage_capture();
                    if (rebound) {
                        rebound->use_device(candidate->device());
                        capture = std::move(rebound);
                    }
#endif
                    encoder = std::move(candidate);
                    // Same geometry, codec and profile: notify in band with the
                    // first IDR/sequence header, not a second StreamHeader.
                    encoder_recovery.rebuilt();
                } catch (const std::exception& error) {
                    if (dynamic_cast<const std::bad_alloc*>(&error) ||
                        dynamic_cast<const std::logic_error*>(&error) ||
                        !encoder_failed("rebuild", error)) throw;
                    continue;
                }
            }

            // Desktop Duplication may block until the screen changes.  Do not
            // retain a deadline that became stale while acquire() was waiting:
            // otherwise the next burst of desktop updates is sent without any
            // pacing while the loop tries to catch up with the old schedule.
            const auto now = Clock::now();
            // Keep the virtual display in step with the physical ones while the
            // session runs, so turning the monitor off mid-session still leaves
            // something to capture. Checked every two seconds: a pnputil start or
            // stop takes a second or two, so a tighter poll would only pile up.
            // ---- 光标合成：每轮对齐一次 --------------------------------------
            //
            // ★★★ 0.8.13 —— 为什么不能只在会话开始时应用一次：
            //
            // 客户端的 SetCursorCompositing 是**会话建立之后**才到的（它要先等到
            // DisplayModes 才知道主机认识这条消息）。会话开始那一刻标志还是 -1，用的是
            // 后端默认值；而请求到达时**没有任何人在听**。真机证据（2026-09-30 21:40）：
            //
            //   21:40:06.888 cursor: client wants the system cursor in the picture   ← 请求到了
            //   21:40:08.886 cursor: compositing=off pipeline=ok cursor=none yet     ← 仍是 off
            //
            // ⇒ 与虚拟屏那条请求采取**同一种写法**：每轮循环读一次标志并对齐。
            //   代价是一次 atomic load 加一次比较；而延迟降到"一帧"（请求到达即生效）。
            //
            // ★ 只在**真的变了**才调 setter：它会在下一次 acquire 里决定走不走那条绘制路径。
            {
                const int cursor_request = cursor_compositing_request.load();
                const bool want_compositing =
                    cursor_request < 0 ? kDefaultCursorCompositing : cursor_request != 0;
                if (capture->cursor_compositing_enabled() != want_compositing) {
                    capture->set_cursor_compositing_enabled(want_compositing);
                }
            }

            // ---- 光标合成的可观测点 ------------------------------------------
            //
            // ★★ 为什么需要它：管线是**运行期**建起来的（着色器现编译），所以"建不起来"
            //    在编译期完全不可见 —— 而它的表现和"功能根本没做"一模一样：用户不勾虚拟
            //    光标之后，画面里依然没有光标。这一行把"没生效"和"没执行"分开。
            //
            // ★ 与 VDD 无关，所以不挂在那条 `options.manage_vdd` 的条件里。
            // ★ 只在状态变化时说话：这台机器上每 2 秒一行会把 capture.log 淹掉。
            if (now >= next_cursor_check) {
                next_cursor_check = now + std::chrono::seconds(2);
                const bool wanted = capture->cursor_compositing_enabled();
                const bool failed = capture->cursor_pipeline_failed();
                const bool ready = capture->cursor_texture_ready();
                if (!cursor_reported || wanted != cursor_report_wanted ||
                    failed != cursor_report_failed || ready != cursor_report_ready) {
                    cursor_reported = true;
                    cursor_report_wanted = wanted;
                    cursor_report_failed = failed;
                    cursor_report_ready = ready;
                    append_capture_log(
                        std::string("cursor: compositing=") + (wanted ? "on" : "off") +
                        " pipeline=" + (failed ? "FAILED (no usable d3dcompiler?)" : "ok") +
                        " cursor=" + (ready ? "available" : "none yet"));
                }
            }

            if (options.manage_vdd && now >= next_vdd_check) {
                next_vdd_check = now + std::chrono::seconds(2);
                // ★ Report a capture that has been failing long enough to mean
                // the display is really gone. This is the signal that survives a
                // monitor whose POWER was switched off with the cable still
                // plugged in: DXGI keeps reporting that output as attached, so
                // the policy's attached-count test can never reach its enable
                // branch, yet DuplicateOutput on it fails every time.
                //
                // ★ Measured against the last frame that actually arrived, not
                // against the consecutive-failure counter. A switched-off
                // display does not fail every acquire forever - the periodic
                // rebuild can briefly succeed - so the counter was reset before
                // it ever reached a threshold (the log showed "recovered after
                // 5", then 7, then 1, with the virtual display never starting).
                // "No usable frame for kCaptureStarvedAfter" is immune to that.
                if (remoe::VirtualDisplayManager::usable_display_count() > 0) {
                    last_usable_display = now;
                }
                // ★★ 0.7.21: the virtual display is decided by ONE question - is
                // there a display somebody can see - so the frame clock no longer
                // feeds it. Letting frames in made the policy drive itself: its own
                // enable/disable changed the topology, which invalidated the capture,
                // which starved the frame clock, which enabled it again.
                const bool no_usable_display = now - last_usable_display >= kCaptureStarvedAfter;
                // ★★★ 0.8.9: 带上客户端的"留着虚拟屏"请求 —— 它只覆盖 Disable 那一支。
                apply_virtual_display_policy(options, "session", no_usable_display,
                                             virtual_display_requested.load());
            }

            // ★★★ 0.8.9: "一键全做"的最后一环 —— 客户端要求开虚拟屏之后，等它被主机认领
            //   出来，**自动把画面切过去**。只做一次（auto_switch_to_virtual_display_done）。
            //
            // 为什么不放进 apply_virtual_display_policy()：切屏是**本会话循环**的活
            //   （release_output + 重建 capture + 重发 StreamHeader 都在下面
            //   pending_display_instance 的处理里），而策略函数还要被空闲看门狗调用 ——
            //   那条路径根本没有 capture，碰它就是那个反复警告过的 use-after-free。
            //
            // 时机：g_vdd_intent 只在虚拟屏**被认领之后**才有效（apply_panel_mode_to_new_display
            //   或 adopt_virtual_display_when_alone 填的，通常比 enable 晚一到两轮轮询），
            //   所以这里等它出现就行，不必自己算时机。
            //
            // ★ 接的是**已有的**切屏通道：把 instance id 塞进 pending_display_instance，下面
            //   那段解析 + 重建 + 重发 StreamHeader 的代码原样复用（包括"已经是这块屏就什么
            //   都不做"的判断）。这一段等于替客户端按了一下屏幕选择，没有第二套切屏逻辑。
            if (virtual_display_requested.load() && !auto_switch_to_virtual_display_done &&
                g_vdd_intent.known && !g_vdd_intent.device_name.empty()) {
                const std::wstring virtual_instance =
                    remoe::display_target_identity(g_vdd_intent.device_name);
                if (!virtual_instance.empty()) {
                    auto_switch_to_virtual_display_done = true;
                    // ★ narrow_ascii 而非 wide_to_utf8：设备实例 id 是 ASCII，而回程
                    //   (SelectDisplayHeader 的处理) 是**逐字符**窄→宽转换的 —— 只有走同一条
                    //   假设，这一对才能原样往返。
                    std::lock_guard lock(input_mutex);
                    pending_display_instance.assign(narrow_ascii(virtual_instance));
                    append_capture_log(
                        "virtual display: switching the capture to " +
                        narrow_for_log(g_vdd_intent.device_name) +
                        " because the client asked for the virtual screen");
                }
            }

            // ---- client-requested display resolution -------------------------
            //
            // ★ Runs on the session loop, never on the callback that received
            // it: set_display_geometry changes a device mode, which invalidates
            // the duplication, and the rebuild that follows is this loop's job.
            // Doing it from the WebRTC thread would race the rebuild below.
            if (display_request_ignored.exchange(false)) {
                append_capture_log(
                    "display resolution: request ignored, values out of range");
            }
            const std::uint32_t requested_width = requested_display_width.exchange(0);
            const std::uint32_t requested_height = requested_display_height.exchange(0);
            if (requested_width != 0 && requested_height != 0) {
                const std::string requested = std::to_string(requested_width) + "x" +
                                              std::to_string(requested_height);
                if (g_vdd_intent.known && !g_vdd_intent.device_name.empty()) {
                    const bool accepted = remoe::set_display_geometry(
                        g_vdd_intent.device_name, requested_width, requested_height, 0);
                    if (accepted) {
                        // ★ Keep the recorded intent in step with what was just
                        // asked for. enforce_output_size() compares the system's
                        // mode against g_vdd_intent on every poll and would
                        // otherwise read the client's new size as drift and
                        // change it straight back - the choice would last one
                        // poll and look like the feature does nothing.
                        g_vdd_intent.width = requested_width;
                        g_vdd_intent.height = requested_height;
                        append_capture_log("display resolution: client asked for " +
                                           requested +
                                           " on the virtual display, Windows accepted");
                    } else {
                        append_capture_log("display resolution: client asked for " +
                                           requested +
                                           " on the virtual display, Windows REJECTED it");
                    }
                } else {
                    // ★ The physical screen is deliberately not touched: its
                    // size is the system's to choose, and the stream follows it
                    // (see refresh_geometry). Saying so in the log is what keeps
                    // "not supported here" distinguishable from "ignored".
                    append_capture_log(
                        "display resolution: client asked for " + requested +
                        " but no virtual display is serving; the physical screen is "
                        "left to Windows");
                }
                // Report at once so the panel shows the outcome rather than
                // waiting out the throttle. Clearing the signature forces the
                // send even when nothing else about the list changed.
                next_display_modes_push = Clock::time_point{};
                last_display_modes_signature.clear();
            }

            // ---- report which resolutions the client may ask for --------------
            if (display_modes_supported && now >= next_display_modes_push) {
                next_display_modes_push = now + std::chrono::seconds(2);
                const bool virtual_serving =
                    g_vdd_intent.known && !g_vdd_intent.device_name.empty();
                const auto display_flags = remoe::paired::display_modes_flags(
                    virtual_serving, physical_display_present(),
                    options.manage_vdd && remoe::VirtualDisplayManager::can_manage() &&
                        remoe::VirtualDisplayManager::installed());
                const bool adjustable = (display_flags & remoe::protocol::kDisplayModesAdjustable) != 0;
                std::vector<std::pair<std::uint32_t, std::uint32_t>> modes;
                if (adjustable) {
                    modes = remoe::enumerate_device_modes(g_vdd_intent.device_name);
                }
                const std::uint32_t reported_width = capture->width();
                const std::uint32_t reported_height = capture->height();
                // Use the advertised bits in the signature: hot-plug changes must reach the picker,
                // but an unclaimed virtual display must not be offered as adjustable.
                std::string signature = std::to_string(display_flags) + "|" +
                                        std::to_string(reported_width) + "x" +
                                        std::to_string(reported_height);
                for (const auto& mode : modes) {
                    signature += ";" + std::to_string(mode.first) + "x" +
                                 std::to_string(mode.second);
                }
                if (signature != last_display_modes_signature) {
                    remoe::protocol::DisplayModesHeader header;
                    // Fixed display and unmanaged sessions still report cursor, clipboard and
                    // other independent capabilities. Screen selection uses its own target list.
                    header.flags = display_flags;
                    header.current_width = reported_width;
                    header.current_height = reported_height;
                    header.count = static_cast<std::uint32_t>(modes.size());
                    std::vector<std::uint8_t> message(
                        sizeof(header) + modes.size() * 2 * sizeof(std::uint32_t));
                    std::memcpy(message.data(), &header, sizeof(header));
                    std::size_t offset = sizeof(header);
                    for (const auto& mode : modes) {
                        const std::uint32_t pair[2] = {mode.first, mode.second};
                        std::memcpy(message.data() + offset, pair, sizeof(pair));
                        offset += sizeof(pair);
                    }
                    if (control_channel->send_binary(std::span<const std::uint8_t>(
                            message.data(), message.size()))) {
                        last_display_modes_signature = signature;
                        append_capture_log(
                            "display modes: reported " + std::to_string(modes.size()) +
                            " mode(s), adjustable=" +
                            (adjustable ? "yes" : "no") + ", current " +
                            std::to_string(reported_width) + "x" +
                            std::to_string(reported_height));
                    } else {
                        append_capture_log("display modes: could not send the report");
                    }
                }
            }

            // ---- report the screens a client may switch to --------------------
            //
            // Gated on the same capability bit as the mode report: one flag says
            // "this client understands the display-related messages", and adding
            // a second bit for every new list would make the flag list grow
            // without buying anything.
            if (display_modes_supported && now >= next_display_targets_push) {
                next_display_targets_push = now + std::chrono::seconds(2);
                std::vector<std::uint8_t> payload;
                std::uint32_t count = 0;
                std::string signature;
                for (const auto& output : remoe::enumerate_display_outputs()) {
                    // Only screens a person could actually look at: an output
                    // with no monitor device is a dead panel or an unstarted
                    // software adapter, and switching to it would show nothing.
                    if (!output.attached || !output.has_monitor) continue;
                    if (output.device_name.empty()) continue;
                    const std::wstring instance =
                        remoe::display_target_identity(output.device_name);
                    if (instance.empty()) continue;
                    const std::string instance_utf8 = wide_to_utf8(instance);
                    const std::string description_utf8 =
                        wide_to_utf8(remoe::display_description(output.device_name));
                    remoe::protocol::DisplayTargetEntry entry;
                    entry.instance_id_size =
                        static_cast<std::uint32_t>(instance_utf8.size());
                    entry.description_size =
                        static_cast<std::uint32_t>(description_utf8.size());
                    entry.width = output.width;
                    entry.height = output.height;
                    entry.flags = output.flat_index == capture_output_index
                                      ? remoe::protocol::kDisplayTargetCurrent
                                      : 0u;
                    const auto* entry_bytes =
                        reinterpret_cast<const std::uint8_t*>(&entry);
                    payload.insert(payload.end(), entry_bytes,
                                   entry_bytes + sizeof(entry));
                    payload.insert(payload.end(), instance_utf8.begin(),
                                   instance_utf8.end());
                    payload.insert(payload.end(), description_utf8.begin(),
                                   description_utf8.end());
                    signature += "|" + instance_utf8 + ":" +
                                 std::to_string(output.width) + "x" +
                                 std::to_string(output.height) +
                                 (entry.flags != 0 ? "*" : "");
                    ++count;
                }
                if (signature != last_display_targets_signature) {
                    remoe::protocol::DisplayTargetsHeader header;
                    header.count = count;
                    std::vector<std::uint8_t> message(sizeof(header) + payload.size());
                    std::memcpy(message.data(), &header, sizeof(header));
                    if (!payload.empty()) {
                        std::memcpy(message.data() + sizeof(header), payload.data(),
                                    payload.size());
                    }
                    if (control_channel->send_binary(std::span<const std::uint8_t>(
                            message.data(), message.size()))) {
                        last_display_targets_signature = signature;
                        append_capture_log("display targets: reported " +
                                           std::to_string(count) + " screen(s), current=" +
                                           std::to_string(capture_output_index));
                    } else {
                        append_capture_log(
                            "display targets: could not send the report");
                    }
                }
            }

            if (now >= next_adaptive_update) {
                next_adaptive_update = now + std::chrono::milliseconds(250);
                if (auto controller = current_adaptive_controller()) {
                    const auto pacing = control_channel->video_pacing_statistics();
                    const auto transport_stats = control_channel->statistics();
                    remoe::AdaptiveStreamController::LocalFeedback local;
                    local.queue_delay_ms = pacing.queue_delay_ms;
                    local.scheduler_lateness_ms = pacing.scheduler_lateness_ms;
                    local.dropped_batches = pacing.dropped_batches;
                    controller->observe_local(local);
                    if (transport_stats.round_trip_time) {
                        remoe::AdaptiveStreamController::NetworkFeedback rtt;
                        rtt.round_trip_time = transport_stats.round_trip_time;
                        controller->observe_network(rtt);
                    }
                    if (auto decision = controller->take_decision()) {
#if !defined(REMOE_CPU_CAPTURE_HOST)
                        resolution_budget = decision->media_bitrate_bps;
#endif
                        // Keep the advertised encoder rate truthful on drivers without live CBR.
                        // Slow acquisition before encoding; never drop a reference frame here.
                        if (can_reconfigure_bitrate && decision->media_bitrate_bps != working_bitrate_bps) {
                            try {
                                can_reconfigure_bitrate = encoder->reconfigure_bitrate(decision->media_bitrate_bps);
#if !defined(REMOE_CPU_CAPTURE_HOST)
                                if (hdr_encoder && can_reconfigure_bitrate) {
                                    try {
                                        if (!hdr_encoder->reconfigure_bitrate(decision->media_bitrate_bps))
                                            restore_sdr("HDR bitrate reconfiguration unsupported");
                                    } catch (const std::exception&) {
                                        restore_sdr("HDR bitrate reconfiguration failed");
                                    }
                                }
#endif
                            } catch (const std::exception& error) {
                                can_reconfigure_bitrate = false;
                                if (encoder_session_failed(error) && !encoder_failed("CBR reset", error)) throw;
                            }
                            if (can_reconfigure_bitrate) {
                                working_bitrate_bps = decision->media_bitrate_bps;
                            } else {
                                if (!weak_network) {
                                    std::lock_guard lock(adaptive_controller_mutex);
                                    adaptive_controller.reset();
                                    std::cerr << "Adaptive bitrate disabled: encoder rejected runtime CBR\n";
                                } else {
                                    std::cerr << "Encoder rejected runtime CBR; throttling capture instead\n";
                                }
#if !defined(REMOE_CPU_CAPTURE_HOST)
                                if (resolution_ladder && !repair_video) resolution_ladder->disable();
#endif
                            }
                        }
                        if (!can_reconfigure_bitrate && !weak_network) continue;
                        const auto capture_fps = can_reconfigure_bitrate ? decision->capture_fps :
                            controller->fallback_fps(*decision, working_bitrate_bps);
                        frame_interval = std::chrono::microseconds(1'000'000 / capture_fps);
                        if (can_reconfigure_bitrate) pacing_bitrate_bps = decision->pacing_bitrate_bps;
                        const auto interval = can_reconfigure_bitrate ? decision->pacing_interval :
                            std::chrono::milliseconds(2);
                        if (!control_channel->update_video_pacing(pacing_bitrate_bps, interval)) {
                            std::cerr << "Adaptive bitrate failed to update RTP pacing\n";
                            session_running = false;
                            break;
                        }
                        if (decision->force_key_frame) key_frame_requested = true;
                        std::cout << "Adaptive media rate: "
                                  << working_bitrate_bps / 1'000'000.0 << " Mbps; capture "
                                  << capture_fps << " fps; pacer "
                                  << pacing_bitrate_bps / 1'000'000.0 << " Mbps / "
                                  << interval.count() << " ms (" << decision->reason << ")\n";
                        if (stream_status_enabled &&
                            !send_stream_status(*control_channel, working_bitrate_bps, pacing_bitrate_bps)) {
                            session_running = false;
                            break;
                        }
                        if (encoder_recovery.pending()) continue;
                    }
                }
            }
            if (now > next_frame) next_frame = now;
            std::this_thread::sleep_until(next_frame);
            next_frame += frame_interval;

            const DWORD current_clipboard_sequence = GetClipboardSequenceNumber();
            const DWORD previous_clipboard_sequence =
                clipboard_sequence.exchange(current_clipboard_sequence);
            const bool clipboard_changed = first_clipboard_poll ||
                current_clipboard_sequence != previous_clipboard_sequence;
            if (clipboard_changed) {
                first_clipboard_poll = false;
                // ★ 历史记录与会话有无客户端订阅**无关**：只要 host 在跑，复制过的文本就
                //   应该留下来，供之后连上的客户端查看。发送当前文本仍然只听 clipboard_enabled。
                if (auto text = remoe::read_clipboard_text(); text) {
                    bool recorded = false;
                    {
                        std::lock_guard lock(clipboard_history_mutex);
                        recorded = clipboard_history.record(*text, clipboard_now_ms());
                        if (recorded) clipboard_history_dirty = true;
                    }
                    if (clipboard_enabled && !send_clipboard_text(
                            *control_channel, *text, outbound_clipboard_sequence++)) {
                        session_running = false;
                        break;
                    }
                }
            }
            // ★ 0.8.15: 把历史列表发给订阅了它的客户端。
            //
            // 只在客户端声明了 kClientClipboardHistory 时才发 —— 旧客户端不认识 CLPH，收到会
            // 走 StreamHeader 兜底、被判定为非法控制消息（那不是"忽略"，是掉线）。
            //
            // ★ 快照在锁内复制、发送在锁外：慢的控制通道绝不能拖住剪贴板记录线程。
            const bool history_requested_now = clipboard_history_requested.load();
            if (history_requested_now && !clipboard_history_was_requested) {
                // Rising edge: the client has just opened the panel and has no list in hand.
                last_clipboard_history_signature = ~0ull;
            }
            clipboard_history_was_requested = history_requested_now;
            if (history_requested_now) {
                remoe::ClipboardHistory snapshot;
                std::uint64_t signature = 0;
                {
                    std::lock_guard lock(clipboard_history_mutex);
                    snapshot = clipboard_history;
                    const auto& front = snapshot.entries();
                    signature = static_cast<std::uint64_t>(front.size());
                    if (!front.empty()) {
                        signature ^= front.front().timestamp_ms * 1099511628211ull;
                        signature ^= static_cast<std::uint64_t>(front.front().text.size()) << 32;
                    }
                }
                if (signature != last_clipboard_history_signature) {
                    last_clipboard_history_signature = signature;
                    try {
                        const auto message = remoe::make_clipboard_history_message(
                            snapshot, outbound_clipboard_sequence++);
                        if (!control_channel->send_binary(message)) {
                            session_running = false;
                            break;
                        }
                    } catch (const std::length_error&) {
                        // The history object enforces the same limits, so this is a backstop.
                        append_capture_log("[clipboard] history message exceeded protocol limits");
                    }
                }
            }
            // 落盘节流：会话内可能连续复制，逐次写盘没有意义。2 秒一次足够，且只写有变化的。
            if (clipboard_history_dirty) {
                const auto history_now = Clock::now();
                if (history_now - last_clipboard_history_save >= std::chrono::seconds(2)) {
                    last_clipboard_history_save = history_now;
                    std::lock_guard lock(clipboard_history_mutex);
                    if (remoe::save_clipboard_history(clipboard_history_file, clipboard_history)) {
                        clipboard_history_dirty = false;
                    }
                }
            }

            if (cursor_state_enabled) {
                const bool refresh_requested =
                    cursor_state_refresh_requested.exchange(false);
                auto cursor_state = query_cursor_state(
                    capture->left(), capture->top(), capture->width(), capture->height());
                const bool changed = cursor_state &&
                    (refresh_requested || !last_cursor_state ||
                     cursor_state->flags != last_cursor_state->flags ||
                     cursor_state->x != last_cursor_state->x ||
                     cursor_state->y != last_cursor_state->y);
                if (changed) {
                    cursor_state->sequence = outbound_cursor_sequence++;
                    if (!send_cursor_state(*control_channel, *cursor_state)) {
                        session_running = false;
                        break;
                    }
                    last_cursor_state = *cursor_state;
                }
            }

            const auto pacing_state = control_channel->video_pacing_statistics();
            // Fixed-quality frames have no bitrate bound and may individually
            // exceed the nominal pacer queue. Finish the current complete frame
            // before capturing the newest desktop state. No key frame is needed:
            // frames skipped before encoding create no RTP or decoder gap.
            const bool pacing_backlogged =
                (!low_latency_video &&
                 settings.rate_control == remoe::protocol::VideoRateControl::FixedQuality &&
                 pacing_state.queued_packets != 0) ||
                (!low_latency_video && pacing_state.queue_delay_ms >= 100.0) ||
                (low_latency_video &&
                 control_channel->video_buffered_amount() > low_latency_buffer_limit);
            if (pacing_backlogged) {
                // Skipping capture while the link is behind is correct: it stops the pacer being fed
                // faster than it can drain, which is what keeps latency from growing without bound.
                //
                // Skipping *forever* is not. On a link whose backlog never clears — which is what the
                // round-14 host log showed, the rate stepping 20 -> 7.7 Mbps while still reporting a
                // sustained pacing delay — the loop never takes another frame, so the picture freezes
                // for the rest of the session while the rest of the host keeps running. From the phone
                // that looks like a dead stream that still accepts input, and a reconnect cannot start
                // one either. That report is why this bound exists.
                //
                // After kMaxStarvedCapture the frame is taken anyway. No key frame is requested: the
                // skipped frames were never encoded, so the reference chain is intact and the decoder
                // has no gap to heal.
                if (starved_since == Clock::time_point{}) starved_since = Clock::now();
                if (Clock::now() - starved_since < kMaxStarvedCapture) continue;
                starved_since = Clock::now();
            } else {
                starved_since = Clock::time_point{};
            }
            // ---- capture recovery -------------------------------------------------
            //
            // A display switch, a monitor being disabled, or a resolution change
            // used to kill the whole process. Both capture back ends throw on a
            // transient failure:
            //
            //   * GdiCapture::acquire() throws when BitBlt fails (gdi_capture.cpp)
            //   * DesktopCapture::acquire() throws on DuplicateOutput /
            //     AcquireNextFrame / a video-processor rescale failure
            //     (desktop_capture.cpp). Turning off the 10-bit monitor produced
            //     "IDXGIOutput1::DuplicateOutput after desktop switch failed,
            //     HRESULT=0x80004005", and switching from 3440x1440 to 1920x1080
            //     produced "CreateVideoProcessorInputView(capture scaler) failed,
            //     HRESULT=0x80070057".
            //
            // The session loop only ever tested the boolean return value, so the
            // exception escaped all the way to run()'s caller, printed
            // "Error: ..." and returned 1. The client saw a dropped session and
            // could not reconnect into a host that had exited.
            //
            // The fix is deliberately narrow: catch the failure, rebuild the
            // capture in place, back off, and keep the session alive. The client
            // simply keeps its last frame; the input worker does not need a
            // video frame to deliver an event to the current desktop.
            //
            // This guard now covers BOTH back ends, not just the CPU (GDI) host.
            // The DD host needs it just as much: the desktop-switch and
            // rescale-after-resolution-change failures above are DD-only paths.
            //
            // Same rule as the pacer skip above: the wait must be bounded. An
            // unbounded retry after the display is gone for good would be
            // indistinguishable from a freeze anyway, but bounding it keeps the
            // log readable and caps how long a rebuild may stall the loop.
            //
            // A resolution change IS absorbed here: when the rebuilt capture
            // comes back with a different geometry (the display was switched,
            // or Windows fell back to another panel) the encoder is rebuilt at
            // the new size, the client is sent an updated StreamHeader and a
            // key frame is requested. Before this existed the old output was
            // retried forever, which froze the picture at the previous size and
            // aspect ratio - the client kept a stale frame scaled for the panel
            // that had just been turned off.
            //
            // ---- rebuild_capture ------------------------------------------
            //
            // Rebuilds `capture` in place and moves the encoder + StreamHeader
            // onto whatever geometry the capture now reports. Returns false when
            // the rebuild or the StreamHeader send failed (the caller decides
            // whether that ends the session).
            //
            // Extracted from the failure path below because a geometry change is
            // NOT always accompanied by a failure. The GDI capture in particular
            // re-resolves its target every frame (see gdi_capture.cpp), so when
            // the monitor it was pointed at disappears it silently starts
            // capturing a *different, smaller* monitor and BitBlt keeps
            // succeeding. Nothing throws, nothing returns false - the picture
            // just keeps showing the wrong panel's geometry. Only an explicit
            // geometry comparison catches that, so both paths call this.
            //
            // `rebuilt` is the freshly constructed capture to install; the caller
            // has already applied the per-back-end binding it needs (cursor
            // compositing for GDI, use_device for DD) because those differ.
            const auto install_capture = [&](std::unique_ptr<CaptureType>& rebuilt) -> bool {
#if !defined(REMOE_CPU_CAPTURE_HOST)
                restore_sdr("display replaced");
#endif

                // ★ Compare the incoming geometry against what the *encoder* is
                // sized for (encoded_source_*), not against the outgoing capture.
                //
                // The two are not the same thing. A GdiCapture re-resolves its
                // target against the live monitor list on every acquire() (see
                // gdi_capture.cpp), so the object held in `capture` already
                // reports the NEW geometry by the time the geometry watch reacts
                // - it changed underneath. Comparing rebuilt (new) against that
                // (also new) reported "no change", took the cheap branch below,
                // and skipped the encoder resize and the StreamHeader resend.
                // The result was a host encoding 1920x1080 frames through a
                // 3440x1440 encoder: the picture stayed at the old size, the
                // area outside the new panel froze, and the mouse (which reads
                // the live capture geometry) mapped onto the wrong place.
                //
                // encoded_source_* is only ever written here and on resize, so it
                // is the one field that reliably describes the encoder's state.
                const bool geometry_changed = remoe::paired_resolution::needs_geometry_rebuild(
                    paired_desktop_geometry, {encoded_source_width, encoded_source_height},
                    {rebuilt->width(), rebuilt->height()},
                    rebuilt->left() != encoded_source_left || rebuilt->top() != encoded_source_top);
                if (!geometry_changed) {
                    capture = std::move(rebuilt);
                    input_bounds.store(current_bounds());
                    // Re-sync the watch against the capture that is now
                    // installed, so it does not re-trigger on the next frame.
                    encoded_source_width = capture->width();
                    encoded_source_height = capture->height();
                    encoded_source_left = capture->left();
                    encoded_source_top = capture->top();
                    // Ask for a key frame: capture was interrupted, so the
                    // decoder is one gap behind and a fresh IDR is the cheapest
                    // way to resynchronise the picture. (Skipped frames normally
                    // need no key frame because they were never encoded - a
                    // *failed* capture is different, the client has been frozen
                    // meanwhile.)
                    key_frame_requested = true;
                    // ★ The CURRENT target, not options.output: after a client
                    // switch they differ, and a log that names the wrong screen
                    // is worse than no log - it is how a wrong capture target
                    // would stay unnoticed.
#if !defined(REMOE_CPU_CAPTURE_HOST)
                    next_hdr_round(); // same size does not mean the same display
#endif
                    append_capture_log("capture rebuilt: output=" +
                                       std::to_string(capture_output_index) + " size=" +
                                       std::to_string(capture->width()) + "x" +
                                       std::to_string(capture->height()));
                    return true;
                }

                // ---- hot resize ---------------------------------------------
                //
                // The display switch changed the capture geometry (for example
                // the 3440x1440 panel was turned off and Windows fell back to a
                // 1920x1080 one). Three things were pinned to the old size and
                // all of them have to move together, or the client keeps showing
                // a stale, wrongly-scaled picture:
                //
                //   1. the encoder (its texture and SPS are fixed at
                //      construction),
                //   2. the StreamHeader, which told the client the dimensions to
                //      expect,
                //   3. the texture the DD capture renders into.
                //
                // Publish updated input bounds when the new capture is installed.
                //
                // Order matters: capture is left in place until the new encoder
                // exists, so a failure below leaves the session exactly as it was
                // rather than half-switched.
                remoe::paired_resolution::Size resized_encoding{
                    scaled_dimension(rebuilt->width(), encode_scale_percent),
                    scaled_dimension(rebuilt->height(), encode_scale_percent)};
#if !defined(REMOE_CPU_CAPTURE_HOST)
                auto resized_ladder = resolution_ladder;
                if (resized_ladder) {
                    resized_ladder->rebase(resized_encoding);
                    resized_encoding = resized_ladder->current_size();
                }
#endif
                const auto [new_width, new_height] = resized_encoding;
                append_capture_log(
                    "capture rebuild changed geometry: was " +
                    std::to_string(capture->width()) + "x" +
                    std::to_string(capture->height()) + "@" +
                    std::to_string(capture->left()) + "," +
                    std::to_string(capture->top()) + ", now " +
                    std::to_string(rebuilt->width()) + "x" +
                    std::to_string(rebuilt->height()) + "@" +
                    std::to_string(rebuilt->left()) + "," +
                    std::to_string(rebuilt->top()) +
                    "; resizing the encoder to " +
                    std::to_string(new_width) + "x" +
                    std::to_string(new_height));
#if defined(REMOE_X264_HOST)
                auto resized = remoe::create_x264_h264_encoder(
                    new_width, new_height, settings.fps, working_bitrate_bps);
#elif defined(REMOE_GDI_AV1_HOST)
                auto resized = remoe::create_cpu_video_encoder(*chosen_codec,
                    new_width, new_height, settings.fps, working_bitrate_bps,
                    settings.rate_control, settings.quality);
#else
                // The replacement capture is already bound to the encoder's
                // device, but a *new* encoder brings a new device, so re-bind the
                // DD capture to it.
                auto resized = remoe::create_video_encoder(*chosen_codec,
                    rebuilt->device(), new_width, new_height,
                    settings.fps, working_bitrate_bps,
                    settings.rate_control, settings.quality);
                rebuilt->use_device(resized->device());
#endif
                capture = std::move(rebuilt);
                input_bounds.store(current_bounds());
                encoder = std::move(resized);
                encoded_width = new_width;
                encoded_height = new_height;
#if !defined(REMOE_CPU_CAPTURE_HOST)
                resolution_ladder = resized_ladder;
#endif
                encoded_source_width = capture->width();
                encoded_source_height = capture->height();
                encoded_source_left = capture->left();
                encoded_source_top = capture->top();

                // The actual desktop changed. Paired clients size the viewport
                // and touch geometry from this header, and the decoder from video.
                // Keep reporting encoder dimensions to legacy clients as before.
                remoe::protocol::StreamHeader updated;
                updated.codec = chosen_wire;  // a resize never changes the codec
#if defined(REMOE_X264_HOST)
                updated.codec_profile = encoder->profile_level_id();
#endif
                const auto updated_header_size = remoe::paired_resolution::stream_header_size(
                    paired_desktop_geometry, {encoded_source_width, encoded_source_height},
                    {encoded_width, encoded_height});
                updated.width = updated_header_size.width;
                updated.height = updated_header_size.height;
                updated.fps_num = settings.fps;
                updated.bitrate_bps = settings.bitrate_bps;
                updated.rate_control = settings.rate_control;
                updated.quality = settings.quality;
                if (!control_channel->send_binary(std::span<const std::uint8_t>(
                        reinterpret_cast<const std::uint8_t*>(&updated),
                        sizeof(updated)))) {
                    // The client is gone; end the session rather than keep
                    // encoding into a dead channel.
                    append_capture_log(
                        "capture resize: could not send the updated StreamHeader");
                    return false;
                }
                key_frame_requested = true;
#if !defined(REMOE_CPU_CAPTURE_HOST)
                next_hdr_round(); // after the new StreamHeader, before its first packet
#endif
                append_capture_log(
                    "capture resized: encoder now " +
                    std::to_string(encoded_width) + "x" +
                    std::to_string(encoded_height) +
                    ", StreamHeader resent");
                return true;
            };

            // ---- client-requested screen switch ------------------------------
            //
            // ★ Runs here, on the session loop, and never in the callback that
            // received it: switching screens means releasing the old duplication
            // and constructing a new capture, which is exactly the work this
            // loop owns (and the reason the callback only stores the request).
            if (display_switch_rejected.exchange(false)) {
                append_capture_log(
                    "display switch: request ignored, malformed or stale");
            }
            std::string requested_instance;
            {
                std::lock_guard lock(input_mutex);
                requested_instance.swap(pending_display_instance);
            }
            if (!requested_instance.empty()) {
                // The instance id is ASCII; the capture APIs want wide text.
                const std::wstring instance(requested_instance.begin(),
                                            requested_instance.end());
                // ★ Identity -> index, resolved NOW. The client's id is the only
                // thing it stores; the index is looked up fresh so a topology
                // change since the picker was drawn cannot aim this at the wrong
                // screen.
                const std::wstring target_name =
                    remoe::display_device_name_for_target(instance);
                // ★★ Hold the output list in a NAMED local before taking a
                // pointer into it. Taking `&output` from a range-for over a
                // temporary vector leaves `target` dangling the instant the loop
                // ends, and every field read through it afterwards is whatever
                // the freed memory happens to hold. Measured 2026-09-27: with the
                // temporary, the screen name printed empty and the index compare
                // answered "already capturing" for every single request - i.e.
                // the feature looked dead while reporting success-ish lines.
                const auto outputs = remoe::enumerate_display_outputs();
                const remoe::DisplayOutput* target = nullptr;
                if (!target_name.empty()) {
                    for (const auto& output : outputs) {
                        if (output.device_name == target_name) {
                            target = &output;
                            break;
                        }
                    }
                }
                if (target == nullptr) {
                    append_capture_log(
                        "display switch: the requested screen is no longer present");
                } else if (target->flat_index == capture_output_index) {
                    append_capture_log("display switch: already capturing " +
                                       narrow_for_log(target->device_name));
                } else {
                    const std::uint32_t new_index = target->flat_index;
                    const std::wstring new_name = target->device_name;
                    // ★ Let go of the old duplication first - DXGI allows one per
                    // output, so a replacement built while this object still
                    // holds one fails in its constructor every single time.
                    if (capture) capture->release_output();
                    try {
                        auto rebuilt = std::make_unique<CaptureType>(new_index);
                        rebuilt->set_cursor_compositing_enabled(
                            capture->cursor_compositing_enabled());
#if !defined(REMOE_CPU_CAPTURE_HOST)
                        rebuilt->use_device(encoder->device());
#endif
                        capture_output_index = new_index;
                        // install_capture() rebuilds the encoder and re-announces
                        // the geometry only when the size actually changed; a
                        // switch between two same-sized screens just swaps the
                        // capture, which is exactly right.
                        if (!install_capture(rebuilt)) {
                            session_running = false;
                            break;
                        }

                        append_capture_log("display switch: now capturing " +
                                           narrow_for_log(new_name) + " (output=" +
                                           std::to_string(new_index) + ")");
                    } catch (const std::exception& error) {
                        // Leave everything as it is: the old capture already had
                        // its duplication released, so the normal failure path
                        // rebuilds against the previous index on a later frame.
                        append_capture_log(std::string("display switch failed: ") +
                                           error.what());
                    }
                }
            }


            bool capture_ready = false;
            // ★ Set by acquire() when the duplication is alive but the desktop
            // has not changed within the timeout. See the no_frame branch below.
            bool no_frame = false;
            // Capture follows independently. InputDesktopThread owns all input
            // dispatch, key state and release across desktop changes.
            if (secure_desktop.follow_input_desktop()) {
#if !defined(REMOE_CPU_CAPTURE_HOST)
                restore_sdr("desktop changed");
#endif
                const std::string& note = secure_desktop.take_note();
                if (!note.empty()) append_capture_log(note);
                // A desktop switch invalidates any duplication held on the old one.
                // Dropping it makes the next acquire() rebuild against Winlogon
                // immediately instead of waiting out a retry cycle.
                if (capture) capture->release_output();
                key_frame_requested = true;
            }

            input_bounds.store(current_bounds());
#if !defined(REMOE_CPU_CAPTURE_HOST)
            // Only resize the AV1 encoder, never the desktop. Do this at a normal
            // capture opportunity, after pacing, input and any explicit display switch.
            if (resolution_ladder && (client_requested_resize || control_channel->has_video_repair()) &&
                capture_failures == 0 &&
                Clock::now() >= capture_rebuild_hold_until &&
                capture->width() == encoded_source_width &&
                capture->height() == encoded_source_height &&
                capture->left() == encoded_source_left && capture->top() == encoded_source_top) {
                if (const auto size = resolution_ladder->poll(resolution_budget, Clock::now())) {
                    bool released_capture = false;
                    try {
                        auto candidate = remoe::create_video_encoder(*chosen_codec,
                            capture->device(), size->width, size->height, settings.fps,
                            working_bitrate_bps, settings.rate_control, settings.quality);
                        if (candidate->device() != capture->device()) {
                            // oneVPL can supply a new device. Stage its duplication on a
                            // separate capture so a failed binding cannot poison the old
                            // capture's device. The old duplication is exclusive and is
                            // recreated lazily on the original device if staging fails.
                            capture->release_output();
                            released_capture = true;

                            auto rebound = std::make_unique<CaptureType>(capture_output_index);

                            if (rebound->width() != encoded_source_width ||
                                rebound->height() != encoded_source_height ||
                                rebound->left() != encoded_source_left ||
                                rebound->top() != encoded_source_top) {
                                throw std::runtime_error("desktop geometry changed during AV1 resize");
                            }
                            rebound->set_cursor_compositing_enabled(capture->cursor_compositing_enabled());
                            rebound->use_device(candidate->device());
                            capture = std::move(rebound);
                        }
                        restore_sdr("coded size changed");
                        next_hdr_round();
                        encoder = std::move(candidate);
                        encoded_width = size->width;
                        encoded_height = size->height;
                        resolution_ladder->applied();
                        key_frame_requested = true;
                        append_capture_log("adaptive AV1 encoded size: " +
                            std::to_string(encoded_width) + "x" + std::to_string(encoded_height));
                    } catch (const std::exception& error) {
                        resolution_ladder->disable();
                        if (released_capture) key_frame_requested = true;
                        append_capture_log(std::string("adaptive AV1 resize disabled: ") + error.what());
                    }
                }
            }
#endif
            // The RTP pacer sends any old in-flight batch before later packets.
            // Wait for its queue to empty before submitting the recovery key
            // frame, so the pacer cannot silently drop it on queue overflow.
            // Skip only capture: control/display work above still runs. The
            // WebCodecs path keeps its frame IDs and existing send/drop checks.
#if !defined(REMOE_CPU_CAPTURE_HOST)
            // DXGI factories can become stale while SDR duplication still works. Follow
            // the selected display by name, never an old index that may now mean another screen.
            if (hdr_switch && Clock::now() >= check_output_at) {
                check_output_at = Clock::now() + std::chrono::seconds(1);
                if (!capture->topology_current()) {
                    try {
                        for (const auto& output : remoe::enumerate_display_outputs()) {
                            if (!output.attached || !output.has_monitor ||
                                output.device_name != capture->device_name()) continue;
                            restore_sdr("refresh display topology");
                            capture->release_output();
                            auto fresh = std::make_unique<CaptureType>(output.flat_index);
                            if (fresh->device_name() != output.device_name || !fresh->topology_current()) break;
                            fresh->set_cursor_compositing_enabled(capture->cursor_compositing_enabled());
                            fresh->use_device(encoder->device());
                            if (!install_capture(fresh)) { session_running = false; break; }
                            capture_output_index = output.flat_index;
                            break;
                        }
                    } catch (const std::exception&) {
                        append_capture_log("[hdr] display refresh deferred");
                    }
                    if (!session_running) break;
                } else if (!hdr_pending && capture->hdr10_output() != offered_on_hdr_output) {
                    restore_sdr("monitor HDR mode changed");
                    if (next_hdr_round()) offer_hdr();
                }
            }
            remoe::DesktopCapture::Fault fault{};
            select_video_path();
            auto* const frame_encoder = hdr_encoder ? hdr_encoder.get() : encoder.get();
#endif
            if (encoder_recovery.needs_key_frame() && !low_latency_video &&
                control_channel->video_pacing_statistics().queued_packets != 0) continue;
            try {
#if defined(REMOE_CPU_CAPTURE_HOST)
                capture_ready = capture->acquire(std::chrono::milliseconds(100), no_frame);
#else
                capture_ready = capture->acquire(frame_encoder->input_texture(), encoded_width,
                                                 encoded_height, std::chrono::milliseconds(100),
                                                 no_frame);
                fault = capture->last_fault();
                if (capture_ready && capture->take_recovered()) key_frame_requested = true;
#endif
                if (no_frame) {
                    // ★★★ A still screen is NOT a broken capture.
                    //
                    // AcquireNextFrame only wakes up when the desktop changes, so
                    // on an idle screen it times out. The loop used to read that as
                    // a failure, back off exponentially and try to rebuild the
                    // capture - which turned every quiet moment into a stall, and
                    // left the DD host lagging behind the GDI one on the first
                    // scroll after a pause. Measured 2026-09-27, same minute, same
                    // arguments, same output index, only the capture back end
                    // differing:
                    //
                    //   DD   26 s of run: 11 "capture rebuild failed (0x80070057)"
                    //        and 10 "capture recovered", one round about every 2 s
                    //   GDI  the whole run: exactly one line, its startup banner
                    //
                    // There is no image to encode and nothing to send, so the loop
                    // just comes back for the next frame.
                    //
                    // ★★★ But it is NOT proof of health either, so the starvation
                    // clock must not be touched here. This line was wrong in 0.7.13
                    // and it cost the virtual display: with the panel switched off
                    // but its cable still in, the output stays attached and
                    // AcquireNextFrame simply times out forever, so refreshing the
                    // clock on every timeout meant capture_starved was never true
                    // and the virtual display was never started - the exact
                    // regression the user hit in 0.7.14.
                    //
                    // The two questions are different ones and need different
                    // answers:
                    //   "is the capture broken?"      -> no, a timeout is normal
                    //   "is the display usable?"      -> unknown; only a real frame
                    //                                    proves it
                    // A powered-off panel and an idle desktop are genuinely
                    // indistinguishable from the capture API - Windows keeps
                    // composing the same desktop image in both cases - so the
                    // deliberate choice is to favour the virtual display: a desktop
                    // that is one screen too wide is usable, a frozen picture is
                    // not.
#if !defined(REMOE_CPU_CAPTURE_HOST)
                    // input_texture() already imported an encode surface, even on a DD timeout.
                    frame_encoder->discard_input();
#endif
                    continue;
                }
                if (capture_ready) {
                    // ★ Only a short unbroken run counts as "the capture works".
                    // See the note on consecutive_good_frames: a switched-off
                    // panel yields an isolated good frame every couple of
                    // seconds, and treating each one as proof of health is what
                    // kept the virtual display down while the picture was
                    // frozen.
                    if (capture_failures != 0 && !capture_recovery_logged) {
                        capture_recovery_logged = true;
                        append_capture_log("capture recovered after " +
                                           std::to_string(capture_failures) +
                                           " failure(s)");
                    }
                    // Only clear the counter outside the hold-off window. A
                    // single good frame in the middle of a settling topology
                    // used to reset it, which defeated the every-Nth-failure
                    // throttle and produced the rebuild storm.
                    //
                    // ★ Deliberately *not* clearing inside the window also means
                    // capture_failures stays non-zero across many good frames,
                    // so the recovery line above must be guarded by its own flag
                    // - otherwise it repeats once per frame (observed as 250+
                    // "capture recovered" lines in six seconds, which looks like
                    // a fault in its own right).
                    if (Clock::now() >= capture_rebuild_hold_until) {
                        capture_failures = 0;
                        capture_recovery_logged = false;
                    }
                }
            } catch (const std::exception& error) {
                // Throttled: a display that is gone for good fails on every
                // retry, and an unthrottled log would grow without bound. The
                // first failure and then every kCaptureFailureLogEveryNth one
                // carry the message; the count of them is logged below.
                if (capture_failures == 0 ||
                    (capture_failures + 1) % kCaptureFailureLogEveryN == 0) {
                    append_capture_log(std::string("capture failed: ") + error.what());
                }
                capture_ready = false;
            }

            if (!capture_ready) {
#if !defined(REMOE_CPU_CAPTURE_HOST)
                // A lost device invalidates both duplication and the encoder texture.
                if (hdr_encoder) {
                    if (fault.stage) append_capture_log(std::string("[hdr] ") + fault.stage +
                        " hr=" + std::to_string(fault.status));
                    retry_hdr("HDR capture failed");
                    continue;
                }
                if (FAILED(capture->device()->GetDeviceRemovedReason())) {
                    const std::runtime_error removed("D3D11 device removed during capture");
                    if (!encoder_failed("capture device", removed)) throw removed;
                    continue;
                }
#endif
#if !defined(REMOE_CPU_CAPTURE_HOST)
                // Release the encoder's input texture back to its pool. The DD
                // encoder owns the texture the capture renders into; leaving it
                // checked out across a failed frame would starve the pool.
                // (The CPU encoder used by the GDI host has no such pool and no
                // discard_input(); it is not a VideoEncoder subclass.)
                encoder->discard_input();
                const auto failure_time = Clock::now();
                const bool same_output = capture->width() == encoded_source_width &&
                    capture->height() == encoded_source_height && capture->left() == encoded_source_left &&
                    capture->top() == encoded_source_top;
                const bool quick = fast_retry.try_next_frame(failure_time, same_output,
                    capture_failures != 0 || failure_time < capture_rebuild_hold_until,
                    fault.stage != nullptr);
                if (fault.stage && (capture_failures == 0 ||
                    (capture_failures + 1) % kCaptureFailureLogEveryN == 0)) {
                    append_capture_log(std::string("capture fault: ") + fault.stage +
                        " hr=" + std::to_string(fault.status) + (quick ? " retry=next-frame" : " retry=full"));
                }
                if (quick) continue;  // next iteration still obeys frame_interval and pacing
#endif
                ++capture_failures;
                // Exponential backoff, capped at kMaxCaptureBackoff. The loop
                // keeps pacing itself so control-channel traffic (including the
                // key-frame request that follows a successful rebuild) keeps
                // being serviced while the display is unavailable.
                const auto backoff = (std::min)(
                    kCaptureBackoffBase * (1u << (std::min)(capture_failures - 1u, 5u)),
                    kMaxCaptureBackoff);
                std::this_thread::sleep_for(backoff);
                if (Clock::now() >= capture_rebuild_hold_until &&
                    (capture_failures == 1 || capture_failures % kCaptureRebuildEveryN == 0)) {
                    // Rebuild in place. `capture` is a std::unique_ptr in both
                    // back ends and the captures are not movable, so the only
                    // way to reinitialise one is to build a fresh object and
                    // swap it in. install_capture() moves the encoder and the
                    // StreamHeader onto the new geometry when it differs.
                    try {
                        // ★★ Release the old duplication FIRST. DXGI allows one
                        // duplication per output, so a replacement built while
                        // this object still holds one fails in its constructor
                        // with 0x80070057 - every single time. Measured
                        // 2026-09-27: 394 rebuild attempts, 2 successes, and both
                        // successes coincided with a geometry change, i.e. the one
                        // case where DXGI had already invalidated the old
                        // duplication itself. Without this line the recovery path
                        // could not do its job.
                        capture->release_output();
                        // ★ 0.8.11: 重建之前先确认下标还有效 —— "display output index is
                        //   out of range" 就是在这里发生的，而它以前会永远重试同一个数字。
                        ensure_capture_target();
                        auto rebuilt = std::make_unique<CaptureType>(capture_output_index);
                        // Bind the capture to the encoder's device before either
                        // path uses it. The DD capture renders into the encoder's
                        // texture and oneVPL's internal device differs from the
                        // one DesktopCapture created, so re-bind.
                        // ★ 0.8.12: 两个后端都保留光标设置（DD 现在也有这个开关了）；
                        //   没有它，一次重建就会把客户端的选择悄悄退回构造函数默认值。
                        rebuilt->set_cursor_compositing_enabled(
                            capture->cursor_compositing_enabled());
#if !defined(REMOE_CPU_CAPTURE_HOST)
                        rebuilt->use_device(encoder->device());
#endif
                        if (!install_capture(rebuilt)) {
                            session_running = false;
                            break;
                        }
                        capture_rebuild_hold_until = Clock::now() + kCaptureRebuildHoldoff;
                    } catch (const std::exception& error) {
                        append_capture_log(std::string("capture rebuild failed: ") +
                                           error.what());
                        // Also hold off after a failed rebuild: the display is
                        // mid-change and hammering it only produces the storm.
                        capture_rebuild_hold_until = Clock::now() + kCaptureRebuildHoldoff;
                    }
                }
                if (capture_failures >= kCaptureFailureLogEveryN &&
                    capture_failures % kCaptureFailureLogEveryN == 0) {
                    append_capture_log("capture still failing: " +
                                       std::to_string(capture_failures) +
                                       " consecutive failures, backing off " +
                                       std::to_string(backoff.count()) + "ms");
                }
                continue;
            }

            // ---- geometry watch ------------------------------------------
            //
            // A capture can silently start reporting a different geometry
            // WITHOUT ever failing. The GDI capture re-resolves its target
            // against the live monitor list on every acquire() (see
            // gdi_capture.cpp), so when the monitor it was pointed at is turned
            // off it simply starts capturing whichever monitor now sits at that
            // index - a smaller one - and BitBlt keeps succeeding. The DD
            // capture can do the same when its output is resized in place.
            //
            // Left unchecked that is exactly the "wrong resolution, wrong
            // aspect ratio, and the area outside the old panel is frozen"
            // report: the encoder is still sized for the old panel while the
            // frames now arrive smaller, and the client keeps its stale frame
            // for the region that no longer exists.
            //
            // So compare the geometry every frame, independently of the failure
            // path above. Rebuilding a capture is only cheap enough to do when
            // something actually changed, hence the comparison first.
            if (Clock::now() >= capture_rebuild_hold_until &&
                (capture->width() != encoded_source_width ||
                 capture->height() != encoded_source_height ||
                 capture->left() != encoded_source_left ||
                 capture->top() != encoded_source_top)) {
                try {
                    // ★★★ 0.7.28 - release the duplication FIRST, or this can never
                    // succeed. DXGI allows one duplication per output, and the
                    // replacement is constructed here - its constructor calls
                    // DuplicateOutput - while the capture being replaced still holds
                    // the only one. The result is measured, 2026-09-27: after the
                    // virtual display came up, this path failed with 0x80070057
                    // (E_INVALIDARG) EVERY time, about once every 1.5 seconds, for
                    // 80 seconds straight, and only recovered when something else
                    // invalidated the old duplication - the user changing the mode
                    // by hand in Windows Settings. To him that looked like "the
                    // picture is stuck until I fix it myself".
                    //
                    // 0.7.13 added exactly this release to the FAILURE rebuild path;
                    // the geometry-watch path never got it. Same rule as before:
                    // a rebuild of an exclusive resource has to let go of the old
                    // one before it can take a new one (see the notes on
                    // release_output()).
                    if (capture) capture->release_output();
                    // ★ 0.8.11: 同一个回落判据（见 ensure_capture_target）。
                    ensure_capture_target();
                    auto rebuilt = std::make_unique<CaptureType>(capture_output_index);
                    // ★ 0.8.12: 同上 —— 光标设置对两个后端都有效。
                    rebuilt->set_cursor_compositing_enabled(
                        capture->cursor_compositing_enabled());
#if !defined(REMOE_CPU_CAPTURE_HOST)
                    rebuilt->use_device(encoder->device());
#endif
                    if (!install_capture(rebuilt)) {
                        session_running = false;
                        break;
                    }
                    capture_failures = 0;
                    capture_recovery_logged = false;
                    capture_rebuild_hold_until = Clock::now() + kCaptureRebuildHoldoff;
                    if (paired_desktop_geometry) {
                        // A paired geometry transition may have replaced the encoder.
                        // Take a fresh capture before encoding its new texture.
#if !defined(REMOE_CPU_CAPTURE_HOST)
                        encoder->discard_input();
#endif
                        continue;
                    }
                } catch (const std::exception& error) {
                    // The target may be mid-transition; retry on a later frame.
                    // Do not touch encoded_source_* so the comparison stays true
                    // and the next frame tries again.
                    append_capture_log(std::string("capture geometry watch rebuild failed: ") +
                                       error.what());
                    capture_rebuild_hold_until = Clock::now() + kCaptureRebuildHoldoff;
                }
            }

            // Timestamp the completed capture, before encoding and RTP pacing,
            // so WebRTC's captureTime-based telemetry covers the entire media
            // pipeline instead of starting after the encoder has finished.
            const auto timestamp = std::chrono::duration_cast<std::chrono::microseconds>(
                Clock::now() - epoch).count();

            const bool force_key_frame =
                first_input || key_frame_requested.exchange(false) || encoder_recovery.needs_key_frame();
            first_input = false;
            // ★ Measured only while the client is displaying it (InputType::SetTelemetry). Reading
            //   the clock twice is cheap, but "the client does not want this number" is the cleanest
            //   possible reason not to produce it, and honouring it costs one load.
            const bool measure_encode_time =
                (telemetry_flags.load() & remoe::protocol::kTelemetryEncodeTime) != 0;
            const auto encode_started = measure_encode_time ? Clock::now() : Clock::time_point{};
            std::vector<remoe::EncodedVideoFrame> packets;
            try {
#if defined(REMOE_CPU_CAPTURE_HOST)
                packets = encoder->encode(
                    std::span<const std::uint8_t>(
                        capture->pixels(),
                        static_cast<std::size_t>(capture->buffer_stride()) * capture->height()),
                    capture->width(), capture->height(), capture->stride(), force_key_frame);
#else
                packets = frame_encoder->encode(force_key_frame);
#endif
            } catch (const std::exception& error) {
#if !defined(REMOE_CPU_CAPTURE_HOST)
                if (hdr_encoder) {
                    retry_hdr("HDR encode failed");
                    continue;
                }
#endif
                if (!encoder_session_failed(error) || !encoder_failed("frame submission", error)) throw;
                continue;
            }
            if (measure_encode_time) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                    Clock::now() - encode_started).count();
                if (elapsed > 0) {
                    encode_time_accumulator_us += static_cast<std::uint64_t>(elapsed);
                    ++encode_time_samples;
                }
            } else {
                // Not subscribed: drop any partial window, so subscribing later starts from a clean
                // slate instead of reporting a stale average for its first second.
                encode_time_accumulator_us = 0;
                encode_time_samples = 0;
            }
            bool failed = false;
            for (const auto& packet : packets) {
                if (!encoder_recovery.can_send(packet.key_frame)) continue;
#if !defined(REMOE_CPU_CAPTURE_HOST)
                if (hdr_encoder) {
                    const auto flags = remoe::paired_wire::kFrameHdr10 |
                        (hdr_encoder->codec() == remoe::VideoCodec::H265 ? remoe::paired_wire::kFrameHdrHevc : 0u);
                    const auto sequence = hdr_switch
                        ? remoe::paired_wire::hdr_sequence(hdr_round, static_cast<std::uint32_t>(hdr_frame))
                        : hdr_frame;
                    if ((hdr_switch && hdr_frame > 0xffffffffull) ||
                        (!hdr_frame && !packet.key_frame) || packet.data.size() > 8u * 1024u * 1024u ||
                        send_webcodecs_packet(*control_channel, packet, sequence,
                            static_cast<std::uint64_t>(timestamp), low_latency_buffer_limit, flags)
                            != VideoSendResult::Sent) {
                        retry_hdr("HDR frame skipped or send failed");
                        break; // never forward a queued HDR packet to RTP
                    }
                    ++hdr_frame;
                    continue;
                }
#endif
                const auto result = low_latency_video
                    ? send_webcodecs_packet(*control_channel, packet, frame_number++,
                          static_cast<std::uint64_t>(timestamp), low_latency_buffer_limit)
                    : send_packet(*control_channel, packet,
                          static_cast<std::uint64_t>(timestamp));
                if (result == VideoSendResult::Dropped) {
                    key_frame_requested = true;
                } else if (result == VideoSendResult::Failed) {
                    failed = true;
                    break;
                } else if (encoder_recovery.sent(packet.key_frame)) {
                    append_capture_log("encoder recovered: sent replacement key frame in existing session");
                }
#if !defined(REMOE_CPU_CAPTURE_HOST)
                if (hdr_pending && result == VideoSendResult::Sent) offer_hdr();
#endif
            }
            if (failed) {
                session_running = false;
                break;
            }
            // Telemetry: at most once a second, and only while the client is displaying it.
            if (stream_status_enabled && measure_encode_time &&
                (last_telemetry_time == Clock::time_point{} ||
                 Clock::now() - last_telemetry_time >= std::chrono::seconds(1))) {
                last_telemetry_time = Clock::now();
                const std::uint32_t average_us = encode_time_samples > 0
                    ? static_cast<std::uint32_t>(encode_time_accumulator_us / encode_time_samples)
                    : 0;
                encode_time_accumulator_us = 0;
                encode_time_samples = 0;
                // ★ A failed telemetry send is NOT fatal, unlike the StreamHeader path above: this is
                //   a convenience readout, and ending the session over it would turn "the number
                //   stopped updating" into "the session died".
                send_stream_status(*control_channel,
                    settings.rate_control == remoe::protocol::VideoRateControl::Cbr
                        ? working_bitrate_bps : 0,
                    pacing_bitrate_bps,
                    average_us);
            }
        }
        } catch (const std::exception& error) {
            // End this session, keep the host alive for the next client. The
            // capture log records what happened so a recurring failure is
            // visible without the user having to catch the console output.
            append_capture_log(std::string("session aborted by unhandled exception: ") +
                               error.what());
            std::cerr << "Session ended by an unhandled error: " << error.what()
                      << "\nHost remains available\n";
            session_running = false;
        } catch (...) {
            append_capture_log("session aborted by an unknown unhandled exception");
            std::cerr << "Session ended by an unknown error\nHost remains available\n";
            session_running = false;
        }
        session_running = false;
        native_files.stop();
#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
        if (audio_worker.joinable()) {
            audio_worker.request_stop();
            audio_worker.join();
        }
#endif
        // ★ 0.8.8: 会话结束，空闲看门狗重新接管 —— 这是"host 挂着但没人连"的那半边，
        //   也正是用户报告里虚拟屏收不走的那个状态。
        session_connected = false;
        control_channel->close();
        {
            std::lock_guard lock(adaptive_controller_mutex);
            adaptive_controller.reset();
        }
        // The session input worker releases held keys when its scope ends.
        try {
            if (encoder) encoder->drain();
        } catch (const std::exception& error) {
            append_capture_log(std::string("Discarding failed encoder drain after disconnect: ") +
                               error.what());
        }
        std::cout << "Client disconnected\n";
    }

    // ★ 0.8.8: 让看门狗线程收工再返回。它的退出条件是 g_running，这里显式置一次，
    //   免得"run() 已返回、线程还在跑"时它去碰已经析构的局部对象（options 就是其中之一）。
    //   而且必须 join：joinable 的 std::thread 在析构时会直接 std::terminate。
    g_running = false;
    if (vdd_watchdog.joinable()) vdd_watchdog.join();
    if (clipboard_history_watchdog.joinable()) clipboard_history_watchdog.join();
    // Flush a pending history write on the way out. Failure is not worth stopping the process for:
    // the next run simply starts from the last successfully saved state.
    if (clipboard_history_dirty) {
        std::lock_guard lock(clipboard_history_mutex);
        remoe::save_clipboard_history(clipboard_history_file, clipboard_history);
    }
    return 0;
}

int run_service_worker(const Options& options, const std::wstring& stop_event_name) {
    HANDLE stop_event = OpenEventW(SYNCHRONIZE, FALSE, stop_event_name.c_str());
    if (!stop_event) {
        throw std::runtime_error("OpenEventW(service stop) failed, Win32 error " +
                                 std::to_string(GetLastError()));
    }
    HANDLE finished_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!finished_event) {
        const DWORD error = GetLastError();
        CloseHandle(stop_event);
        throw std::runtime_error("CreateEventW(worker finished) failed, Win32 error " +
                                 std::to_string(error));
    }

    DWORD session_id = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session_id);
    std::cout << "Service worker running as LocalSystem in interactive session "
              << session_id << '\n';

    std::thread stop_watcher([stop_event, finished_event] {
        HANDLE events[] = {stop_event, finished_event};
        if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0) {
            g_running = false;
        }
    });

    // ★★★ Automatic tscon: hand an incoming RDP session back to the physical console.
    //
    // This is the one step of the RDP unlock worth automating. The chain that works (verified
    // 2026-10-25) is: locked PC -> client connects over RDP -> NLA accepts the Microsoft account and
    // lands on an unlocked desktop -> `tscon <session> /dest:console` moves it to the real monitor,
    // still unlocked. That last step used to be a script the user ran by hand inside the RDP session.
    //
    // It runs in THIS process (the session-1 worker) because deciding "is the PC locked" needs
    // OpenInputDesktop on the interactive window station, which session 0 cannot do.
    //
    // ★ It never starts an RDP connection of its own: Windows refuses to let an RDP client connect
    //   to the console session it runs in ("你正在运行一个控制台会话"), so the client owns that half.
    std::thread auto_tscon_thread(remoe::run_auto_tscon_loop, static_cast<void*>(stop_event));

    try {
        const int result = run(options);
        SetEvent(finished_event);
        stop_watcher.join();
        if (auto_tscon_thread.joinable()) auto_tscon_thread.join();
        CloseHandle(finished_event);
        CloseHandle(stop_event);
        return result;
    } catch (...) {
        SetEvent(finished_event);
        stop_watcher.join();
        if (auto_tscon_thread.joinable()) auto_tscon_thread.join();
        CloseHandle(finished_event);
        CloseHandle(stop_event);
        throw;
    }
}

} // namespace

// ★ An elevated relaunch starts a NEW process through ShellExecuteExW(runas),
// and that process does NOT inherit the launching script's stdout redirection.
// A host started as
//     run-host-gdi-manage-vdd.bat  ->  "remoe_host_gdi.exe ... > console.log"
// therefore ends up with its console output going to a fresh, visible console
// window - or nowhere at all - while remoe_host_console.log stays at zero bytes.
// That left --admin runs effectively undiagnosable: the capture log survived
// (the host writes it itself), but everything printed to std::cout/cout was
// lost, including the banner that says which build is running.
//
// So an elevated process that has no usable stdout re-opens it onto the same
// file the launcher would have used. Appending (not truncating) keeps the
// history of a previous run, and the file is the one an operator already knows
// to look at.
void ensure_elevated_console_log() {
    if (!is_process_elevated()) return;
    // If stdout already points at a file (a caller redirected it itself), leave
    // it alone - only the console case needs rescuing.
    const HANDLE stdout_handle = GetStdHandle(STD_OUTPUT_HANDLE);
    if (stdout_handle != nullptr && stdout_handle != INVALID_HANDLE_VALUE) {
        const DWORD type = GetFileType(stdout_handle);
        if (type == FILE_TYPE_DISK) return;
    }

    const wchar_t* log_path = L"remoe_host_console.log";
    const HANDLE file = CreateFileW(log_path, FILE_APPEND_DATA,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    SetStdHandle(STD_OUTPUT_HANDLE, file);
    SetStdHandle(STD_ERROR_HANDLE, file);
    // Rebind the C++ streams onto the handle we just published. SetStdHandle
    // alone does not help: stdout/stderr are already open FILE* objects that
    // keep writing to the old (console) handle, so the C streams have to be
    // reopened too. freopen_s rather than freopen so /W4 stays clean.
    FILE* rebind_out = nullptr;
    FILE* rebind_err = nullptr;
    freopen_s(&rebind_out, "remoe_host_console.log", "a", stdout);
    freopen_s(&rebind_err, "remoe_host_console.log", "a", stderr);
    // Line buffering: a host that is later killed should still have its output.
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    // ★ And mirror both console streams into capture.log, because this one is actually written:
    // the console log is not, for an elevated host. Any "why did that fail" message the
    // transport prints now survives.
    install_console_mirror();
}

#if defined(REMOE_HOST_PANEL)
int run_panel_host() {
    if (remoe::is_running_as_local_system()) return 1;
#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
    constexpr bool audio_support = true;
#else
    constexpr bool audio_support = false;
#endif
#if defined(REMOE_ENABLE_PAIRED_DIRECT)
    constexpr bool direct_support = true;
#else
    constexpr bool direct_support = false;
#endif
    auto selected = remoe::show_host_panel(audio_support, direct_support);
    if (!selected) return 0;
    if (!remoe::foreground_host_allowed()) {
        MessageBoxW(nullptr, L"已有主机服务正在运行，或无法确认其状态。未启动第二个主机，也未更改服务。",
                    L"remoe · 启动已取消", MB_OK | MB_ICONINFORMATION);
        return 1;
    }
    Options options;
    options.foreground_panel = true;
    options.physical_target = std::move(selected->physical_target);
    options.legacy_invite = selected->connection == remoe::PanelConnection::Invite;
    options.signaling_url = std::move(selected->signaling_url);
    options.enable_file_clipboard = selected->files;
#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
    options.enable_system_audio = selected->audio;
#else
    if (selected->audio) return 1;
#endif
    if (selected->connection == remoe::PanelConnection::Direct) {
#if defined(REMOE_ENABLE_PAIRED_DIRECT)
        if (!remoe::valid_direct_key(selected->key) || !remoe::valid_direct_ip(selected->bind_address) ||
            selected->port == 0 || !options.signaling_url.empty()) return 1;
        options.direct = std::move(*selected);
#else
        return 1;
#endif
    } else if (options.signaling_url.empty()) return 1;
    disable_console_quick_edit();
    SetConsoleTitleW(L"remoe · 本次运行（关闭窗口停止）");
    return run(options);
}
#endif

int main(int argc, char** argv) {
    // No arguments: the interactive Host, never a service worker or an updater.
    if (argc == 1) {
        if (remoe::is_running_as_local_system()) return 1;
        DWORD owner{};
        if (GetConsoleProcessList(&owner, 1) == 1 && owner == GetCurrentProcessId()) {
            if (HWND console = GetConsoleWindow()) ShowWindow(console, SW_HIDE);
        }
        try {
            const int child = relaunch_as_admin_if_requested(true);
            if (child >= 0) return child;
            return remoe::host_setup::show([](const remoe::host_setup::Preferences& p,
                                              const std::function<void()>& online) {
                if (!remoe::foreground_host_allowed()) return 1;
                Options options;
                options.signaling_url = remoe::host_setup::wire_address(p);
                options.manage_vdd = p.manage;
#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
                options.enable_system_audio = p.audio;
#endif
                options.on_online = online;
                return run(options);
            }, g_running);
        } catch (...) {
            MessageBoxW(nullptr, L"未打开主机设置。请确认 Windows 管理员授权。", L"remoe", MB_ICONINFORMATION);
            return 1;
        }
    }
#if defined(REMOE_HOST_PANEL)
    if (has_argument(argc, argv, "--settings")) {
        if (argc != 2 || std::string_view(argv[1]) != "--settings") return 1;
        try {
            return run_panel_host();
        } catch (const std::exception&) {
            MessageBoxW(nullptr, L"前台主机启动失败。请检查设备占用、连接参数和编码器。未修改服务。",
                        L"remoe", MB_OK | MB_ICONERROR);
            return 1;
        }
    }
#endif
    try {
        if (argc > 1 && (std::string_view(argv[1]) == remoe::user_file_clipboard::kMode ||
                         std::string_view(argv[1]) == remoe::user_file_clipboard::kPickerMode)) {
            if (argc != 4) return 2;
            const bool pick = std::string_view(argv[1]) == remoe::user_file_clipboard::kPickerMode;
            if (pick && remoe::is_running_as_local_system()) return 2;
            return remoe::user_file_clipboard::run_reader(argv[2], argv[3], pick);
        }
#if !defined(REMOE_ENABLE_SYSTEM_AUDIO)
        if (has_argument(argc, argv, "--enable-system-audio")) {
            std::cerr << "This host was built without system audio support\n";
            return 1;
        }
#endif
        for (int index = 1; index < argc; ++index) {
            if (std::string_view(argv[index]) == "--install-firewall-rule") {
                return install_firewall_rule();
            }
        }

        // Act as a launcher when --admin was asked for and we are not yet
        // elevated: hand off to an elevated copy of ourselves, then WAIT for it
        // and report its exit code. -1 means "no relaunch needed, carry on".
        const int launcher_exit_code = relaunch_as_admin_if_requested();
        if (launcher_exit_code >= 0) return launcher_exit_code;

        // ★ Service processes have no console. Calling the console helpers there is not just
        //   pointless: `ensure_elevated_console_log()` redirects stdout, and doing that in a
        //   process without a console is what turned `--install-service` into a 1053 ("service did
        //   not respond") - the broker died before StartServiceCtrlDispatcher. The same calls also
        //   fail-fast when stdout is a pipe, which is why `--help | more` crashed. Keep them to the
        //   interactive host only.
        const bool console_process =
            !has_argument(argc, argv, "--service") &&
            !has_argument(argc, argv, "--system-worker");
        if (console_process) {
            // Must happen before anything can print into the console.
            disable_console_quick_edit();
        // ★ Name this window, because with --admin there are two of them.
        //
        // The launcher .bat stays open in one console (it waits for this
        // process) while the elevated copy gets a console of its own. The
        // launcher's banner says "closing this window stops the host", and that
        // is simply untrue: closing the launcher's window kills the launcher,
        // this process keeps running, and the global singleton then refuses to
        // start a new host with "Another remoe host is already running" - with
        // no window left that looks like the host. A title that says what this
        // window is removes the guesswork. No console at all (--service) just
        // makes this a no-op.
            SetConsoleTitleW(L"remoe host - close THIS window to stop");
            // The elevated child of that relaunch lost the launcher's redirection;
            // give it one before anything prints.
            ensure_elevated_console_log();
        }

        const bool install_service = has_argument(argc, argv, "--install-service");
        const bool uninstall_service = has_argument(argc, argv, "--uninstall-service");
        const bool service_process = has_argument(argc, argv, "--service");
        const bool system_worker = has_argument(argc, argv, "--system-worker");
        const int internal_modes = static_cast<int>(install_service) +
            static_cast<int>(uninstall_service) + static_cast<int>(service_process) +
            static_cast<int>(system_worker);
        if (internal_modes > 1) {
            throw std::runtime_error("service management modes cannot be combined");
        }

        if (uninstall_service) return remoe::uninstall_host_service();
        if (install_service) {
            // ★ Durable breadcrumb: this path crashed with 0xC0000409 (fail-fast) before creating
            // any service, and a fail-fast bypasses the normal console output entirely. Writing the
            // step to a file is the only way to tell "crashed before staging" from "crashed while
            // touching the SCM".
            {
                std::error_code ignored;
                std::filesystem::create_directories("C:\\ProgramData\\remoe", ignored);
                std::ofstream log("C:\\ProgramData\\remoe\\install.log", std::ios::app);
                if (log) {
                    log << "install_service: entered, argv=";
                    for (int i = 1; i < argc; ++i) log << (i > 1 ? " " : "") << argv[i];
                    log << "\n";
                }
            }
            const Options options = parse_options(argc, argv);
            if (options.check_encoder || options.repair || options.legacy_invite ||
                options.list_displays) {
                throw std::runtime_error(
                    "--install-service cannot be combined with --check-encoder, --repair, "
                    "--list-displays, or --legacy-invite");
            }
            // --secure-probe is deliberately ALLOWED here: it is the only way to get
            // a SYSTEM process into the interactive session, which is the whole point
            // of the measurement. It is passed through to the worker below.
            return remoe::install_host_service(service_worker_arguments());
        }
        if (service_process) {
            if (!remoe::is_running_as_local_system()) {
                throw std::runtime_error("the internal --service mode must be started by Windows SCM");
            }
            return remoe::run_host_service(service_worker_arguments());
        }

        const Options options = parse_options(argc, argv);
        if (system_worker) {
            if (!remoe::is_running_as_local_system()) {
                throw std::runtime_error("the service worker is not running as LocalSystem");
            }
            const auto stop_event = service_stop_event_argument();
            if (!stop_event) {
                throw std::runtime_error("the service worker stop event is missing");
            }
            return run_service_worker(options, *stop_event);
        }
        return run(options);
    } catch (const std::exception& error) {
        std::cerr << "Error: " << error.what() << '\n';
        std::error_code ignored;
        std::filesystem::create_directories("C:\\ProgramData\\remoe", ignored);
        std::ofstream log("C:\\ProgramData\\remoe\\install.log", std::ios::app);
        if (log) log << "Error: " << error.what() << "\n";
    }
    return 1;
}

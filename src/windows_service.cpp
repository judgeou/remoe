#include "windows_service.h"
#include "service_session.h"

#include <Windows.h>
#include <shellapi.h>
#include <ShlObj.h>
#include <UserEnv.h>
#include <WtsApi32.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace remoe {
namespace {

#if defined(REMOE_X264_HOST)
constexpr wchar_t kServiceName[] = L"remoe-host-x264";
constexpr wchar_t kServiceDisplayName[] = L"remoe Host Service (x264)";
#else
constexpr wchar_t kServiceName[] = L"remoe-host";
constexpr wchar_t kServiceDisplayName[] = L"remoe Host Service";
#endif

class Win32Error : public std::runtime_error {
public:
    Win32Error(std::string operation, DWORD code)
        : std::runtime_error(std::move(operation) + " failed, Win32 error " +
                             std::to_string(code)), code_(code) {}

    [[nodiscard]] DWORD code() const noexcept { return code_; }

private:
    DWORD code_;
};

class UniqueHandle {
public:
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE value) : value_(value) {}
    ~UniqueHandle() { reset(); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& other) noexcept : value_(other.release()) {}
    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) reset(other.release());
        return *this;
    }

    [[nodiscard]] HANDLE get() const noexcept { return value_; }
    [[nodiscard]] explicit operator bool() const noexcept {
        return value_ && value_ != INVALID_HANDLE_VALUE;
    }
    HANDLE release() noexcept {
        HANDLE value = value_;
        value_ = nullptr;
        return value;
    }
    void reset(HANDLE value = nullptr) noexcept {
        if (*this) CloseHandle(value_);
        value_ = value;
    }

private:
    HANDLE value_ = nullptr;
};

class UniqueServiceHandle {
public:
    UniqueServiceHandle() = default;
    explicit UniqueServiceHandle(SC_HANDLE value) : value_(value) {}
    ~UniqueServiceHandle() { reset(); }
    UniqueServiceHandle(const UniqueServiceHandle&) = delete;
    UniqueServiceHandle& operator=(const UniqueServiceHandle&) = delete;
    UniqueServiceHandle(UniqueServiceHandle&& other) noexcept : value_(other.release()) {}
    UniqueServiceHandle& operator=(UniqueServiceHandle&& other) noexcept {
        if (this != &other) reset(other.release());
        return *this;
    }

    [[nodiscard]] SC_HANDLE get() const noexcept { return value_; }
    [[nodiscard]] explicit operator bool() const noexcept { return value_ != nullptr; }
    SC_HANDLE release() noexcept {
        SC_HANDLE value = value_;
        value_ = nullptr;
        return value;
    }
    void reset(SC_HANDLE value = nullptr) noexcept {
        if (value_) CloseServiceHandle(value_);
        value_ = value;
    }

private:
    SC_HANDLE value_ = nullptr;
};

[[noreturn]] void throw_last_error(const char* operation) {
    throw Win32Error(operation, GetLastError());
}

std::wstring current_executable_path() {
    std::vector<wchar_t> path(32768);
    const DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (size == 0 || size == path.size()) throw_last_error("GetModuleFileNameW");
    return std::wstring(path.data(), size);
}

std::filesystem::path service_install_directory() {
    PWSTR program_files = nullptr;
    const HRESULT result = SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &program_files);
    if (FAILED(result)) {
        throw std::runtime_error("SHGetKnownFolderPath(ProgramFiles) failed, HRESULT " +
                                 std::to_string(static_cast<unsigned long>(result)));
    }
    const std::filesystem::path path = std::filesystem::path(program_files) / L"remoe";
    CoTaskMemFree(program_files);
    return path;
}

std::filesystem::path stage_service_files() {
    const std::filesystem::path source_executable = current_executable_path();
    const std::filesystem::path source_directory = source_executable.parent_path();
    const std::filesystem::path install_directory = service_install_directory();
    std::filesystem::create_directories(install_directory);

    const std::filesystem::path installed_executable =
        install_directory / source_executable.filename();
    std::error_code equivalent_error;
    const bool executable_is_installed = std::filesystem::exists(installed_executable) &&
        std::filesystem::equivalent(source_executable, installed_executable, equivalent_error) &&
        !equivalent_error;
    if (!executable_is_installed) {
        std::filesystem::copy_file(source_executable, installed_executable,
                                   std::filesystem::copy_options::overwrite_existing);
    }

    // ★ datachannel.dll is OPTIONAL: the host links libdatachannel statically, so no DLL is
    // produced beside it. This check used to throw unconditionally, which made --install-service
    // fail on every build of this project (discovered 2026-10-23 while installing the probe
    // service: "datachannel.dll is missing beside the Host executable"). Copy it when a dynamic
    // build does produce one; otherwise stage only the executable.
    const std::filesystem::path source_datachannel = source_directory / L"datachannel.dll";
    if (!std::filesystem::exists(source_datachannel)) {
        return installed_executable;
    }
    const std::filesystem::path installed_datachannel = install_directory / L"datachannel.dll";
    equivalent_error.clear();
    const bool datachannel_is_installed = std::filesystem::exists(installed_datachannel) &&
        std::filesystem::equivalent(source_datachannel, installed_datachannel,
                                    equivalent_error) &&
        !equivalent_error;
    if (!datachannel_is_installed) {
        std::filesystem::copy_file(source_datachannel, installed_datachannel,
                                   std::filesystem::copy_options::overwrite_existing);
    }
    return installed_executable;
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

std::wstring make_command_line(std::wstring_view executable,
                               std::wstring_view internal_argument,
                               const std::vector<std::wstring>& arguments) {
    std::wstring command = quote_windows_argument(executable);
    if (!internal_argument.empty()) {
        command.push_back(L' ');
        command += internal_argument;
    }
    for (const auto& argument : arguments) {
        command.push_back(L' ');
        command += quote_windows_argument(argument);
    }
    return command;
}

SERVICE_STATUS_PROCESS query_service_status(SC_HANDLE service) {
    SERVICE_STATUS_PROCESS status{};
    DWORD bytes = 0;
    if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
                              reinterpret_cast<BYTE*>(&status), sizeof(status), &bytes)) {
        throw_last_error("QueryServiceStatusEx");
    }
    return status;
}

SERVICE_STATUS_PROCESS wait_for_service_state(SC_HANDLE service, DWORD target,
                                               std::chrono::seconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        auto status = query_service_status(service);
        if (status.dwCurrentState == target) return status;
        if (target == SERVICE_RUNNING && status.dwCurrentState == SERVICE_STOPPED) return status;
        if (std::chrono::steady_clock::now() >= deadline) {
            throw std::runtime_error("Timed out waiting for the remoe Host service");
        }
        Sleep(100);
    }
}

void stop_service_if_running(SC_HANDLE service) {
    auto status = query_service_status(service);
    if (status.dwCurrentState == SERVICE_STOPPED) return;

    SERVICE_STATUS ignored{};
    if (!ControlService(service, SERVICE_CONTROL_STOP, &ignored)) {
        const DWORD error = GetLastError();
        if (error != ERROR_SERVICE_NOT_ACTIVE) throw Win32Error("ControlService", error);
    }
    wait_for_service_state(service, SERVICE_STOPPED, std::chrono::seconds(20));
}

void enable_privilege(const wchar_t* name) {
    UniqueHandle token;
    HANDLE raw_token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY,
                          &raw_token)) {
        throw_last_error("OpenProcessToken");
    }
    token.reset(raw_token);

    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    if (!LookupPrivilegeValueW(nullptr, name, &privileges.Privileges[0].Luid)) {
        throw_last_error("LookupPrivilegeValueW");
    }
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    SetLastError(ERROR_SUCCESS);
    if (!AdjustTokenPrivileges(token.get(), FALSE, &privileges, sizeof(privileges), nullptr,
                               nullptr)) {
        throw_last_error("AdjustTokenPrivileges");
    }
    if (GetLastError() == ERROR_NOT_ALL_ASSIGNED) {
        throw Win32Error("AdjustTokenPrivileges", ERROR_NOT_ALL_ASSIGNED);
    }
}

// Session-management events have no user-visible console: the service runs in session 0 and
// its stdout goes nowhere. Route them through the debug output that DebugView and
// Sysinternals can read, and also mirror them into the host's capture log so a later
// investigation has them next to the capture/session lines.
//
// ★ Deliberately not throw-on-failure: a diagnostic line must never take the service down.
void output_debug_line(const std::string& text) {
    OutputDebugStringA(("[remoe-service] " + text + "\n").c_str());
}

std::optional<DWORD> active_interactive_session(bool has_worker) {
    PWTS_SESSION_INFOW sessions = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count)) {
        throw_last_error("WTSEnumerateSessionsW");
    }
    const auto selected = service_session::select_target(
        {sessions, count}, WTSGetActiveConsoleSessionId(), has_worker);
    WTSFreeMemory(sessions);
    return selected;
}

// ★★★ Can this session still host our worker?
//
// Distinct from active_interactive_session(): that one answers "where should a worker be
// started", this one answers "is the worker we already have still in the right place".
//
// The distinction exists because of the RDP unlock path (remoe-RDP远程解锁-实施方案.md).
// While an RDP client takes over the session - and again while `tscon <id> /dest:console`
// hands it back - the session passes through WTSDisconnected / WTSShadow / WTSActive in
// quick succession, and for a moment WTSEnumerateSessions can report NO WTSActive session
// at all. The old code read that moment as "the user went away", called stop_worker() and
// relaunched: measured 2026-10-25, every RDP in/out cycle restarted the session-1 worker
// (PID 22544 created 20:26:41, i.e. right after the RDP tests), which drops the WebRTC
// stream and forces a client reconnect.
//
// So a session that is merely *transiently* not Active must keep its worker. Only these
// states mean the worker is genuinely homeless:
//   - WTSActive      : normal, obviously keep
//   - WTSConnected   : logged on but console is showing something else; comes back by itself
//   - WTSDisconnected: RDP dropped / tscon in flight; the session (and its desktop) still
//                      exists and the worker keeps capturing and injecting correctly
//   - WTSShadow      : another session is being shadowed; harmless
// Everything else (WTSDown, WTSIdle, WTSListen, WTSReset, WTSInit) means there is no
// logged-on desktop to attach to.
bool session_can_host_worker(DWORD session_id) {
    PWTS_SESSION_INFOW sessions = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &count)) {
        // Cannot enumerate: assume the worker is fine rather than tearing down a healthy
        // session over a transient API failure.
        return true;
    }

    bool usable = false;
    for (DWORD index = 0; index < count; ++index) {
        const auto& session = sessions[index];
        if (session.SessionId != session_id) continue;
        switch (session.State) {
            case WTSActive:
            case WTSConnected:
            case WTSDisconnected:
            case WTSShadow:
                usable = true;
                break;
            default:
                usable = false;
                break;
        }
        break;
    }
    WTSFreeMemory(sessions);
    return usable;
}

struct WorkerProcess {
    UniqueHandle process;
    UniqueHandle stop_event;
    DWORD session_id = 0;
};

// How long a worker may stay in a session that is not WTSActive before the service gives up
// on it. RDP take-over / tscon hand-back completes in a couple of seconds; a real logoff
// never comes back.
//
// ★ The previous code had no grace at all, which is what turned the RDP unlock into a
//   "restart the whole host" event.
constexpr auto kSessionAbsentGrace = std::chrono::seconds(30);

std::uint64_t g_worker_sequence = 0;

WorkerProcess launch_worker(DWORD session_id,
                            const std::vector<std::wstring>& worker_arguments) {
    enable_privilege(L"SeTcbPrivilege");

    UniqueHandle process_token;
    HANDLE raw_process_token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY,
                          &raw_process_token)) {
        throw_last_error("OpenProcessToken");
    }
    process_token.reset(raw_process_token);

    UniqueHandle worker_token;
    HANDLE raw_worker_token = nullptr;
    if (!DuplicateTokenEx(process_token.get(), MAXIMUM_ALLOWED, nullptr,
                          SecurityImpersonation, TokenPrimary, &raw_worker_token)) {
        throw_last_error("DuplicateTokenEx");
    }
    worker_token.reset(raw_worker_token);
    if (!SetTokenInformation(worker_token.get(), TokenSessionId, &session_id,
                             sizeof(session_id))) {
        throw_last_error("SetTokenInformation(TokenSessionId)");
    }

    const std::wstring stop_event_name =
        L"Global\\remoe-host-worker-stop-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(++g_worker_sequence);
    UniqueHandle stop_event(CreateEventW(nullptr, TRUE, FALSE, stop_event_name.c_str()));
    if (!stop_event) throw_last_error("CreateEventW");

    std::vector<std::wstring> child_arguments = worker_arguments;
    child_arguments.emplace_back(L"--service-stop-event");
    child_arguments.push_back(stop_event_name);

    const std::wstring executable = current_executable_path();
    std::wstring command = make_command_line(executable, L"--system-worker", child_arguments);
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');

    void* environment = nullptr;
    if (!CreateEnvironmentBlock(&environment, worker_token.get(), FALSE)) {
        throw_last_error("CreateEnvironmentBlock");
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.lpDesktop = const_cast<wchar_t*>(L"winsta0\\default");
    PROCESS_INFORMATION process{};
    const std::wstring working_directory = std::filesystem::path(executable).parent_path().wstring();
    const BOOL created = CreateProcessAsUserW(
        worker_token.get(), executable.c_str(), mutable_command.data(), nullptr, nullptr, FALSE,
        CREATE_NEW_CONSOLE | CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT, environment,
        working_directory.c_str(), &startup, &process);
    const DWORD create_error = created ? ERROR_SUCCESS : GetLastError();
    DestroyEnvironmentBlock(environment);
    if (!created) throw Win32Error("CreateProcessAsUserW", create_error);

    CloseHandle(process.hThread);
    return {UniqueHandle(process.hProcess), std::move(stop_event), session_id};
}

void stop_worker(WorkerProcess& worker) {
    if (!worker.process) return;
    SetEvent(worker.stop_event.get());
    if (WaitForSingleObject(worker.process.get(), 5000) == WAIT_TIMEOUT) {
        TerminateProcess(worker.process.get(), ERROR_PROCESS_ABORTED);
        WaitForSingleObject(worker.process.get(), 2000);
    }
    worker.process.reset();
    worker.stop_event.reset();
    worker.session_id = 0;
}

SERVICE_STATUS_HANDLE g_service_status_handle = nullptr;
SERVICE_STATUS g_service_status{};
std::mutex g_service_status_mutex;
UniqueHandle g_service_stop_event;
UniqueHandle g_service_session_event;
std::vector<std::wstring> g_service_worker_arguments;

void report_service_status(DWORD state, DWORD error = ERROR_SUCCESS,
                           DWORD wait_hint = 0) noexcept {
    std::lock_guard lock(g_service_status_mutex);
    g_service_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_service_status.dwCurrentState = state;
    g_service_status.dwControlsAccepted = state == SERVICE_RUNNING
        ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE
        : 0;
    g_service_status.dwWin32ExitCode = error;
    g_service_status.dwServiceSpecificExitCode = 0;
    g_service_status.dwCheckPoint =
        state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING
            ? g_service_status.dwCheckPoint + 1
            : 0;
    g_service_status.dwWaitHint = wait_hint;
    if (g_service_status_handle) {
        SetServiceStatus(g_service_status_handle, &g_service_status);
    }
}

DWORD WINAPI service_control_handler(DWORD control, DWORD, void*, void*) {
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        report_service_status(SERVICE_STOP_PENDING, ERROR_SUCCESS, 7000);
        if (g_service_stop_event) SetEvent(g_service_stop_event.get());
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_SESSIONCHANGE) {
        if (g_service_session_event) SetEvent(g_service_session_event.get());
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_INTERROGATE) {
        std::lock_guard lock(g_service_status_mutex);
        if (g_service_status_handle) {
            SetServiceStatus(g_service_status_handle, &g_service_status);
        }
        return NO_ERROR;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

void WINAPI service_main(DWORD, wchar_t**) {
    DWORD exit_error = ERROR_SUCCESS;
    WorkerProcess worker;
    try {
        g_service_status_handle = RegisterServiceCtrlHandlerExW(
            kServiceName, service_control_handler, nullptr);
        if (!g_service_status_handle) throw_last_error("RegisterServiceCtrlHandlerExW");
        report_service_status(SERVICE_START_PENDING, ERROR_SUCCESS, 10000);

        g_service_stop_event.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!g_service_stop_event) throw_last_error("CreateEventW(stop)");
        // Use the same retryable path for startup, worker exits and WTS events.
        g_service_session_event.reset(CreateEventW(nullptr, FALSE, TRUE, nullptr));
        if (!g_service_session_event) throw_last_error("CreateEventW(session)");
        report_service_status(SERVICE_RUNNING);

        // ★★★ Session-absence grace timer.
        //
        // Set when the worker's session stops being Active-hostable; cleared the moment it
        // becomes hostable again. If it stays set past kSessionAbsentGrace, the worker is
        // stopped for good (real logoff). Without this, an RDP unlock restarted the whole
        // host: see the comment on session_can_host_worker.
        std::optional<std::chrono::steady_clock::time_point> session_absent_since;

        for (;;) {
            HANDLE waits[3] = {g_service_stop_event.get(), g_service_session_event.get(),
                               worker.process.get()};
            const DWORD count = worker.process ? 3u : 2u;
            const DWORD timeout_ms = service_session::wait_ms(
                static_cast<bool>(worker.process), session_absent_since.has_value());
            const DWORD result = WaitForMultipleObjects(count, waits, FALSE, timeout_ms);
            if (result == WAIT_OBJECT_0) break;

            if (result == WAIT_OBJECT_0 + 1 || result == WAIT_TIMEOUT) {
                std::optional<DWORD> session;
                try {
                    session = active_interactive_session(static_cast<bool>(worker.process));
                } catch (const Win32Error& error) {
                    output_debug_line(error.what());
                    continue;
                }
                if (worker.process) {
                    // ★ Only a genuinely different session restarts the worker. An absent
                    //   session id (RDP hand-over in flight) no longer counts as "gone" -
                    //   the worker keeps capturing and injecting through WTSDisconnected.
                    if (session && *session != worker.session_id) {
                        output_debug_line("session: moving worker from session " +
                                          std::to_string(worker.session_id) + " to " +
                                          std::to_string(*session));
                        stop_worker(worker);
                        session_absent_since.reset();
                    } else if (!session_can_host_worker(worker.session_id)) {
                        const auto now = std::chrono::steady_clock::now();
                        if (!session_absent_since) {
                            session_absent_since = now;
                        } else if (now - *session_absent_since >= kSessionAbsentGrace) {
                            output_debug_line("session: absent past grace period; stopping worker");
                            stop_worker(worker);
                            session_absent_since.reset();
                        }
                    } else {
                        if (session_absent_since) {
                            output_debug_line("session: worker's session " +
                                              std::to_string(worker.session_id) +
                                              " is hostable again; grace cancelled");
                            session_absent_since.reset();
                        }
                    }
                }
                if (!worker.process && session) {
                    try {
                        worker = launch_worker(*session, g_service_worker_arguments);
                        session_absent_since.reset();
                    } catch (const Win32Error& error) {
                        // The session may exist before its window station is ready.
                        output_debug_line(error.what());
                    }
                }
                continue;
            }

            if (worker.process && result == WAIT_OBJECT_0 + 2) {
                worker.process.reset();
                worker.stop_event.reset();
                worker.session_id = 0;
                session_absent_since.reset();
                if (WaitForSingleObject(g_service_stop_event.get(), 2000) == WAIT_OBJECT_0) break;
                SetEvent(g_service_session_event.get());
                continue;
            }
            throw Win32Error("WaitForMultipleObjects", GetLastError());
        }
        report_service_status(SERVICE_STOP_PENDING, ERROR_SUCCESS, 7000);
        stop_worker(worker);
    } catch (const Win32Error& error) {
        exit_error = error.code();
    } catch (...) {
        exit_error = ERROR_EXCEPTION_IN_SERVICE;
    }

    stop_worker(worker);
    g_service_session_event.reset();
    g_service_stop_event.reset();
    report_service_status(SERVICE_STOPPED, exit_error);
}

} // namespace

bool foreground_host_allowed() {
    UniqueServiceHandle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!manager) return false;
    UniqueServiceHandle service(OpenServiceW(manager.get(), kServiceName, SERVICE_QUERY_STATUS));
    if (!service) return GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST;
    return query_service_status(service.get()).dwCurrentState == SERVICE_STOPPED;
}

bool is_running_as_local_system() {
    BYTE sid_buffer[SECURITY_MAX_SID_SIZE]{};
    DWORD sid_size = sizeof(sid_buffer);
    if (!CreateWellKnownSid(WinLocalSystemSid, nullptr, sid_buffer, &sid_size)) {
        throw_last_error("CreateWellKnownSid");
    }
    BOOL is_member = FALSE;
    if (!CheckTokenMembership(nullptr, sid_buffer, &is_member)) {
        throw_last_error("CheckTokenMembership");
    }
    return is_member != FALSE;
}

int install_host_service(const std::vector<std::wstring>& worker_arguments) {
    // Durable step log: this path failed with 0xC0000409 before creating any service, and a
    // fail-fast bypasses both the console and the exception handler. Without these breadcrumbs
    // there is no way to tell which call killed the process.
    const auto step = [](const char* text) {
        std::error_code ignored;
        std::filesystem::create_directories("C:\\ProgramData\\remoe", ignored);
        std::ofstream log("C:\\ProgramData\\remoe\\install.log", std::ios::app);
        if (log) log << text << '\n';
    };
    step("install_host_service: begin");
    UniqueServiceHandle manager(OpenSCManagerW(
        nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE));
    if (!manager) throw_last_error("OpenSCManagerW");

    constexpr DWORD access = SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS |
                             SERVICE_START | SERVICE_STOP | DELETE;
    UniqueServiceHandle service(OpenServiceW(manager.get(), kServiceName, access));
    if (!service) {
        const DWORD error = GetLastError();
        if (error != ERROR_SERVICE_DOES_NOT_EXIST) {
            throw Win32Error("OpenServiceW", error);
        }
    } else {
        stop_service_if_running(service.get());
    }

    // Never point a LocalSystem service at a developer build directory. Files
    // staged under Program Files inherit an administrator-controlled ACL and
    // cannot be replaced by an unelevated process.
    step("install_host_service: staging files");
    const std::wstring installed_executable = stage_service_files().wstring();
    step("install_host_service: staged");
    const std::wstring binary_path =
        make_command_line(installed_executable, L"--service", worker_arguments);
    step("install_host_service: command line built");

    if (!service) {
        service.reset(CreateServiceW(
            manager.get(), kServiceName, kServiceDisplayName, access,
            SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
            binary_path.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr));
        if (!service) throw_last_error("CreateServiceW");
    } else {
        if (!ChangeServiceConfigW(
                service.get(), SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                SERVICE_ERROR_NORMAL, binary_path.c_str(), nullptr, nullptr, nullptr, nullptr,
                nullptr, kServiceDisplayName)) {
            throw_last_error("ChangeServiceConfigW");
        }
    }

    SERVICE_DESCRIPTIONW description{};
    description.lpDescription = const_cast<wchar_t*>(
        L"Runs the remoe Host as LocalSystem in the active interactive Windows session.");
    if (!ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_DESCRIPTION, &description)) {
        throw_last_error("ChangeServiceConfig2W(description)");
    }
    // Clear the previous delayed-start flag on upgrades as well as fresh installs.
    SERVICE_DELAYED_AUTO_START_INFO delayed{FALSE};
    if (!ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &delayed)) {
        throw_last_error("ChangeServiceConfig2W(delayed start)");
    }

    if (!StartServiceW(service.get(), 0, nullptr)) {
        const DWORD error = GetLastError();
        if (error != ERROR_SERVICE_ALREADY_RUNNING) throw Win32Error("StartServiceW", error);
    }
    const auto status = wait_for_service_state(
        service.get(), SERVICE_RUNNING, std::chrono::seconds(20));
    if (status.dwCurrentState != SERVICE_RUNNING) {
        throw Win32Error("Starting remoe Host service",
                         status.dwWin32ExitCode == ERROR_SUCCESS
                             ? ERROR_SERVICE_NOT_ACTIVE
                             : status.dwWin32ExitCode);
    }

    std::wcout << kServiceDisplayName
               << L" installed and started as LocalSystem (automatic delayed start).\n";
    return 0;
}

// Update only the worker arguments. Keep the existing image, service account,
// boot policy, dependencies and recovery actions; do not stage a second Host.
void apply_host_service_settings(const std::wstring& expected, bool was_running,
                                 const std::vector<std::wstring>& args) {
    UniqueServiceHandle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!manager) throw_last_error("OpenSCManagerW");
    UniqueServiceHandle service(OpenServiceW(manager.get(), kServiceName,
        SERVICE_QUERY_CONFIG | SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS | SERVICE_STOP | SERVICE_START));
    if (!service) throw_last_error("OpenServiceW");
    DWORD bytes{};
    QueryServiceConfigW(service.get(), nullptr, 0, &bytes);
    std::vector<BYTE> buffer(bytes);
    auto cfg = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer.data());
    if (!bytes || !QueryServiceConfigW(service.get(), cfg, bytes, &bytes)) throw_last_error("QueryServiceConfigW");
    if (expected != cfg->lpBinaryPathName || query_service_status(service.get()).dwCurrentState !=
        (was_running ? SERVICE_RUNNING : SERVICE_STOPPED)) throw std::runtime_error("Service changed");
    int count{}; auto argv = CommandLineToArgvW(expected.c_str(), &count);
    if (!argv) throw_last_error("CommandLineToArgvW");
    const std::wstring exe = count ? argv[0] : L"";
    LocalFree(argv);
    if (exe.empty() || !std::filesystem::path(exe).is_absolute()) throw std::runtime_error("Invalid Host path");
    const auto command = make_command_line(exe, L"--service", args);
    const auto configure = [&](const std::wstring& line) {
        return ChangeServiceConfigW(service.get(), SERVICE_NO_CHANGE, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE,
                                    line.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    };
    if (was_running) stop_service_if_running(service.get());
    bool changed = false;
    try {
        if (!configure(command)) throw_last_error("ChangeServiceConfigW");
        changed = true;
        if (!StartServiceW(service.get(), 0, nullptr)) throw_last_error("StartServiceW");
        if (wait_for_service_state(service.get(), SERVICE_RUNNING, std::chrono::seconds(20)).dwCurrentState
            != SERVICE_RUNNING) throw std::runtime_error("Service failed to start");
    } catch (...) {
        if (query_service_status(service.get()).dwCurrentState == SERVICE_STOPPED) {
            const bool restored = !changed || configure(expected);
            if (restored && was_running) StartServiceW(service.get(), 0, nullptr);
        }
        throw;
    }
}

int uninstall_host_service() {
    UniqueServiceHandle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!manager) throw_last_error("OpenSCManagerW");

    UniqueServiceHandle service(OpenServiceW(
        manager.get(), kServiceName, SERVICE_QUERY_STATUS | SERVICE_STOP | DELETE));
    if (!service) {
        const DWORD error = GetLastError();
        if (error == ERROR_SERVICE_DOES_NOT_EXIST) {
            std::wcout << kServiceDisplayName << L" is not installed.\n";
            return 0;
        }
        throw Win32Error("OpenServiceW", error);
    }

    stop_service_if_running(service.get());
    if (!DeleteService(service.get())) throw_last_error("DeleteService");
    std::wcout << kServiceDisplayName << L" stopped and removed.\n";
    return 0;
}

int run_host_service(const std::vector<std::wstring>& worker_arguments) {
    // Service processes have no console; record the entry so a 1053 can be told apart from
    // "the dispatcher never started" (e.g. when this is launched outside SCM).
    {
        std::error_code ignored;
        std::filesystem::create_directories("C:\\ProgramData\\remoe", ignored);
        std::ofstream log("C:\\ProgramData\\remoe\\install.log", std::ios::app);
        if (log) {
            log << "run_host_service: entered, args=";
            for (const auto& argument : worker_arguments) {
                log << ' ' << std::string(argument.begin(), argument.end());
            }
            log << ", system=" << (is_running_as_local_system() ? 1 : 0) << '\n';
        }
    }
    g_service_worker_arguments = worker_arguments;
    SERVICE_TABLE_ENTRYW dispatch_table[] = {
        {const_cast<wchar_t*>(kServiceName), service_main},
        {nullptr, nullptr},
    };
    if (!StartServiceCtrlDispatcherW(dispatch_table)) {
        const DWORD dispatch_error = GetLastError();
        {
            std::ofstream log("C:\\ProgramData\\remoe\\install.log", std::ios::app);
            if (log) log << "StartServiceCtrlDispatcherW failed, Win32 " << dispatch_error << '\n';
        }
        throw Win32Error("StartServiceCtrlDispatcherW", dispatch_error);
    }
    return 0;
}

} // namespace remoe

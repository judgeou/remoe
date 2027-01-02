#include "host_setup.h"
#include "host_setup_ids.h"
#include "host_identity.h"
#include "host_vdd_install.h"
#include "virtual_display.h"
#include "windows_service.h"

#include <windows.h>
#include <shellapi.h>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace remoe::host_setup {
namespace {
constexpr wchar_t key[] = L"SOFTWARE\\remoe\\HostSetup";
#if defined(REMOE_X264_HOST)
constexpr wchar_t service_name[] = L"remoe-host-x264";
constexpr wchar_t other_service[] = L"remoe-host";
#else
constexpr wchar_t service_name[] = L"remoe-host";
constexpr wchar_t other_service[] = L"remoe-host-x264";
#endif

struct Failure { std::wstring message; };
Preferences load() {
    wchar_t text[600]{}; DWORD size = sizeof(text);
    const auto rc = RegGetValueW(HKEY_LOCAL_MACHINE, key, L"Launch", RRF_RT_REG_SZ, nullptr, text, &size);
    if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) return {};
    if (rc == ERROR_SUCCESS) {
        if (auto parsed = decode(text)) return *parsed;
    }
    throw Failure{L"启动设置无法读取。为避免覆盖绑定，未启动。"};
}
void save(const Preferences& p) {
    const auto text = encode(p);
    if (RegSetKeyValueW(HKEY_LOCAL_MACHINE, key, L"Launch", REG_SZ, text.c_str(),
                        static_cast<DWORD>((text.size()+1)*sizeof(wchar_t))) != ERROR_SUCCESS)
        throw Failure{L"无法保存本机启动设置，请检查管理员权限。"};
}

struct CloseService { void operator()(SC_HANDLE h) const { if (h) CloseServiceHandle(h); } };
using Handle = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, CloseService>;
struct Service {
    bool installed = false, running = false;
    Preferences actual;
    std::wstring command;
    std::vector<std::wstring> arguments;
    bool same_as(const Service& other) const {
        return installed == other.installed && running == other.running && command == other.command;
    }
};
Service query(const wchar_t* name) {
    Handle manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!manager) throw Failure{L"无法读取 Windows 服务状态。"};
    Handle s(OpenServiceW(manager.get(), name, SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG));
    if (!s && GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST) return {};
    SERVICE_STATUS status{}; DWORD bytes{};
    if (!s || !QueryServiceStatus(s.get(), &status)) throw Failure{L"无法确定现有服务状态，请稍后重试。"};
    QueryServiceConfigW(s.get(), nullptr, 0, &bytes);
    std::vector<unsigned char> data(bytes);
    auto cfg = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(data.data());
    if (!bytes || !QueryServiceConfigW(s.get(), cfg, bytes, &bytes)) throw Failure{L"无法读取原服务设置。"};
    Service result{true, status.dwCurrentState == SERVICE_RUNNING, {L"", true, false, false}};
    result.command = cfg->lpBinaryPathName;
    if (status.dwCurrentState != SERVICE_RUNNING && status.dwCurrentState != SERVICE_STOPPED)
        throw Failure{L"服务正在切换状态，请稍后重新打开设置。"};
    int count{}; auto args = CommandLineToArgvW(cfg->lpBinaryPathName, &count);
    if (!args) throw Failure{L"无法识别原服务参数。"};
    if (count > 2 && std::wstring_view(args[1]) == L"--service")
        result.arguments.assign(args + 2, args + count);
    for (int i = 1; i < count; ++i) {
        const std::wstring_view arg = args[i];
        if (arg == L"--signal-url" && i + 1 < count) result.actual.signal = signal_url(args[++i]).value_or(L"");
        if (arg == L"--manage-vdd") result.actual.manage = true;
        if (arg == L"--no-manage-vdd") result.actual.manage = false;
        if (arg == L"--enable-system-audio") result.actual.audio = true;
    }
    LocalFree(args);
    return result;
}

bool another_host() {
    HANDLE existing = OpenMutexW(SYNCHRONIZE, FALSE, L"Global\\remoe_host_singleton");
    if (!existing) return GetLastError() != ERROR_FILE_NOT_FOUND;
    CloseHandle(existing); return true;
}

struct Progress {
    std::mutex mutex;
    std::wstring status, code;
    bool finished = false, installed = false, removed = false;
    void set(std::wstring text, std::wstring value = {}) {
        std::lock_guard lock(mutex);
        if (!finished) { status = std::move(text); code = std::move(value); }
    }
};

void start(const Preferences& p, bool install_driver, bool remove, const Service& expected, const Run& run,
           std::atomic_bool& running, const std::shared_ptr<Progress>& progress) {
    std::wstring result = L"已取消。";
    bool installed = false, removed = false;
    try {
        const auto service = query(service_name);
        if (!expected.same_as(service))
            throw Failure{L"服务状态或参数已改变，请重新打开设置。"};
        if (remove) {
            const auto prior = load();
            if (!service.installed || uninstall_host_service() != 0) throw Failure{L"撤销失败，请检查服务状态。"};
            removed = true;
            auto manual = service.actual; manual.service = false;
            // No saved launch preference means a pre-UI service, not a user opt-out.
            if (prior.signal.empty()) manual.audio = true;
            if (!manual.signal.empty()) save(manual);
            result = L"已撤销服务，保留配对和驱动。下次可手动启动。";
        } else {
            if (query(other_service).installed || (!service.running && another_host()))
                throw Failure{L"检测到其他主机或服务。请先关闭原主机，避免同时运行。"};
            const auto prior = service.installed ? service.actual : load();
            const auto args = service.installed ? updated_arguments(p, service.arguments) :
                std::optional{service_arguments(p)};
            if (!args) throw Failure{L"当前不是普通账号服务。为保留原配置，未修改服务。"};
            const auto identity = load_host_identity();
            if (!compatible(prior, p, identity.has_value()))
                throw Failure{L"这台电脑已绑定其他站点，未发送凭据。请使用原站点。"};
            if (identity && p.service && !std::filesystem::exists(machine_identity_path_for_log()))
                throw Failure{L"找到旧版用户绑定，尚未迁移为机器绑定。请先选择手动启动。"};
            const auto url = wire_address(p);
            // A network timeout should not lose choices the user has confirmed.
            if (!service.installed) save(p);
            if (!identity) {
                progress->set(L"正在向你的服务器申请配对码…");
                auto paired = pair_managed_webrtc_host(url, std::nullopt,
                    [progress](std::string code) {
                        if (!code.empty() && code.size() <= 32 && code.find_first_not_of(
                            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-") == code.npos)
                            progress->set(L"请在 10 分钟内打开网页，在「我的电脑 → 添加 Host」输入配对码。",
                                          std::wstring(code.begin(), code.end()));
                    }, [&running] { return !running.load(); });
                progress->set(L"配对完成，正在保存本机设置…");
                save_host_identity(paired);
            }
            if (!running.load()) throw Failure{L"已取消启动。"};
            if (install_driver && p.manage && !VirtualDisplayManager::installed()) {
                progress->set(L"正在下载并验证驱动。若 Windows 要求确认，请核对发布者。" );
                const auto message = install_signed_vdd();
                if (!message.empty()) {
                    throw Failure{message + L" 如需先用实体屏，不勾选驱动再次启动即可。"};
                }
            }
            if (!running.load()) throw Failure{L"已取消启动。"};
            if (!service.same_as(query(service_name)) || query(other_service).installed ||
                (!service.running && another_host()))
                throw Failure{L"主机状态已变化，未覆盖现有配置。请重新打开设置。"};
            if (p.service) {
                if (service.installed) {
                    progress->set(L"正在应用设置并启动服务…");
                    try { apply_host_service_settings(service.command, service.running, *args); }
                    catch (...) { throw Failure{L"服务设置未能应用，请检查服务状态和权限。"}; }
                    save(p);
                } else {
                    progress->set(L"正在安装本地服务…");
                    if (install_host_service(*args) != 0)
                        throw Failure{L"服务未启动，请检查管理员权限。"};
                }
                installed = true;
                result = L"本地服务已启动。关闭此窗口不会停止服务，请在手机上刷新电脑列表。";
            } else {
                if (service.installed) {
                    if (uninstall_host_service() != 0) throw Failure{L"无法撤销服务，未启动第二个主机。"};
                    removed = true;
                    save(p);
                    if (another_host()) throw Failure{L"服务已撤销，请等待旧进程退出后再点启动。"};
                }
                progress->set(L"正在启动手动主机，等待服务器确认…");
                if (run(p, [progress] { progress->set(L"电脑已上线。请保持窗口开启，关闭即停止远控。"); }) != 0)
                    throw Failure{L"手动启动失败，请检查其他主机、显示设备与编码器。"};
                result = L"手动主机已停止。";
            }
        }
    } catch (const Failure& error) { result = error.message; }
      catch (...) { result = running.load() ? L"未完成。请检查信令地址、网络、配对码有效期及服务状态。" : L"操作已取消。"; }
    std::lock_guard lock(progress->mutex);
    progress->code.clear(); progress->status = std::move(result);
    progress->installed = installed; progress->removed = removed; progress->finished = true;
}

struct Dialog {
    const Run& run; std::atomic_bool& running;
    HWND window{}; std::thread worker; std::shared_ptr<Progress> progress;
    bool installed = false, closing = false, has_driver = false, removing = false;
    Service current;
    std::wstring last_status, last_code;
    void label(int id, const std::wstring& s) const { SetDlgItemTextW(window, id, s.c_str()); }
    void enable(int id, bool on) const { EnableWindow(GetDlgItem(window, id), on); }
    bool checked(int id) const { return IsDlgButtonChecked(window, id) == BST_CHECKED; }
    std::optional<std::wstring> signal() const {
        wchar_t value[520]{}; GetDlgItemTextW(window, IDC_SIGNAL, value, 520);
        return signal_url(value);
    }
    void controls() {
        const bool idle = !worker.joinable();
        const bool edit = idle;
        for (auto id : {IDC_SIGNAL, IDC_MANUAL, IDC_SERVICE, IDC_MANAGE}) enable(id, edit);
        enable(IDC_REMOVE, idle && installed);
#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
        enable(IDC_AUDIO, edit);
#else
        enable(IDC_AUDIO, false);
        label(IDC_AUDIO, L"此版本不支持发送电脑声音");
#endif
        enable(IDC_DRIVER, edit && !has_driver && checked(IDC_MANAGE));
        if (!checked(IDC_MANAGE) || has_driver) CheckDlgButton(window, IDC_DRIVER, BST_UNCHECKED);
        enable(IDC_WEB, signal().has_value());
        enable(IDOK, edit);
        label(IDOK, primary_action(installed, current.running, checked(IDC_SERVICE)));
        label(IDCANCEL, idle ? L"关闭" : L"停止并关闭");
        label(IDC_DRIVER_NOTE, has_driver ? L"已识别虚拟屏驱动，无需安装。勾选管理后即可复用。" :
              L"可选 MikeTheTech 虚拟显示驱动。未安装也可使用实体屏；安装可能需要重启。" );
    }
    void init() {
        current = query(service_name);
        installed = current.installed;
        const auto saved = load();
        auto p = installed ? current.actual : saved;
        // An old stopped service predates the sound checkbox. Do not infer a user opt-out.
        if (installed && !current.running && saved.signal.empty()) p.audio = true;
        has_driver = VirtualDisplayManager::installed();
        SendDlgItemMessageW(window, IDC_SIGNAL, EM_SETLIMITTEXT, 512, 0);
        label(IDC_SIGNAL, p.signal);
        CheckRadioButton(window, IDC_MANUAL, IDC_SERVICE, p.service ? IDC_SERVICE : IDC_MANUAL);
        CheckDlgButton(window, IDC_MANAGE, p.manage ? BST_CHECKED : BST_UNCHECKED);
#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
        CheckDlgButton(window, IDC_AUDIO, p.audio ? BST_CHECKED : BST_UNCHECKED);
#endif
        label(IDC_HOST_STATE, installed ? (current.running ? L"服务运行中。可直接修改，重启服务前将询问确认。" :
               L"服务已停止。修改后点「保存并启动」，无需撤销或重新配对。") :
               L"可填域名、HTTPS 网址或 WSS 信令地址。启动后自动记住设置。" );
        label(IDC_HINT, L"每台电脑在同一账号下添加一次。网页点「绑定手机」，每部手机单独扫码，核对后在网页批准。" );
        controls();
    }
    void begin(bool remove) {
        if (worker.joinable() || (remove && !installed)) return;
        auto address = signal();
        if (!remove && !address) {
            label(IDC_HOST_STATE, L"请填自己的服务器域名、https://域名 或 wss://域名/signal，可带端口。" );
            SetFocus(GetDlgItem(window, IDC_SIGNAL)); return;
        }
        const Preferences p{address.value_or(L""), checked(IDC_SERVICE), checked(IDC_MANAGE), checked(IDC_AUDIO)};
        if (remove && MessageBoxW(window, L"立即停止并撤销本地服务？远控将断开，配对、程序和驱动都会保留。",
                L"撤销服务", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
        if (!remove && installed && !p.service && MessageBoxW(window,
                L"切换为手动启动将停止并撤销开机服务，保留配对和驱动。继续吗？",
                L"切换启动方式", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
        if (!remove && current.running && p.service && MessageBoxW(window,
                L"保存设置需要重启服务，当前连接将断开。现在重启吗？",
                L"确认重启", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
        if (!remove && !installed && load().signal.empty() && load_host_identity() &&
            MessageBoxW(window, (L"检测到旧版配对。请确认这是原来绑定的服务器：\n" + p.signal +
                        L"\n请勿向其他服务器发送现有身份。" ).c_str(), L"确认原服务器",
                        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
        if (!remove) label(IDC_SIGNAL, p.signal);
        const bool driver = !remove && p.manage && !has_driver && checked(IDC_DRIVER);
        CheckDlgButton(window, IDC_DRIVER, BST_UNCHECKED);
        progress = std::make_shared<Progress>(); running = true; removing = remove;
        last_code.clear(); last_status.clear(); label(IDC_CODE, L"");
        label(IDC_HOST_STATE, remove ? L"正在撤销服务…" : L"正在检查本机配置…");
        if (!SetTimer(window, 1, 150, nullptr)) throw Failure{L"无法启动进度显示。"};
        worker = std::thread(start, p, driver, remove, current, std::cref(run), std::ref(running), progress);
        controls();
        if (remove) enable(IDCANCEL, false);
    }
    void tick() {
        if (!worker.joinable()) return;
        std::wstring status, code; bool done{};
        { std::lock_guard lock(progress->mutex); status = progress->status; code = progress->code; done = progress->finished; }
        if (!closing && !status.empty() && last_status != status) label(IDC_HOST_STATE, last_status = status);
        if (code != last_code) label(IDC_CODE, last_code = code);
        if (!done) return;
        worker.join(); KillTimer(window, 1);
        if (closing) { EndDialog(window, 0); return; }
        removing = false;
        current = query(service_name);
        installed = current.installed;
        has_driver = VirtualDisplayManager::installed();
        if (progress->removed) {
            CheckRadioButton(window, IDC_MANUAL, IDC_SERVICE, IDC_MANUAL);
#if defined(REMOE_ENABLE_SYSTEM_AUDIO)
            CheckDlgButton(window, IDC_AUDIO, load().audio ? BST_CHECKED : BST_UNCHECKED);
#endif
        }
        controls();
    }
    void close() {
        if (!worker.joinable()) { EndDialog(window, 0); return; }
        if (removing || closing) return;
        closing = true; running = false; enable(IDCANCEL, false);
        label(IDC_HOST_STATE, L"正在结束操作。已经开始的系统安装会先安全完成。" );
    }
};

INT_PTR CALLBACK dialog_proc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    auto* ui = reinterpret_cast<Dialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    try {
        if (msg == WM_INITDIALOG) {
            ui = reinterpret_cast<Dialog*>(l); ui->window = hwnd;
            SetWindowLongPtrW(hwnd, DWLP_USER, l); ui->init(); return TRUE;
        }
        if (!ui) return FALSE;
        if (msg == WM_CLOSE) { ui->close(); return TRUE; }
        if (msg == WM_TIMER) { ui->tick(); return TRUE; }
        if (msg != WM_COMMAND) return FALSE;
        switch (LOWORD(w)) {
        case IDCANCEL: ui->close(); break;
        case IDOK: case IDC_REMOVE: ui->begin(LOWORD(w) == IDC_REMOVE); break;
        case IDC_MANUAL: case IDC_SERVICE: case IDC_MANAGE: ui->controls(); break;
        case IDC_SIGNAL: if (HIWORD(w) == EN_CHANGE) ui->enable(IDC_WEB, ui->signal().has_value()); break;
        case IDC_WEB:
            if (const auto url = ui->signal()) {
                if (reinterpret_cast<INT_PTR>(ShellExecuteW(hwnd, L"open", website(*url).c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
                    MessageBoxW(hwnd, website(*url).c_str(), L"请在浏览器打开", MB_OK);
            }
            break;
        default: return FALSE;
        }
        return TRUE;
    } catch (const Failure& error) {
        MessageBoxW(hwnd, error.message.c_str(), L"remoe", MB_ICONERROR);
    } catch (...) {
        MessageBoxW(hwnd, L"无法读取启动设置或现有绑定。未重置配对。", L"remoe", MB_ICONERROR);
    }
    if (ui && ui->worker.joinable()) ui->close(); else EndDialog(hwnd, 1);
    return TRUE;
}
} // namespace

int show(const Run& manual, std::atomic_bool& running) {
    HANDLE guard = CreateMutexW(nullptr, FALSE, L"Global\\remoe_host_setup_ui_v1");
    if (!guard || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (guard) CloseHandle(guard);
        MessageBoxW(nullptr, L"已有设置窗口打开，或无法确认单实例。", L"remoe", MB_OK);
        return 1;
    }
    Dialog dialog{manual, running};
    const auto rc = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_HOST_SETUP),
                                    nullptr, dialog_proc, reinterpret_cast<LPARAM>(&dialog));
    if (dialog.worker.joinable()) { running = false; dialog.worker.join(); }
    CloseHandle(guard);
    return rc == 0 ? 0 : 1;
}
} // namespace remoe::host_setup

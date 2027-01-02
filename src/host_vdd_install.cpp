#include "host_vdd_install.h"

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <bcrypt.h>
#include <setupapi.h>
#include <newdev.h>
#include <sddl.h>
#include <wincrypt.h>
#include <winhttp.h>
#include <wintrust.h>
#include <softpub.h>

#include <algorithm>
#include <array>
#include <bit>
#include <iterator>
#include <string_view>
#include <utility>
#include <vector>

namespace remoe {
namespace {

constexpr GUID kDisplayClass{0x4d36e968, 0xe325, 0x11ce,
                            {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
constexpr wchar_t kRootId[] = L"ROOT\\MttVDD\0";  // REG_MULTI_SZ has two trailing NULs.
constexpr wchar_t kDownloadHost[] = L"github.com";
constexpr wchar_t kDownloadPath[] =
    L"/VirtualDrivers/Virtual-Display-Driver/releases/download/26.12.3/"
    L"VirtualDisplayDriver-x64.Driver.Only.zip";
constexpr wchar_t kCertPin[] = L"69DFD3E1CBD49F039463EDFE4C0D876C1DC7FDCD3AEF08700A41355DC6C15FDB";
struct PinnedFile { const wchar_t* name; DWORD size; std::wstring_view sha256; };
constexpr PinnedFile kZip{L"package.zip", 189381, L"9238068C6288E05445381E7BFB111D71E1A554D44F5F9293D5156D181C83C066"};
constexpr PinnedFile kCat{L"MttVDD.cat", 13289, L"EE3501E3120210E16CF198B57CAC55B23F4AD41A58F597199D99C47D6A5F5AC8"};
constexpr PinnedFile kDll{L"MttVDD.dll", 388440, L"B0E39E6EA01171F1DCA7B047D09100400F40883CE6A4FE1B37EB80AC095D7828"};
constexpr PinnedFile kInf{L"MttVDD.inf", 4132, L"2CB2BBF71A3174BC37E5E12BE245EB8B767B6B3AAC0AB2B36DA55CCC61F943B9"};
constexpr PinnedFile kXml{L"vdd_settings.xml", 7772, L"F2D9D56CB62AB7F406B47B0C351AEBE8B22486E7567953D591F69D439E03A535"};
constexpr const PinnedFile* kFiles[]{&kCat, &kDll, &kInf, &kXml};
constexpr wchar_t kHex[] = L"0123456789ABCDEF";

template <class T, auto Close>
struct Scoped {
    T value = nullptr;
    explicit Scoped(T handle = nullptr) : value(handle) {}
    Scoped(const Scoped&) = delete;
    Scoped& operator=(const Scoped&) = delete;
    Scoped(Scoped&& other) noexcept : value(std::exchange(other.value, nullptr)) {}
    Scoped& operator=(Scoped&& other) noexcept {
        reset();
        value = std::exchange(other.value, nullptr);
        return *this;
    }
    ~Scoped() { reset(); }
    explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
    void reset() { if (*this) Close(value); value = nullptr; }
};
using File = Scoped<HANDLE, CloseHandle>;
using Internet = Scoped<HINTERNET, WinHttpCloseHandle>;
using DeviceSet = Scoped<HDEVINFO, SetupDiDestroyDeviceInfoList>;
using Local = Scoped<HLOCAL, LocalFree>;

struct Failure { std::wstring message; };
[[noreturn]] void fail(const wchar_t* what, DWORD code = 0) {
    std::wstring msg = what;
    if (code) msg += L"（Windows 错误 " + std::to_wstring(code) + L"）";
    throw Failure{std::move(msg)};
}

void require_admin_x64() {
    // IsWow64Process2 also rejects an x64 Host running under ARM64 emulation.
    using QueryMachine = BOOL (WINAPI*)(HANDLE, USHORT*, USHORT*);
    const auto query = std::bit_cast<QueryMachine>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsWow64Process2"));
    USHORT process = 0, native = 0;
    if (!query || !query(GetCurrentProcess(), &process, &native) ||
        process != IMAGE_FILE_MACHINE_UNKNOWN || native != IMAGE_FILE_MACHINE_AMD64)
        fail(L"仅支持原生 Windows x64 安装虚拟显示驱动。");

    HANDLE raw_token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_token))
        fail(L"无法读取管理员令牌。", GetLastError());
    File token(raw_token);
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    if (!GetTokenInformation(token.value, TokenElevation, &elevation, sizeof(elevation), &size))
        fail(L"无法检查管理员权限。", GetLastError());
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    PSID administrators = nullptr;
    if (!AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                  DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &administrators))
        fail(L"无法构造管理员组标识。", GetLastError());
    BOOL member = FALSE;
    const BOOL checked = CheckTokenMembership(nullptr, administrators, &member);
    const DWORD check_error = GetLastError();
    FreeSid(administrators);
    if (!checked) fail(L"无法检查管理员组。", check_error);
    if (!elevation.TokenIsElevated || !member)
        fail(L"请在用户同意后以管理员权限运行 Host，再安装虚拟显示驱动。");
}

bool vdd_hardware_id(HDEVINFO set, SP_DEVINFO_DATA& device) {
    DWORD bytes = 0, type = 0;
    if (SetupDiGetDeviceRegistryPropertyW(set, &device, SPDRP_HARDWAREID, &type, nullptr, 0, &bytes))
        fail(L"设备硬件 ID 返回了意外的空值；未安装驱动。");
    const DWORD error = GetLastError();
    if (error == ERROR_INVALID_DATA) return false; // This device has no hardware ID property.
    if (error != ERROR_INSUFFICIENT_BUFFER)
        fail(L"无法读取设备硬件 ID；未安装驱动。", error);
    if (bytes < 2 * sizeof(wchar_t) || bytes % sizeof(wchar_t) || bytes > 64U * 1024U)
        fail(L"设备硬件 ID 长度无效；未安装驱动。");

    std::vector<wchar_t> ids(bytes / sizeof(wchar_t));
    DWORD actual = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(set, &device, SPDRP_HARDWAREID, &type,
                                         reinterpret_cast<BYTE*>(ids.data()), bytes, &actual))
        fail(L"设备硬件 ID 已变化或无法读取；未安装驱动。", GetLastError());
    if (type != REG_MULTI_SZ || actual < 2 * sizeof(wchar_t) || actual > bytes || actual % sizeof(wchar_t))
        fail(L"设备硬件 ID 格式无效；未安装驱动。");
    const std::wstring_view list(ids.data(), actual / sizeof(wchar_t));
    if (list.back() || list[list.size() - 2])
        fail(L"设备硬件 ID 结束标志无效；未安装驱动。");
    bool found = false;
    for (std::size_t begin = 0; begin < list.size();) {
        const auto end = list.find(L'\0', begin);
        if (end == begin) {
            if (list.find_first_not_of(L'\0', begin) != std::wstring_view::npos)
                fail(L"设备硬件 ID 列表存在歧义；未安装驱动。");
            break;
        }
        const auto len = static_cast<int>(end - begin);
        const auto* id = list.data() + begin;
        found |= CompareStringOrdinal(id, len, kRootId, -1, TRUE) == CSTR_EQUAL ||
                 CompareStringOrdinal(id, len, L"MttVDD", -1, TRUE) == CSTR_EQUAL;
        begin = end + 1;
    }
    return found;
}

unsigned count_vdd(const GUID* cls, DWORD flags) {
    // Deliberately omit DIGCF_PRESENT, so a disabled or non-present devnode blocks installation.
    DeviceSet set(SetupDiGetClassDevsW(cls, nullptr, nullptr, flags));
    if (!set) fail(L"无法枚举 Windows 设备；未安装驱动。", GetLastError());
    unsigned matches = 0;
    for (DWORD i = 0;; ++i) {
        SP_DEVINFO_DATA device{};
        device.cbSize = sizeof(device);
        if (!SetupDiEnumDeviceInfo(set.value, i, &device)) {
            const DWORD error = GetLastError();
            if (error == ERROR_NO_MORE_ITEMS) return matches;
            fail(L"Windows 设备枚举未完成；未安装驱动。", error);
        }
        if (vdd_hardware_id(set.value, device) && ++matches == 2) return matches;
    }
}

void require_no_vdd() {
    const unsigned displays = count_vdd(&kDisplayClass, 0);
    if (displays > 1) fail(L"检测到多个匹配的虚拟显示设备，无法安全安装。");
    if (displays == 1) fail(L"虚拟显示设备已存在（可能已禁用），无需重复安装。");
    if (count_vdd(nullptr, DIGCF_ALLCLASSES))
        fail(L"发现硬件 ID 相同但不属于 Display 类的设备，未覆盖或安装任何设备。");
}

File open_plain(const std::wstring& path, bool directory = false, bool private_file = true) {
    const DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0);
    const DWORD access = directory ? FILE_READ_ATTRIBUTES : GENERIC_READ;
    const DWORD share = FILE_SHARE_READ | (directory ? FILE_SHARE_WRITE : 0);
    File result(CreateFileW(path.c_str(), access, share, nullptr, OPEN_EXISTING, flags, nullptr));
    if (!result) fail(L"无法打开驱动文件或私有目录。", GetLastError());
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(result.value, &info))
        fail(L"无法读取驱动文件或目录属性。", GetLastError());
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory ||
        (!directory && private_file && info.nNumberOfLinks != 1))
        fail(L"驱动文件或私有目录不是预期的普通文件或目录。");
    return result;
}

struct WorkDir {
    std::wstring dir;
    File parent_lock, dir_lock;
    bool created = false;

    std::wstring path(const wchar_t* name) const { return dir + L"\\" + name; }
    void create(SECURITY_ATTRIBUTES& security) {
        wchar_t windows[MAX_PATH]{};
        const UINT len = GetSystemWindowsDirectoryW(windows, static_cast<UINT>(std::size(windows)));
        if (!len || len >= std::size(windows)) fail(L"无法定位 Windows 系统目录。");
        const auto parent = std::wstring(windows, len) + L"\\Temp";
        parent_lock = open_plain(parent, true);
        std::array<BYTE, 16> random{};
        if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()),
                            BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
            fail(L"无法生成私有驱动临时目录名。");
        dir = parent + L"\\remoe-vdd-";
        for (const BYTE byte : random) { dir += kHex[byte >> 4]; dir += kHex[byte & 15]; }
        if (!CreateDirectoryW(dir.c_str(), &security))
            fail(L"无法创建独占的驱动临时目录。", GetLastError());
        created = true;
        dir_lock = open_plain(dir, true);
    }
    ~WorkDir() {
        if (!created) return;
        try {
            // These are the only paths written; no recursive walk of the system temp directory.
            for (const auto* file : kFiles) DeleteFileW(path(file->name).c_str());
            DeleteFileW(path(kZip.name).c_str());
        } catch (...) {}
        dir_lock.reset();
        RemoveDirectoryW(dir.c_str());
    }
};

void download_zip(const std::wstring& path) {
    Internet session(WinHttpOpen(L"remoe Host VDD/1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session || !WinHttpSetTimeouts(session.value, 8000, 10000, 15000, 15000))
        fail(L"无法初始化 Windows HTTPS 下载。", GetLastError());
    Internet connection(WinHttpConnect(session.value, kDownloadHost, INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection) fail(L"无法连接官方驱动下载地址。", GetLastError());
    Internet request(WinHttpOpenRequest(connection.value, L"GET", kDownloadPath, nullptr,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request) fail(L"无法打开官方驱动下载请求。", GetLastError());
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!WinHttpSetOption(request.value, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect)) ||
        !WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)))
        fail(L"无法配置安全的驱动下载。", GetLastError());
    const auto started = GetTickCount64();
    if (!WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.value, nullptr))
        fail(L"无法下载官方虚拟显示驱动；请检查网络。", GetLastError());
    DWORD status = 0, bytes = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &bytes, WINHTTP_NO_HEADER_INDEX))
        fail(L"无法读取官方驱动下载响应。", GetLastError());
    if (status != 200) fail(L"官方下载未返回驱动归档；请稍后再试。");

    File file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) fail(L"无法创建私有驱动归档。", GetLastError());
    std::array<BYTE, 16384> buffer{};
    DWORD total = 0;
    for (;;) {
        DWORD got = 0, put = 0;
        if (GetTickCount64() - started > 90000) fail(L"官方下载超时，未安装驱动。");
        if (!WinHttpReadData(request.value, buffer.data(), static_cast<DWORD>(buffer.size()), &got))
            fail(L"官方驱动下载中断。", GetLastError());
        if (got == 0) break;
        if (got > kZip.size - total) fail(L"驱动归档长度与固定版本不符，已拒绝安装。");
        if (!WriteFile(file.value, buffer.data(), got, &put, nullptr) || put != got)
            fail(L"写入私有驱动归档失败。", GetLastError());
        total += got;
    }
    if (total != kZip.size) fail(L"驱动归档长度与固定版本不符，已拒绝安装。");
}

using Digest = std::array<BYTE, 32>;
bool matches(const Digest& digest, std::wstring_view pin) {
    if (pin.size() != digest.size() * 2) return false;
    for (std::size_t i = 0; i < digest.size(); ++i)
        if (pin[2 * i] != kHex[digest[i] >> 4] || pin[2 * i + 1] != kHex[digest[i] & 15]) return false;
    return true;
}

void verify_hash(HANDLE file, const PinnedFile& expected) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) fail(L"无法读取驱动文件长度。", GetLastError());
    if (size.QuadPart != expected.size) fail(L"驱动文件长度与固定版本不符，已拒绝安装。");
    struct Hash {
        BCRYPT_ALG_HANDLE alg = nullptr;
        BCRYPT_HASH_HANDLE hash = nullptr;
        ~Hash() {
            if (hash) BCryptDestroyHash(hash);
            if (alg) BCryptCloseAlgorithmProvider(alg, 0);
        }
    } hash;
    if (BCryptOpenAlgorithmProvider(&hash.alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0 ||
        BCryptCreateHash(hash.alg, &hash.hash, nullptr, 0, nullptr, 0, 0) != 0)
        fail(L"无法初始化驱动文件 SHA-256 校验。");
    std::array<BYTE, 16384> buffer{};
    DWORD rest = expected.size;
    while (rest) {
        DWORD got = 0;
        if (!ReadFile(file, buffer.data(), std::min(rest, static_cast<DWORD>(buffer.size())), &got, nullptr))
            fail(L"无法读取待校验的驱动文件。", GetLastError());
        if (!got || BCryptHashData(hash.hash, buffer.data(), got, 0) != 0)
            fail(L"无法完成驱动文件 SHA-256 校验。");
        rest -= got;
    }
    Digest digest{};
    if (BCryptFinishHash(hash.hash, digest.data(), static_cast<ULONG>(digest.size()), 0) != 0)
        fail(L"无法读出驱动文件 SHA-256。");
    if (!matches(digest, expected.sha256))
        throw Failure{std::wstring(expected.name) + L" 的 SHA-256 与固定版本不符，已拒绝安装。"};
}

void extract_zip(const WorkDir& work) {
    wchar_t system[MAX_PATH]{};
    const UINT len = GetSystemDirectoryW(system, static_cast<UINT>(std::size(system)));
    if (!len || len >= std::size(system)) fail(L"无法定位 Windows 自带解压工具。");
    const auto tar = std::wstring(system, len) + L"\\tar.exe";
    // No shell, PATH lookup, script, or files outside the private directory.
    const std::wstring quote(1, L'"');
    auto args = quote + tar + quote + L" -xf " + quote + work.path(kZip.name) + quote +
                L" -C " + quote + work.dir + quote;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(tar.c_str(), args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, system, &startup, &process))
        fail(L"无法运行 Windows 自带 tar.exe，未安装驱动。", GetLastError());
    File proc(process.hProcess), thread(process.hThread);
    if (WaitForSingleObject(proc.value, 30000) != WAIT_OBJECT_0) {
        if (TerminateProcess(proc.value, ERROR_TIMEOUT)) WaitForSingleObject(proc.value, 5000);
        fail(L"Windows 自带解压工具未正常结束，未安装驱动。");
    }
    DWORD status = 0;
    if (!GetExitCodeProcess(proc.value, &status) || status != 0)
        fail(L"虚拟显示驱动解压失败，未安装驱动。");
}

void verify_signer(const std::wstring& path, HANDLE file) {
    if (!SetFilePointerEx(file, LARGE_INTEGER{}, nullptr, FILE_BEGIN))
        fail(L"无法从头读取待验签的驱动文件。", GetLastError());
    WINTRUST_FILE_INFO target{};
    target.cbStruct = sizeof(target);
    target.pcwszFilePath = path.c_str();
    target.hFile = file;
    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE; // Verification only; the OS installation policy is unchanged.
    data.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
    data.dwProvFlags = WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &target;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG verified = WinVerifyTrust(reinterpret_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
    bool pinned = false;
    if (verified == ERROR_SUCCESS) {
        auto* provider = WTHelperProvDataFromStateData(data.hWVTStateData);
        auto* signer = provider ? WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0) : nullptr;
        if (signer && signer->csCertChain && signer->pasCertChain && signer->pasCertChain[0].pCert) {
            Digest digest{};
            DWORD size = static_cast<DWORD>(digest.size());
            pinned = CertGetCertificateContextProperty(signer->pasCertChain[0].pCert,
                         CERT_SHA256_HASH_PROP_ID, digest.data(), &size) && size == digest.size() &&
                     matches(digest, kCertPin);
        }
    }
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(reinterpret_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
    if (verified != ERROR_SUCCESS) fail(L"Windows 驱动文件验签失败，已拒绝安装。", static_cast<DWORD>(verified));
    if (!pinned) fail(L"驱动签名者证书与固定版本不符，已拒绝安装。");
}

struct DeviceRegistration {
    HDEVINFO set;
    SP_DEVINFO_DATA& device;
    bool pending = false;
    DWORD rollback() {
        if (!pending) return ERROR_SUCCESS;
        pending = false;
        SP_REMOVEDEVICE_PARAMS remove{};
        remove.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
        remove.ClassInstallHeader.InstallFunction = DIF_REMOVE;
        remove.Scope = DI_REMOVEDEVICE_GLOBAL;
        if (!SetupDiSetClassInstallParamsW(set, &device, &remove.ClassInstallHeader, sizeof(remove)))
            return GetLastError();
        if (!SetupDiCallClassInstaller(DIF_REMOVE, set, &device)) {
            const DWORD error = GetLastError();
            if (error != ERROR_DEVINFO_NOT_REGISTERED && error != ERROR_NO_SUCH_DEVINST) return error;
        }
        return ERROR_SUCCESS;
    }
    ~DeviceRegistration() { rollback(); }
};

std::wstring install_instance(const std::wstring& inf) {
    wchar_t published[MAX_PATH]{};
    if (!SetupCopyOEMInfW(inf.c_str(), nullptr, SPOST_PATH, 0, published,
                          static_cast<DWORD>(std::size(published)), nullptr, nullptr))
        fail(L"Windows 未接受虚拟显示驱动包。", GetLastError());
    {
        auto published_file = open_plain(published, false, false);
        verify_hash(published_file.value, kInf);
    }

    require_no_vdd(); // Re-check immediately before creating a devnode, after download and staging.
    DeviceSet set(SetupDiCreateDeviceInfoList(&kDisplayClass, nullptr));
    if (!set) fail(L"无法创建 Display 设备信息集。", GetLastError());
    SP_DEVINFO_DATA device{};
    device.cbSize = sizeof(device);
    if (!SetupDiCreateDeviceInfoW(set.value, L"MttVDD", &kDisplayClass, nullptr, nullptr,
                                  DICD_GENERATE_ID, &device) ||
        !SetupDiSetDeviceRegistryPropertyW(set.value, &device, SPDRP_HARDWAREID,
                                          reinterpret_cast<const BYTE*>(kRootId), sizeof(kRootId)))
        fail(L"无法生成虚拟显示设备实例。", GetLastError());

    DeviceRegistration registration{set.value, device, true};
    try {
        if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set.value, &device))
            fail(L"Windows 无法注册虚拟显示设备实例。", GetLastError());
        SP_DEVINSTALL_PARAMS_W params{};
        params.cbSize = sizeof(params);
        if (!SetupDiGetDeviceInstallParamsW(set.value, &device, &params))
            fail(L"无法读取新虚拟显示设备的安装参数。", GetLastError());
        params.Flags |= DI_ENUMSINGLEINF;
        std::copy(std::begin(published), std::end(published), std::begin(params.DriverPath));
        if (!SetupDiSetDeviceInstallParamsW(set.value, &device, &params) ||
            !SetupDiBuildDriverInfoList(set.value, &device, SPDIT_COMPATDRIVER))
            fail(L"无法为新虚拟显示设备加载固定的驱动 INF。", GetLastError());
        SP_DRVINFO_DATA_W driver{};
        driver.cbSize = sizeof(driver);
        if (!SetupDiEnumDriverInfoW(set.value, &device, SPDIT_COMPATDRIVER, 0, &driver))
            fail(L"固定驱动 INF 未匹配新建的虚拟显示设备。", GetLastError());
        SP_DRVINFO_DATA_W additional{};
        additional.cbSize = sizeof(additional);
        if (SetupDiEnumDriverInfoW(set.value, &device, SPDIT_COMPATDRIVER, 1, &additional))
            fail(L"固定驱动 INF 返回了多个匹配项，已拒绝安装。");
        if (GetLastError() != ERROR_NO_MORE_ITEMS)
            fail(L"无法确认固定驱动 INF 唯一匹配新设备。", GetLastError());
        BOOL reboot = FALSE;
        // Never update a machine-wide hardware-ID match. Driver and devnode are both explicit.
        if (!DiInstallDevice(nullptr, set.value, &device, &driver, 0, &reboot))
            fail(L"Windows 未能在新建的虚拟显示设备上安装签名驱动。", GetLastError());
        registration.pending = false;
        return reboot ? L"虚拟显示驱动已安装，请手动重启 Windows 后再使用。" : std::wstring{};
    } catch (Failure& error) {
        const DWORD rollback = registration.rollback();
        if (rollback != ERROR_SUCCESS)
            error.message += L" 清理本次新设备失败，请检查设备管理器（Windows 错误 " +
                             std::to_wstring(rollback) + L"）。";
        throw;
    }
}

} // namespace

std::wstring install_signed_vdd() {
    try {
        require_admin_x64();
        PSECURITY_DESCRIPTOR sd = nullptr;
        // The owner and inheritable ACL exclude the installing user's unelevated token.
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1, &sd, nullptr))
            fail(L"无法设置私有驱动目录的管理员访问权限。", GetLastError());
        Local descriptor(sd);
        SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), sd, FALSE};
        // Hold one machine-wide installer slot, including across logon sessions.
        const HANDLE guard = CreateMutexW(&security, TRUE, L"Global\\remoe.Host.InstallSignedVdd");
        const DWORD mutex_status = GetLastError();
        File mutex(guard);
        if (!mutex || mutex_status == ERROR_ALREADY_EXISTS)
            fail(L"已有虚拟显示驱动安装在运行，或无法取得独占安装锁。", mutex_status);
        struct Unlock { HANDLE mutex; ~Unlock() { ReleaseMutex(mutex); } } unlock{mutex.value};
        require_no_vdd();
        WorkDir work;
        work.create(security);
        const auto zip_path = work.path(kZip.name);
        download_zip(zip_path);
        auto zip = open_plain(zip_path);
        verify_hash(zip.value, kZip);
        extract_zip(work);

        const auto cat_path = work.path(kCat.name);
        const auto dll_path = work.path(kDll.name);
        const auto inf_path = work.path(kInf.name);
        auto cat = open_plain(cat_path);
        auto dll = open_plain(dll_path);
        auto inf = open_plain(inf_path);
        auto xml = open_plain(work.path(kXml.name));
        verify_hash(cat.value, kCat);
        verify_hash(dll.value, kDll);
        verify_hash(inf.value, kInf);
        verify_hash(xml.value, kXml); // Archive consistency only; never copy over the user's settings.
        verify_signer(cat_path, cat.value);
        verify_signer(dll_path, dll.value);
        return install_instance(inf_path);
    } catch (const Failure& error) {
        return error.message;
    } catch (...) {
        return L"虚拟显示驱动安装遇到意外错误，请检查设备管理器后再试。";
    }
}

} // namespace remoe

#else

namespace remoe {
std::wstring install_signed_vdd() {
    return L"仅支持原生 Windows x64 安装虚拟显示驱动。";
}
} // namespace remoe

#endif

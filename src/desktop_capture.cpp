#include "desktop_capture.h"

#include "desktop_hdr.h"
#include "desktop_hdr_wgc.h"
#include "display_enum.h"

#include <cstdio>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>

namespace remoe {
namespace {

void check_hr(HRESULT hr, const char* operation) {
    if (FAILED(hr)) {
        throw std::runtime_error(std::string(operation) + " failed, HRESULT=0x" +
                                 [] (HRESULT value) {
                                     char text[16]{};
                                     sprintf_s(text, "%08lX", static_cast<unsigned long>(value));
                                     return std::string(text);
                                 }(hr));
    }
}

// DisplayConfig reports the SDR reference white of the active target as a
// multiple of 80 nits in thousandths. Match the selected GDI source name,
// never the primary monitor or the output index of a different API.
std::optional<float> query_inverse_sdr_white(const std::wstring& name) {
    for (int attempt = 0; attempt < 2; ++attempt) {
        UINT32 path_count = 0, mode_count = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS)
            return std::nullopt;
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        const LONG queried = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
                                               &mode_count, modes.data(), nullptr);
        if (queried == ERROR_INSUFFICIENT_BUFFER) continue;
        if (queried != ERROR_SUCCESS) return std::nullopt;
        ULONG white = 0;
        for (UINT32 i = 0; i < path_count; ++i) {
            const auto& path = paths[i];
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
            source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                             path.sourceInfo.adapterId, path.sourceInfo.id};
            if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
                name != source.viewGdiDeviceName) continue;
            DISPLAYCONFIG_SDR_WHITE_LEVEL level{};
            level.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(level),
                            path.targetInfo.adapterId, path.targetInfo.id};
            // If cloned targets disagree, do not pick an arbitrary panel.
            if (DisplayConfigGetDeviceInfo(&level.header) != ERROR_SUCCESS ||
                level.SDRWhiteLevel < 1000 || (white && white != level.SDRWhiteLevel)) {
                return std::nullopt;
            }
            white = level.SDRWhiteLevel;
        }
        if (white) return 1000.0f / static_cast<float>(white);
        break;
    }
    return std::nullopt;
}

HRESULT check_conversion_destination(ID3D11Device* device, ID3D11Texture2D* texture,
                                     const D3D11_TEXTURE2D_DESC& desc, UINT width, UINT height) {
    const bool p010 = desc.Format == DXGI_FORMAT_P010;
    if (!width || !height || desc.Width < width || desc.Height < height ||
        desc.Usage != D3D11_USAGE_DEFAULT || desc.ArraySize != 1 || desc.MipLevels != 1 ||
        desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality != 0 ||
        (p010 && (desc.Width != width || desc.Height != height || ((width | height) & 1)))) {
        return E_INVALIDARG;
    }
    Microsoft::WRL::ComPtr<ID3D11Device> owner;
    texture->GetDevice(&owner);
    return owner.Get() == device ? S_OK : E_INVALIDARG;
}

} // namespace

// ---- 光标合成 ---------------------------------------------------------------
//
// ★★★ 0.8.12 —— 为什么这事落在 DD 后端头上：
//
// DXGI 的桌面纹理**按设计不含光标**。实现在 Driver 里的做法是把光标单独描述出来
// （`DXGI_OUTDUPL_FRAME_INFO.PointerPosition` + `GetFramePointerShape()`），由应用自己
// 画上去。GDI 后端不用管这个 —— `DrawIconEx` 让系统代劳了。
//
// ★★ 用户实测佐证（2026-09-30）：只会在"按住左键拖动窗口"时看到画面里冒出实体光标，
//    平时看不到。那正是 DWM 把光标连同拖动图像一起合成进去的那几帧 —— 也就是说，
//    "平时没有光标"是这个后端一直以来的行为，不是某个 bug。
//
// ★★ 代价（用户问过）：**默认是零**。管线、纹理、状态全部懒创建，而默认配置
//    （客户端自己画指针）下这条路径一次都不走。真的画起来之后，每帧多的是一条 draw
//    call（两个三角形 + 一次纹理采样），对比编码一帧 4K AV1 的毫秒级开销可以忽略；
//    而且**不需要额外的全屏拷贝** —— destination 本来就是编码器的输入纹理，而 NVENC
//    建它时用的就是 `D3D11_BIND_RENDER_TARGET`（NvEncoderD3D11.cpp:106），可以直接渲染。
namespace {

// 极简到只有"透传 CPU 算好的 NDC 顶点 + 采样一张纹理"。位置在 CPU 算（一个 quad，
// 没有常量缓冲、没有矩阵），因为每帧只有一个光标 —— 把复杂度留在能调试的那一侧。
constexpr char kCursorShaderSource[] = R"(
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };
VSOut VSMain(float4 pos : POSITION, float2 uv : TEXCOORD0) {
    VSOut result;
    result.pos = pos;
    result.uv = uv;
    return result;
}
Texture2D cursor_texture : register(t0);
SamplerState cursor_sampler : register(s0);
float4 PSMain(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_TARGET {
    return cursor_texture.Sample(cursor_sampler, uv);
}
)";

using D3DCompileFn = desktop_hdr::CompileFn;

// ★ 运行期解析，**不链任何新库、不动 CMakeLists**。d3dcompiler_47 是 Windows 10 自带的；
//   46/43 是给更老的系统留的后路。项目已有同族先例：display_enum.cpp 动态解析 user32 的
//   EnumDisplayDevicesW，只为了不改 CMakeLists 就拿到一个函数。
D3DCompileFn load_d3dcompile() {
    static const D3DCompileFn resolved = []() -> D3DCompileFn {
        for (const wchar_t* name :
             {L"d3dcompiler_47.dll", L"d3dcompiler_46.dll", L"d3dcompiler_43.dll"}) {
            HMODULE module = LoadLibraryW(name);
            if (!module) continue;
            if (const auto* found = GetProcAddress(module, "D3DCompile")) {
                return reinterpret_cast<D3DCompileFn>(found);
            }
        }
        return nullptr;
    }();
    return resolved;
}

} // namespace

DesktopCapture::DesktopCapture(std::uint32_t output_index) : output_index_(output_index) {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    check_hr(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");

    std::uint32_t remaining = output_index;
    for (UINT adapter_index = 0;; ++adapter_index) {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(adapter_index, &adapter) == DXGI_ERROR_NOT_FOUND) break;

        for (UINT local_output = 0;; ++local_output) {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(local_output, &output) == DXGI_ERROR_NOT_FOUND) break;
            if (remaining-- == 0) {
                adapter_ = adapter;
                check_hr(output.As(&output_), "Query IDXGIOutput1");
                break;
            }
        }
        if (output_) break;
    }
    if (!output_) throw std::runtime_error("display output index is out of range");
    factory_ = std::move(factory);

    D3D_FEATURE_LEVEL feature_level{};
    check_hr(D3D11CreateDevice(adapter_.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                               D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                               nullptr, 0,
                               D3D11_SDK_VERSION, &device_, &feature_level, &context_),
             "D3D11CreateDevice");
    check_hr(device_.As(&video_device_), "Query ID3D11VideoDevice");
    check_hr(context_.As(&video_context_), "Query ID3D11VideoContext");

    DXGI_OUTPUT_DESC output_desc{};
    check_hr(output_->GetDesc(&output_desc), "IDXGIOutput::GetDesc");
    device_name_ = output_desc.DeviceName;
    // ★ Seed the throttle so the first acquire() does not spend a call on it;
    // the value from GetDesc is right for a fresh duplication.
    next_geometry_refresh_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    left_ = output_desc.DesktopCoordinates.left;
    top_ = output_desc.DesktopCoordinates.top;
    width_ = static_cast<std::uint32_t>(output_desc.DesktopCoordinates.right - output_desc.DesktopCoordinates.left);
    height_ = static_cast<std::uint32_t>(output_desc.DesktopCoordinates.bottom - output_desc.DesktopCoordinates.top);
    create_duplication();
}

DesktopCapture::~DesktopCapture() = default;

HRESULT DesktopCapture::check_hdr10_output() const noexcept {
    if (!output_ || !factory_) return E_FAIL;
    // A stale DXGI factory can report the previous mode after a topology or
    // Advanced Color change. Do not label such an output as HDR10.
    if (!factory_->IsCurrent()) return DXGI_ERROR_ACCESS_LOST;
    Microsoft::WRL::ComPtr<IDXGIOutput6> output6;
    const HRESULT queried = output_.As(&output6);
    if (FAILED(queried)) return queried;
    DXGI_OUTPUT_DESC1 desc{};
    const HRESULT described = output6->GetDesc1(&desc);
    if (FAILED(described)) return described;
    return desktop_hdr::is_hdr10_output(desc) ? S_OK : DXGI_ERROR_UNSUPPORTED;
}

DesktopCapture::ColorInfo DesktopCapture::color_info() const noexcept {
    return {source_format_, hdr_ && hdr_->has_snapshot(), white_known_, inverse_sdr_white_};
}

bool DesktopCapture::hdr10_output() const noexcept {
    return SUCCEEDED(check_hdr10_output());
}

void DesktopCapture::use_device(ID3D11Device* device) {
    if (!device) throw std::runtime_error("cannot capture with a null D3D11 device");
    if (device == device_.Get()) return;

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
    check_hr(device->QueryInterface(IID_PPV_ARGS(&dxgi_device)), "Query IDXGIDevice");
    Microsoft::WRL::ComPtr<IDXGIAdapter> device_adapter;
    check_hr(dxgi_device->GetAdapter(&device_adapter), "IDXGIDevice::GetAdapter");
    DXGI_ADAPTER_DESC device_description{};
    DXGI_ADAPTER_DESC1 capture_description{};
    check_hr(device_adapter->GetDesc(&device_description), "IDXGIAdapter::GetDesc");
    check_hr(adapter_->GetDesc1(&capture_description), "IDXGIAdapter1::GetDesc1");
    if (device_description.AdapterLuid.HighPart != capture_description.AdapterLuid.HighPart ||
        device_description.AdapterLuid.LowPart != capture_description.AdapterLuid.LowPart) {
        throw std::runtime_error("encoder D3D11 device belongs to a different display adapter");
    }

    release_output();
    hdr_.reset();
    video_processor_.Reset();
    video_enumerator_.Reset();
    video_context_.Reset();
    video_device_.Reset();
    // ★ 0.8.12: 光标合成的 D3D 资源属于**旧 device**，换 device 时必须一起丢掉 ——
    //   留着它们会让这些对象与当前 context 不是同一台设备（D3D11 不会报错，只是画不出来，
    //   而那是最难查的一类症状）。
    cursor_vertex_shader_.Reset();
    cursor_pixel_shader_.Reset();
    cursor_input_layout_.Reset();
    cursor_vertices_.Reset();
    cursor_sampler_.Reset();
    cursor_blend_.Reset();
    cursor_texture_.Reset();
    cursor_texture_view_.Reset();
    cursor_render_target_.Reset();
    cursor_render_target_for_ = nullptr;
    cursor_pixels_.clear();
    cursor_shape_buffer_.clear();
    cursor_width_ = 0;
    cursor_height_ = 0;
    // 换了设备就允许重新尝试建管线：上一次失败可能是因为那台设备。
    cursor_pipeline_failed_ = false;
    context_.Reset();
    device_ = device;
    device_->GetImmediateContext(&context_);
    if (!context_) throw std::runtime_error("ID3D11Device::GetImmediateContext failed");
    check_hr(device_.As(&video_device_), "Query ID3D11VideoDevice");
    check_hr(context_.As(&video_context_), "Query ID3D11VideoContext");
    scaler_source_width_ = 0;
    scaler_source_height_ = 0;
    scaler_destination_width_ = 0;
    scaler_destination_height_ = 0;
    scaler_source_format_ = DXGI_FORMAT_UNKNOWN;
    scaler_destination_format_ = DXGI_FORMAT_UNKNOWN;
    create_duplication();
}

void DesktopCapture::create_duplication() {
    const HRESULT hr = try_create_duplication();
    check_hr(hr, extended_duplication_ || std::strcmp(duplication_stage_, "DuplicateOutput1") == 0
                     ? "IDXGIOutput5::DuplicateOutput1" : "IDXGIOutput1::DuplicateOutput");
}

HRESULT DesktopCapture::try_create_duplication(bool request_hdr) {
    release_output();
    duplication_stage_ = "DuplicateOutput";
    extended_duplication_failure_ = S_OK;
    if (!output_) return E_FAIL;
    // Keep the existing capture API for SDR and legacy peers. Only an actual
    // negotiated P010 acquisition may request a new FP16 duplication.
    if (request_hdr && hdr10_output()) {
        Microsoft::WRL::ComPtr<IDXGIOutput5> output5;
        HRESULT hr = output_.As(&output5);
        if (SUCCEEDED(hr)) {
            const DXGI_FORMAT formats[]{desktop_hdr::kScRgb, DXGI_FORMAT_B8G8R8A8_UNORM};
            hr = output5->DuplicateOutput1(device_.Get(), 0, 2, formats, &duplication_);
        }
        if (SUCCEEDED(hr)) {
            extended_duplication_ = true;
            recovered_ = true;
            return hr;
        }
        // Older or format-limited drivers can still do legacy SDR capture.
        // Keep the real reason for an HDR request; do not hide access loss,
        // permission or other transient errors behind a second duplication call.
        if (hr != E_NOINTERFACE && hr != E_NOTIMPL && hr != E_INVALIDARG &&
            hr != DXGI_ERROR_UNSUPPORTED) {
            duplication_stage_ = "DuplicateOutput1";
            return hr;
        }
        extended_duplication_failure_ = hr;
        duplication_.Reset();
    }
    const HRESULT hr = output_->DuplicateOutput(device_.Get(), &duplication_);
    if (SUCCEEDED(hr)) recovered_ = true;
    return hr;
}

void DesktopCapture::end_hdr_capture() noexcept {
    if (monitor_capture_ || extended_duplication_) release_output();
    else request_replay();
}

void DesktopCapture::release_output() noexcept {
    monitor_capture_.reset();
    // Only the duplication is exclusive; the D3D11 device and the output belong
    // to this process either way, and acquire() re-creates the duplication on
    // demand. See the header for why the loop needs this before a rebuild.
    duplication_.Reset();
    extended_duplication_ = false;
    source_format_ = DXGI_FORMAT_UNKNOWN;
    white_known_ = false;
    if (hdr_) hdr_->forget();
    hdr_pointer_ = {};
    next_white_refresh_ = {};
    inverse_sdr_white_ = 1.0f;
    replay_requested_ = false;
}

void DesktopCapture::refresh_geometry() {
    // ★★★ Re-read what the desktop on this output ACTUALLY is, at most twice a
    // second. See the note on device_name_ in the header for why the cached
    // IDXGIOutput::GetDesc is not good enough: a mode change leaves the
    // duplication perfectly healthy, so nothing else in this class ever finds
    // out. Updating width_/height_/left_/top_ here is all that is needed -
    // main.cpp already compares them against what the encoder was built for and
    // runs the resize (encoder rebuild + key frame + StreamHeader) when they
    // differ. That path was never broken; it simply never fired.
    //
    // ★ When the question cannot be asked, KEEP the current values. Guessing a
    // size here would resize the stream on a machine where nothing changed.
    const auto now = std::chrono::steady_clock::now();
    if (now < next_geometry_refresh_) return;
    next_geometry_refresh_ = now + std::chrono::milliseconds(500);

    std::int32_t left = 0;
    std::int32_t top = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    if (!current_display_geometry(device_name_, left, top, width, height)) return;
    if (width == width_ && height == height_ && left == left_ && top == top_) return;

    if (hdr_) hdr_->forget();
    hdr_pointer_ = {};
    left_ = left;
    top_ = top;
    width_ = width;
    height_ = height;
}

namespace {

class DuplicationFrameRelease {
public:
    explicit DuplicationFrameRelease(
        const Microsoft::WRL::ComPtr<IDXGIOutputDuplication>& duplication) noexcept
        : duplication_(duplication) {}
    DuplicationFrameRelease(const DuplicationFrameRelease&) = delete;
    DuplicationFrameRelease& operator=(const DuplicationFrameRelease&) = delete;
    ~DuplicationFrameRelease() { if (duplication_) duplication_->ReleaseFrame(); }

    HRESULT release() noexcept {
        const auto held = std::move(duplication_);
        return held->ReleaseFrame();
    }

private:
    // The failed resource query can reset the capture owner before unwinding.
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
};

} // namespace

bool DesktopCapture::acquire(ID3D11Texture2D* destination, std::uint32_t content_width,
                             std::uint32_t content_height,
                             std::chrono::milliseconds timeout, bool& no_frame) {
    refresh_geometry();
    last_fault_ = {};
    no_frame = false;
    if (!destination) {
        last_fault_ = {"CaptureDestination", E_POINTER};
        return false;
    }
    D3D11_TEXTURE2D_DESC dest{};
    destination->GetDesc(&dest);
    const bool p010 = dest.Format == DXGI_FORMAT_P010;
    if (!p010 && monitor_capture_) end_hdr_capture();
    if (!duplication_) {
        const HRESULT recreate = try_create_duplication();
        if (FAILED(recreate)) {
            // Every DuplicateOutput failure is treated as a transient, retryable
            // condition rather than a fatal one. A monitor being disabled, a
            // resolution/topology change (WM_DISPLAYCHANGE) and a UAC prompt all
            // surface here, and all of them are recoverable: the session loop
            // recreates duplication on a later frame. This used to throw for
            // anything outside a short allow-list (notably E_FAIL=0x80004005,
            // which is exactly what a display switch produces), and that throw
            // escaped the session loop and aborted the session - the "host drops
            // the phone when the 10-bit monitor is turned off" report.
            //
            // no_frame stays false: this IS a failure, and the loop's retry and
            // rebuild logic is exactly what a broken duplication needs.
            last_fault_ = {duplication_stage_, recreate};
            return false;
        }
    }

    if (p010) {
        const HRESULT output_status = check_hdr10_output();
        if (FAILED(output_status)) {
            last_fault_ = {"HDR10Output", output_status};
            return false;
        }
        const bool has_real_fp16 = hdr_ && hdr_->has_snapshot();
        if (!has_real_fp16 && !extended_duplication_ && SUCCEEDED(extended_duplication_failure_)) {
            // This capture may have been created before HDR was enabled. Do
            // not try to tag an existing legacy BGRA duplication as HDR10.
            const HRESULT recreate = try_create_duplication(true);
            if (FAILED(recreate)) {
                last_fault_ = {duplication_stage_, recreate};
                return false;
            }
        }
        if (!has_real_fp16 && !extended_duplication_ && !monitor_capture_) {
            // Some drivers expose FP16 only on pointer-only notifications, but
            // return BGRA8 for every desktop update. Never relabel those as PQ.
            DXGI_OUTPUT_DESC target{};
            const auto described = output_->GetDesc(&target);
            if (FAILED(described) || !target.Monitor) {
                last_fault_ = {"HDR10Monitor", FAILED(described) ? described : E_FAIL};
                return false;
            }
            try {
                monitor_capture_ = std::make_unique<desktop_hdr::MonitorCapture>(
                    device_.Get(), target.Monitor, width_, height_);
            } catch (const winrt::hresult_error& error) {
                last_fault_ = {"HDR10MonitorStart", error.code()};
                return false;
            }
        }
        const HRESULT layout = check_conversion_destination(device_.Get(), destination, dest,
                                                            content_width, content_height);
        if (FAILED(layout)) {
            last_fault_ = {"HDR10Destination", layout};
            return false;
        }
        if (!hdr_) hdr_ = std::make_unique<desktop_hdr::Pipeline>();
        // Check the driver supports both P010 views even before the first
        // desktop update, so unsupported hardware fails on a static desktop too.
        const auto ready = hdr_->prepare(device_.Get(), load_d3dcompile(), true, dest.Width, dest.Height);
        if (FAILED(ready.hr)) {
            last_fault_ = {ready.stage, ready.hr};
            return false;
        }
    }

    if (p010 && monitor_capture_) {
        try {
            desktop_hdr::Status saved{};
            const bool frame = monitor_capture_->next(timeout, [&](ID3D11Texture2D* texture) {
                D3D11_TEXTURE2D_DESC source{};
                texture->GetDesc(&source);
                source_format_ = source.Format;
                saved = hdr_->remember(device_.Get(), context_.Get(), texture, source);
            });
            if (!frame) {
                no_frame = true;
                return false;
            }
            if (FAILED(saved.hr)) {
                last_fault_ = {saved.stage, saved.hr};
                return false;
            }
            replay_requested_ = false;
            return convert_sc_rgb(destination, dest, content_width, content_height);
        } catch (const winrt::hresult_error& error) {
            last_fault_ = {"HDR10MonitorFrame", error.code()};
            return false;
        }
    }

    DXGI_OUTDUPL_FRAME_INFO frame_info{};
    Microsoft::WRL::ComPtr<IDXGIResource> resource;
    const bool can_replay = replay_requested_ && hdr_ && hdr_->has_snapshot();
    const UINT wait = can_replay ? 0 : static_cast<UINT>(timeout.count());
    const HRESULT hr = duplication_->AcquireNextFrame(wait, &frame_info, &resource);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        if (can_replay) {
            replay_requested_ = false;
            return convert_sc_rgb(destination, dest, content_width, content_height);
        }
        // ★★ The desktop did not change within the timeout. Nothing is wrong:
        // the duplication is alive, the output exists, and there is simply no
        // new image - which is what an idle screen looks like to DXGI. Report it
        // separately so the caller does not treat a still picture as a broken
        // capture. See the header for the measurements behind this.
        no_frame = true;
        return false;
    }
    if (FAILED(hr)) {
        // Access lost, access denied, unsupported and session-disconnected all
        // mean "reset duplication and try again next frame". A UAC prompt
        // switches the visible input desktop to Winsta0\Winlogon; an ordinary
        // user process resumes once Windows returns to Default.
        release_output();
        last_fault_ = {"AcquireNextFrame", hr};
        return false;
    }

    DuplicationFrameRelease guard{duplication_};
    const bool ready = process_frame(destination, dest, resource.Get(), frame_info,
                                     content_width, content_height, no_frame);
    resource.Reset();
    const HRESULT released = guard.release();
    if (FAILED(released)) {
        release_output();
        if (ready || no_frame || !last_fault_.stage) last_fault_ = {"ReleaseFrame", released};
        no_frame = false;
        return false;
    }
    return ready;
}

bool DesktopCapture::process_frame(ID3D11Texture2D* destination, const D3D11_TEXTURE2D_DESC& dest,
                                   IDXGIResource* resource, const DXGI_OUTDUPL_FRAME_INFO& frame,
                                   std::uint32_t content_width, std::uint32_t content_height,
                                   bool& no_frame) {
    const bool p010 = dest.Format == DXGI_FORMAT_P010;
    const bool desktop_updated = frame.LastPresentTime.QuadPart != 0;
    const bool pointer_updated = frame.LastMouseUpdateTime.QuadPart != 0;
    const bool has_snapshot = hdr_ && hdr_->has_snapshot();
    const bool sdr_cursor = cursor_compositing_enabled_ && !p010;
    const bool use_hdr_frame_contract = extended_duplication_ || p010 || has_snapshot ||
        (!desktop_updated && hdr10_output());
    const auto remember_pointer = [&] {
        if (pointer_updated) hdr_pointer_ = frame.PointerPosition;
        if (sdr_cursor) update_acquired_cursor_shape(frame);
    };
    const auto hdr_frame_use = desktop_hdr::select_frame(desktop_updated, replay_requested_,
        sdr_cursor && (pointer_updated || frame.PointerShapeBufferSize != 0), has_snapshot);
    if (use_hdr_frame_contract && hdr_frame_use != desktop_hdr::FrameUse::fresh) {
        remember_pointer();
        if (hdr_frame_use == desktop_hdr::FrameUse::replay) {
            replay_requested_ = false;
            return convert_sc_rgb(destination, dest, content_width, content_height);
        }
        // Do not inspect or copy the driver resource on pointer-only frames,
        // especially before the first real image after a mode/output change.
        no_frame = true;
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11Texture2D> source;
    const HRESULT texture_hr = resource ? resource->QueryInterface(IID_PPV_ARGS(&source)) : E_POINTER;
    if (FAILED(texture_hr)) {
        last_fault_ = {"QueryTexture", texture_hr};
        release_output();
        return false;
    }
    D3D11_TEXTURE2D_DESC source_description{};
    source->GetDesc(&source_description);
    source_format_ = source_description.Format;
    replay_requested_ = false;
    if (source_description.Format == desktop_hdr::kScRgb) {
        remember_pointer();
        if (!desktop_updated) {
            no_frame = true;
            return false;
        }
        if (!hdr_) hdr_ = std::make_unique<desktop_hdr::Pipeline>();
        const auto saved = hdr_->remember(device_.Get(), context_.Get(), source.Get(), source_description);
        if (FAILED(saved.hr)) {
            last_fault_ = {saved.stage, saved.hr};
            return false;
        }
        return convert_sc_rgb(destination, dest, content_width, content_height);
    }
    if (hdr_) hdr_->forget();
    if (p010) {
        last_fault_ = {"HDR10SourceFormat", DXGI_ERROR_UNSUPPORTED};
        return false;
    }

    // Preserve the legacy 8-bit copy and video-processor paths.
    if (source_description.Width == content_width &&
        source_description.Height == content_height &&
        dest.Width == content_width && dest.Height == content_height &&
        source_description.Format == dest.Format) {
        context_->CopyResource(destination, source.Get());
        const HRESULT removed = device_->GetDeviceRemovedReason();
        if (FAILED(removed)) {
            last_fault_ = {"CopyResource", removed};
            return false;
        }
    } else if (!scale_texture(source.Get(), destination, source_description.Width,
                              source_description.Height, content_width, content_height,
                              source_description.Format, dest.Format)) {
        // The video processor failed to rescale this frame. Drop the cached
        // processor so the next attempt rebuilds it (this is what a resolution
        // change produces: the cached input/output size no longer matches), and
        // report a transient failure instead of throwing. Reported from real
        // use: switching from a 3440x1440 10-bit monitor to a 1920x1080 one made
        // CreateVideoProcessorInputView fail with 0x80070057, which threw and
        // killed the session.
        video_processor_.Reset();
        video_enumerator_.Reset();
        scaler_source_width_ = 0;
        scaler_source_height_ = 0;
        scaler_destination_width_ = 0;
        scaler_destination_height_ = 0;
        scaler_source_format_ = DXGI_FORMAT_UNKNOWN;
        scaler_destination_format_ = DXGI_FORMAT_UNKNOWN;
        return false;
    }

    // ★★★ 0.8.12: 光标合成。位置放在**拷贝/缩放之后**：此刻 destination 已经是本帧的
    //   桌面内容，而编码器读的就是同一张纹理 ⇒ 顺序天然正确（先桌面、再光标压在上面）。
    //
    // ★ 只在客户端明确要求时才走（见 set_cursor_compositing_enabled）：默认配置下
    //   这条路径一次都不执行，连管线都不建。
    if (cursor_compositing_enabled_ && frame.PointerPosition.Visible) {
        if (ensure_cursor_pipeline()) update_acquired_cursor_shape(frame);
        composite_cursor(context_.Get(), destination, frame.PointerPosition, content_width, content_height);
    }
    return true;
}

bool DesktopCapture::convert_sc_rgb(ID3D11Texture2D* destination, const D3D11_TEXTURE2D_DESC& dest,
                                    std::uint32_t width, std::uint32_t height) {
    const bool p010 = dest.Format == DXGI_FORMAT_P010;
    if (!p010 && dest.Format != DXGI_FORMAT_NV12 && dest.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
        last_fault_ = {"ScRGBDestinationFormat", DXGI_ERROR_UNSUPPORTED};
        return false;
    }
    const HRESULT layout = check_conversion_destination(device_.Get(), destination, dest, width, height);
    if (FAILED(layout)) {
        last_fault_ = {p010 ? "HDR10Destination" : "ScRGBDestination", layout};
        return false;
    }
    if (p010) {
        // Recheck the live output after the wait, including on a cached replay.
        const HRESULT output_status = check_hdr10_output();
        if (FAILED(output_status)) {
            last_fault_ = {"HDR10Output", output_status};
            return false;
        }
    } else {
        const auto now = std::chrono::steady_clock::now();
        if (now >= next_white_refresh_) {
            if (const auto white = query_inverse_sdr_white(device_name_)) {
                inverse_sdr_white_ = *white;
                white_known_ = true;
            }
            next_white_refresh_ = now + std::chrono::seconds(2);
        }
    }
    auto status = hdr_->prepare(device_.Get(), load_d3dcompile(), p010, width, height);
    if (FAILED(status.hr)) {
        last_fault_ = {status.stage, status.hr};
        return false;
    }
    auto* intermediate = hdr_->target(p010);
    auto* commands = hdr_->commands();
    hdr_->record(p010, inverse_sdr_white_);
    if (!p010 && cursor_compositing_enabled_) {
        composite_cursor(commands, intermediate, hdr_pointer_, hdr_->source_width(), hdr_->source_height());
    }
    const bool copy = p010 || (dest.Format == DXGI_FORMAT_B8G8R8A8_UNORM &&
                              dest.Width == width && dest.Height == height);
    if (copy) {
        // P010 -> P010 is a whole-resource copy of both planes. The encoder
        // texture does not need shader/RT bind flags; never copy across formats.
        commands->CopyResource(destination, intermediate);
    }
    status = hdr_->submit(device_.Get(), context_.Get());
    if (FAILED(status.hr)) {
        last_fault_ = {status.stage, status.hr};
        return false;
    }
    // oneVPL uses a padded NV12 allocation; the existing video processor
    // writes its content rect, preserving the legacy NV12 convention.
    return copy || scale_texture(intermediate, destination, width, height, width, height,
                                 DXGI_FORMAT_B8G8R8A8_UNORM, dest.Format);
}

bool DesktopCapture::scale_texture(ID3D11Texture2D* source, ID3D11Texture2D* destination,
                                   std::uint32_t source_width, std::uint32_t source_height,
                                   std::uint32_t destination_width,
                                   std::uint32_t destination_height,
                                   DXGI_FORMAT source_format,
                                   DXGI_FORMAT destination_format) {
    if (!video_processor_ || source_width != scaler_source_width_ ||
        source_height != scaler_source_height_ ||
        destination_width != scaler_destination_width_ ||
        destination_height != scaler_destination_height_ ||
        source_format != scaler_source_format_ ||
        destination_format != scaler_destination_format_) {
        video_processor_.Reset();
        video_enumerator_.Reset();
        scaler_source_width_ = 0;
        scaler_source_height_ = 0;
        scaler_destination_width_ = 0;
        scaler_destination_height_ = 0;
        scaler_source_format_ = DXGI_FORMAT_UNKNOWN;
        scaler_destination_format_ = DXGI_FORMAT_UNKNOWN;
        D3D11_VIDEO_PROCESSOR_CONTENT_DESC description{};
        description.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
        description.InputFrameRate = {60, 1};
        description.InputWidth = source_width;
        description.InputHeight = source_height;
        description.OutputFrameRate = {60, 1};
        description.OutputWidth = destination_width;
        description.OutputHeight = destination_height;
        description.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
        if (const HRESULT hr = video_device_->CreateVideoProcessorEnumerator(&description, &video_enumerator_); FAILED(hr)) {
            last_fault_ = {"CreateVideoProcessorEnumerator", hr};
            return false;
        }
        if (const HRESULT hr = video_device_->CreateVideoProcessor(video_enumerator_.Get(), 0, &video_processor_); FAILED(hr)) {
            last_fault_ = {"CreateVideoProcessor", hr};
            video_enumerator_.Reset();
            return false;
        }
        scaler_source_width_ = source_width;
        scaler_source_height_ = source_height;
        scaler_destination_width_ = destination_width;
        scaler_destination_height_ = destination_height;
        scaler_source_format_ = source_format;
        scaler_destination_format_ = destination_format;
    }

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC input_description{};
    input_description.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> input_view;
    if (const HRESULT hr = video_device_->CreateVideoProcessorInputView(source, video_enumerator_.Get(),
                                                            &input_description, &input_view); FAILED(hr)) {
        last_fault_ = {"CreateVideoProcessorInputView", hr};
        return false;
    }

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC output_description{};
    output_description.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> output_view;
    if (const HRESULT hr = video_device_->CreateVideoProcessorOutputView(destination, video_enumerator_.Get(),
                                                             &output_description, &output_view); FAILED(hr)) {
        last_fault_ = {"CreateVideoProcessorOutputView", hr};
        return false;
    }

    RECT source_rectangle{0, 0, static_cast<LONG>(source_width), static_cast<LONG>(source_height)};
    RECT destination_rectangle{0, 0, static_cast<LONG>(destination_width),
                               static_cast<LONG>(destination_height)};
    video_context_->VideoProcessorSetStreamSourceRect(video_processor_.Get(), 0, TRUE,
                                                       &source_rectangle);
    video_context_->VideoProcessorSetStreamDestRect(video_processor_.Get(), 0, TRUE,
                                                     &destination_rectangle);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = input_view.Get();
    if (const HRESULT hr = video_context_->VideoProcessorBlt(video_processor_.Get(), output_view.Get(), 0, 1,
                                                 &stream); FAILED(hr)) {
        last_fault_ = {"VideoProcessorBlt", hr};
        video_processor_.Reset();
        video_enumerator_.Reset();
        return false;
    }
    return true;
}

bool DesktopCapture::ensure_cursor_pipeline() {
    if (cursor_vertex_shader_ && cursor_pixel_shader_ && cursor_input_layout_ &&
        cursor_vertices_ && cursor_sampler_ && cursor_blend_) {
        return true;
    }
    // 建不起来就别每帧重试：这一次会话里放弃画光标，画面照旧。
    // 宁可少一个光标，也不能让捕获路径卡在一个永远失败的初始化上。
    if (cursor_pipeline_failed_) return false;

    const D3DCompileFn compile = load_d3dcompile();
    if (!compile) {
        cursor_pipeline_failed_ = true;
        return false;
    }

    const auto compile_shader = [&](const char* entry_point, const char* target,
                                    ID3DBlob** code) {
        Microsoft::WRL::ComPtr<ID3DBlob> errors;
        return SUCCEEDED(compile(kCursorShaderSource, sizeof(kCursorShaderSource) - 1, "cursor",
                                 nullptr, nullptr, entry_point, target, 0, 0, code, &errors));
    };

    Microsoft::WRL::ComPtr<ID3DBlob> vertex_blob;
    Microsoft::WRL::ComPtr<ID3DBlob> pixel_blob;
    if (!compile_shader("VSMain", "vs_4_0", &vertex_blob) ||
        !compile_shader("PSMain", "ps_4_0", &pixel_blob)) {
        cursor_pipeline_failed_ = true;
        return false;
    }

    const D3D11_INPUT_ELEMENT_DESC elements[2] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 2 * sizeof(float),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(device_->CreateVertexShader(vertex_blob->GetBufferPointer(),
                                           vertex_blob->GetBufferSize(), nullptr,
                                           &cursor_vertex_shader_)) ||
        FAILED(device_->CreatePixelShader(pixel_blob->GetBufferPointer(),
                                          pixel_blob->GetBufferSize(), nullptr,
                                          &cursor_pixel_shader_)) ||
        FAILED(device_->CreateInputLayout(elements, 2, vertex_blob->GetBufferPointer(),
                                          vertex_blob->GetBufferSize(),
                                          &cursor_input_layout_))) {
        cursor_pipeline_failed_ = true;
        return false;
    }

    // 两个三角形 × 4 个 float（x, y, u, v）。每帧只改数值不改布局 ⇒ dynamic + WriteDiscard。
    D3D11_BUFFER_DESC buffer_description{};
    buffer_description.ByteWidth = 6 * 4 * sizeof(float);
    buffer_description.Usage = D3D11_USAGE_DYNAMIC;
    buffer_description.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    buffer_description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&buffer_description, nullptr, &cursor_vertices_))) {
        cursor_pipeline_failed_ = true;
        return false;
    }

    D3D11_SAMPLER_DESC sampler_description{};
    // ★ POINT 而不是 LINEAR：光标是像素画，插值会让它糊掉 —— 而且用户要看的就是
    //   系统那个光标原样。
    sampler_description.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler_description.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_description.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_description.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_description.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler_description.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&sampler_description, &cursor_sampler_))) {
        cursor_pipeline_failed_ = true;
        return false;
    }

    // ★★ 预乘 alpha：DXGI 给的光标位图是 **premultiplied** BGRA ⇒ 源因子必须是 ONE。
    //    用 SRC_ALPHA 会把半透明的边缘再乘一次 alpha（边缘发黑），而这种偏差在
    //    "跟系统光标一模一样"这个要求下是最容易被看出来的。
    D3D11_BLEND_DESC blend_description{};
    blend_description.RenderTarget[0].BlendEnable = TRUE;
    blend_description.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    blend_description.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blend_description.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend_description.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blend_description.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blend_description.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend_description.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device_->CreateBlendState(&blend_description, &cursor_blend_))) {
        cursor_pipeline_failed_ = true;
        return false;
    }
    return true;
}

void DesktopCapture::update_cursor_shape(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& shape,
                                         const void* pixels, std::uint32_t byte_count) {
    if (!pixels || shape.Width == 0 || shape.Height == 0 || byte_count == 0) return;
    if (!ensure_cursor_pipeline()) return;

    const std::uint32_t width = shape.Width;
    const std::uint32_t height = shape.Height;
    const auto* source = static_cast<const std::uint8_t*>(pixels);
    std::vector<std::uint32_t> converted(static_cast<std::size_t>(width) * height, 0u);

    if (shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
        // 已经是预乘 BGRA ⇒ 一个像素原样搬一个 uint32。★ 行 pitch 用 DXGI 给的值，
        // 不假设它等于 width*4（驱动可以按对齐后的 pitch 给）。
        if (byte_count < static_cast<std::uint64_t>(shape.Pitch) * height) return;
        for (std::uint32_t y = 0; y < height; ++y) {
            std::memcpy(converted.data() + static_cast<std::size_t>(y) * width,
                        source + static_cast<std::size_t>(y) * shape.Pitch,
                        static_cast<std::size_t>(width) * 4);
        }
        // 直接上传，不再走下面的"预乘归一化"。
        if (!cursor_texture_ || cursor_width_ != width || cursor_height_ != height) {
            cursor_texture_.Reset();
            cursor_texture_view_.Reset();
            D3D11_TEXTURE2D_DESC description{};
            description.Width = width;
            description.Height = height;
            description.MipLevels = 1;
            description.ArraySize = 1;
            description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            description.SampleDesc.Count = 1;
            description.Usage = D3D11_USAGE_DEFAULT;
            description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device_->CreateTexture2D(&description, nullptr, &cursor_texture_))) return;
            if (FAILED(device_->CreateShaderResourceView(cursor_texture_.Get(), nullptr,
                                                         &cursor_texture_view_))) {
                cursor_texture_.Reset();
                return;
            }
            cursor_width_ = width;
            cursor_height_ = height;
        }
        context_->UpdateSubresource(cursor_texture_.Get(), 0, nullptr, converted.data(),
                                    width * 4, 0);
        cursor_hotspot_x_ = shape.HotSpot.x;
        cursor_hotspot_y_ = shape.HotSpot.y;
        return;
    }

    if (shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) {
        // ★ 这个格式的 alpha 通道**不是**不透明度，而是一个掩码（0 或 255）。
        //   ⇒ 归一化成"非零即不透明"的预乘 BGRA。原样传下去的话，0x00FFFFFF 这类像素
        //   会在 ONE/INV_SRC_ALPHA 下被当成完全透明而整块消失。
        if (byte_count < static_cast<std::uint64_t>(shape.Pitch) * height) return;
        for (std::uint32_t y = 0; y < height; ++y) {
            const auto* row = reinterpret_cast<const std::uint32_t*>(
                source + static_cast<std::size_t>(y) * shape.Pitch);
            for (std::uint32_t x = 0; x < width; ++x) {
                const std::uint32_t pixel = row[x];
                converted[static_cast<std::size_t>(y) * width + x] =
                    (pixel & 0xff000000u) != 0 ? (pixel | 0xff000000u) : 0u;
            }
        }
    } else if (shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME) {
        // ★★ 1bpp：缓冲里是**两个**掩码 —— 上半 AND、下半 XOR，各 shape.Height 行。
        //   所以缓冲总高是图像高度的两倍，而 shape.Pitch 是**每个掩码**的行字节数
        //   （对 1bpp 来说是一行宽度的 1/8，向上取整后由驱动给出）。
        //
        //   GDI 的老规矩：AND=1,XOR=0 → 透明；AND=0,XOR=0 → 黑；AND=0,XOR=1 → 白；
        //   AND=1,XOR=1 → 反色。★ 最后一条在这里退化成白 —— GPU 侧拿不到桌面像素去取反，
        //   而"反色光标"本来也只在极少见的单色主题下出现。**这一条没有真机验证过。**
        const std::size_t mask_bytes = static_cast<std::size_t>(shape.Pitch) * height;
        if (byte_count < mask_bytes * 2) return;
        for (std::uint32_t y = 0; y < height; ++y) {
            const std::uint8_t* and_row = source + static_cast<std::size_t>(y) * shape.Pitch;
            const std::uint8_t* xor_row = and_row + mask_bytes;
            for (std::uint32_t x = 0; x < width; ++x) {
                const auto bit = static_cast<std::uint8_t>(0x80u >> (x % 8));
                const bool and_set = (and_row[x / 8] & bit) != 0;
                const bool xor_set = (xor_row[x / 8] & bit) != 0;
                std::uint32_t value = 0u;
                if (!and_set) value = xor_set ? 0xffffffffu : 0xff000000u;
                converted[static_cast<std::size_t>(y) * width + x] = value;
            }
        }
    } else {
        return;   // 不认识的类型：宁可不画，也不画错
    }

    if (!cursor_texture_ || cursor_width_ != width || cursor_height_ != height) {
        cursor_texture_.Reset();
        cursor_texture_view_.Reset();
        D3D11_TEXTURE2D_DESC description{};
        description.Width = width;
        description.Height = height;
        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_DEFAULT;
        description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device_->CreateTexture2D(&description, nullptr, &cursor_texture_))) return;
        if (FAILED(device_->CreateShaderResourceView(cursor_texture_.Get(), nullptr,
                                                     &cursor_texture_view_))) {
            cursor_texture_.Reset();
            return;
        }
        cursor_width_ = width;
        cursor_height_ = height;
    }
    context_->UpdateSubresource(cursor_texture_.Get(), 0, nullptr, converted.data(), width * 4, 0);
    cursor_hotspot_x_ = shape.HotSpot.x;
    cursor_hotspot_y_ = shape.HotSpot.y;
}

void DesktopCapture::update_acquired_cursor_shape(const DXGI_OUTDUPL_FRAME_INFO& frame) {
    // ★★ 形状**只在变化的那一帧**才取：`PointerShapeBufferSize` 非零就是这个信号。
    //    ⇒ 平时（光标只是移动）这里连一次 GetFramePointerShape 都不做，更不上传纹理。
    //    形状变化的时刻只有"换了光标形状"（切到文本光标、动画光标的一帧）那几次。
    if (frame.PointerShapeBufferSize > 0) {
        cursor_shape_buffer_.resize(frame.PointerShapeBufferSize);
        DXGI_OUTDUPL_POINTER_SHAPE_INFO shape{};
        UINT required = 0;
        if (SUCCEEDED(duplication_->GetFramePointerShape(
                frame.PointerShapeBufferSize, cursor_shape_buffer_.data(), &required, &shape))) {
            update_cursor_shape(shape, cursor_shape_buffer_.data(), required);
        }
    }
}

void DesktopCapture::composite_cursor(ID3D11DeviceContext* draw, ID3D11Texture2D* destination,
                                      const DXGI_OUTDUPL_POINTER_POSITION& pointer,
                                      std::uint32_t content_width, std::uint32_t content_height) {
    if (!destination || content_width < 2 || content_height < 2 || !pointer.Visible) return;
    if (!ensure_cursor_pipeline()) return;
    if (!cursor_texture_view_ || cursor_width_ == 0 || cursor_height_ == 0) return;

    D3D11_TEXTURE2D_DESC destination_description{};
    destination->GetDesc(&destination_description);
    if (destination_description.Width < 2 || destination_description.Height < 2) return;

    // ★ 输出坐标 → destination 像素。缩放（客户端的 scale_percent < 100）在这里体现：
    //   PointerPosition 是相对**捕获输出**的，而 destination 可能被编码器缩过。
    const float scale_x = static_cast<float>(destination_description.Width) /
                          static_cast<float>(content_width);
    const float scale_y = static_cast<float>(destination_description.Height) /
                          static_cast<float>(content_height);
    const float left =
        (static_cast<float>(pointer.Position.x) - static_cast<float>(cursor_hotspot_x_)) *
        scale_x;
    const float top =
        (static_cast<float>(pointer.Position.y) - static_cast<float>(cursor_hotspot_y_)) *
        scale_y;
    const float width = static_cast<float>(cursor_width_) * scale_x;
    const float height = static_cast<float>(cursor_height_) * scale_y;

    const float view_width = static_cast<float>(destination_description.Width);
    const float view_height = static_cast<float>(destination_description.Height);
    // 裁剪空间：x ∈ [-1,1]、y 反过来（D3D 的 NDC 是 y 向上）。
    const float x0 = (left / view_width) * 2.0f - 1.0f;
    const float y0 = 1.0f - (top / view_height) * 2.0f;
    const float x1 = ((left + width) / view_width) * 2.0f - 1.0f;
    const float y1 = 1.0f - ((top + height) / view_height) * 2.0f;
    const float vertices[6][4] = {
        {x0, y0, 0.0f, 0.0f}, {x1, y0, 1.0f, 0.0f}, {x0, y1, 0.0f, 1.0f},
        {x1, y0, 1.0f, 0.0f}, {x1, y1, 1.0f, 1.0f}, {x0, y1, 0.0f, 1.0f},
    };

    // RTV 缓存：destination 是编码器的输入纹理，一个会话里通常是同一张 ⇒ 只建一次。
    if (cursor_render_target_for_ != destination || !cursor_render_target_) {
        cursor_render_target_.Reset();
        cursor_render_target_for_ = nullptr;
        if (FAILED(device_->CreateRenderTargetView(destination, nullptr, &cursor_render_target_))) {
            return;
        }
        cursor_render_target_for_ = destination;
    }

    const UINT stride = 4 * sizeof(float);
    const UINT offset = 0;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(draw->Map(cursor_vertices_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        return;
    }
    std::memcpy(mapped.pData, vertices, sizeof(vertices));
    draw->Unmap(cursor_vertices_.Get(), 0);

    D3D11_VIEWPORT viewport{};
    viewport.Width = view_width;
    viewport.Height = view_height;
    viewport.MaxDepth = 1.0f;

    ID3D11RenderTargetView* targets[1] = {cursor_render_target_.Get()};
    draw->OMSetRenderTargets(1, targets, nullptr);
    draw->RSSetViewports(1, &viewport);
    draw->IASetInputLayout(cursor_input_layout_.Get());
    draw->IASetVertexBuffers(0, 1, cursor_vertices_.GetAddressOf(), &stride, &offset);
    draw->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    draw->VSSetShader(cursor_vertex_shader_.Get(), nullptr, 0);
    draw->PSSetShader(cursor_pixel_shader_.Get(), nullptr, 0);
    draw->PSSetShaderResources(0, 1, cursor_texture_view_.GetAddressOf());
    draw->PSSetSamplers(0, 1, cursor_sampler_.GetAddressOf());
    const float blend_factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    draw->OMSetBlendState(cursor_blend_.Get(), blend_factor, 0xffffffffu);
    draw->Draw(6, 0);

    // ★★ 用完就清。D3D11 的 state 是 **context 级**的，而这些绑定绝不能留给下一次
    //    acquire 里的 VideoProcessorBlt —— 那个调用有自己的 output view，与一张仍然
    //    绑着的 RTV 打架不是我们想调试的东西（而且它不会报错，只会行为诡异）。
    ID3D11RenderTargetView* no_targets[1] = {nullptr};
    draw->OMSetRenderTargets(1, no_targets, nullptr);
    draw->OMSetBlendState(nullptr, blend_factor, 0xffffffffu);
    ID3D11ShaderResourceView* no_resources[1] = {nullptr};
    draw->PSSetShaderResources(0, 1, no_resources);
    draw->PSSetShader(nullptr, nullptr, 0);
    draw->VSSetShader(nullptr, nullptr, 0);
    draw->IASetInputLayout(nullptr);
}

} // namespace remoe

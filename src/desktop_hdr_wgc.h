#pragma once

// Optional FP16 monitor capture, never used for a legacy or SDR request.
// The caller owns the capture thread; callbacks only signal a shared event.
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <d3d11.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <utility>

namespace remoe::desktop_hdr {
namespace wgc = winrt::Windows::Graphics::Capture;
namespace dx = winrt::Windows::Graphics::DirectX;

class MonitorCapture final {
    struct Apartment {
        Apartment() {
            auto hr = RoInitialize(RO_INIT_MULTITHREADED);
            if (hr == RPC_E_CHANGED_MODE) hr = RoInitialize(RO_INIT_SINGLETHREADED);
            winrt::check_hresult(hr);
        }
        ~Apartment() { RoUninitialize(); }
    } apartment_;
    struct Signal {
        winrt::handle ready{winrt::check_pointer(CreateEventW(nullptr, FALSE, FALSE, nullptr))};
        std::atomic<bool> closed{false};
    };
    std::shared_ptr<Signal> signal_ = std::make_shared<Signal>();
    wgc::GraphicsCaptureItem item_{nullptr};
    wgc::Direct3D11CaptureFramePool pool_{nullptr};
    wgc::GraphicsCaptureSession session_{nullptr};
    winrt::Windows::Graphics::SizeInt32 size_{};
public:
    MonitorCapture(const MonitorCapture&) = delete;
    MonitorCapture& operator=(const MonitorCapture&) = delete;
    MonitorCapture(ID3D11Device* device, HMONITOR monitor, UINT width, UINT height) {
        if (!wgc::GraphicsCaptureSession::IsSupported()) throw winrt::hresult_error(E_NOTIMPL);
        auto access = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        winrt::check_hresult(access->CreateForMonitor(monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(),
                                                       winrt::put_abi(item_)));
        size_ = item_.Size();
        if (size_.Width != static_cast<int>(width) || size_.Height != static_cast<int>(height))
            throw winrt::hresult_error(DXGI_ERROR_ACCESS_LOST);
        winrt::com_ptr<IDXGIDevice> dxgi;
        winrt::check_hresult(device->QueryInterface(IID_PPV_ARGS(dxgi.put())));
        winrt::com_ptr<IInspectable> inspectable;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), inspectable.put()));
        auto direct = inspectable.as<dx::Direct3D11::IDirect3DDevice>();
        pool_ = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(direct,
            dx::DirectXPixelFormat::R16G16B16A16Float, 2, size_);
        session_ = pool_.CreateCaptureSession(item_);
        session_.IsCursorCaptureEnabled(false); // app draws the virtual cursor
        // Deliberately leave the system capture indicator and access policy alone.
        item_.Closed([event = signal_](auto&&, auto&&) {
            event->closed = true;
            SetEvent(event->ready.get());
        });
        pool_.FrameArrived([event = signal_](auto&&, auto&&) { SetEvent(event->ready.get()); });
        session_.StartCapture();
    }
    ~MonitorCapture() {
        try { if (session_) session_.Close(); } catch (...) {}
        try { if (pool_) pool_.Close(); } catch (...) {}
    }

    // Copy on the original D3D11 thread before releasing the pool frame.
    template<class Consume> bool next(std::chrono::milliseconds wait, Consume consume) {
        if (signal_->closed) throw winrt::hresult_error(DXGI_ERROR_ACCESS_LOST);
        auto frame = pool_.TryGetNextFrame();
        if (!frame) {
            const auto result = WaitForSingleObject(signal_->ready.get(), static_cast<DWORD>(wait.count()));
            if (result == WAIT_FAILED) winrt::throw_last_error();
            if (signal_->closed) throw winrt::hresult_error(DXGI_ERROR_ACCESS_LOST);
            frame = pool_.TryGetNextFrame();
            if (!frame) return false;
        }
        const auto size = frame.ContentSize();
        if (size.Width != size_.Width || size.Height != size_.Height)
            throw winrt::hresult_error(DXGI_ERROR_ACCESS_LOST);
        using Access = ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;
        auto access = frame.Surface().as<Access>();
        winrt::com_ptr<ID3D11Texture2D> texture;
        winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(texture.put())));
        consume(texture.get());
        frame.Close();
        return true;
    }
};
} // namespace remoe::desktop_hdr

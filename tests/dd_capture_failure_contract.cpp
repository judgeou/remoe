// Proves DesktopCapture::acquire() reports a transient failure by returning
// false rather than throwing.
//
// The DD host (remoe_host.exe) used to die whenever the display topology
// changed. Turning off the 10-bit monitor produced
//   IDXGIOutput1::DuplicateOutput after desktop switch failed, HRESULT=0x80004005
// and switching from a 3440x1440 output to a 1920x1080 one produced
//   CreateVideoProcessorInputView(capture scaler) failed, HRESULT=0x80070057
// Both were thrown from desktop_capture.cpp, escaped the session loop (which
// only tested the boolean return value) and aborted the session. The capture
// log recorded "session aborted by unhandled exception" and the phone dropped.
//
// The contract now is: acquire() returns false for any recoverable capture
// failure, and only throws for a programming error reachable at construction
// (an out-of-range output index, a null device). The shared capture-recovery
// block in the session loop then backs off and rebuilds, keeping the session
// alive - the same behaviour the GDI host already had.
//
// A test-only friend releases the output without depending on the class layout.
#include "desktop_capture.h"
#include "desktop_hdr.h"

#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace remoe {
struct DesktopCaptureFailureTest {
    static void invalidate_output(DesktopCapture& capture) {
        capture.release_output();
        capture.output_.Reset();
    }
};
} // namespace remoe

namespace {
int failures = 0;

void check(bool condition, const char* what) {
    std::printf("  [%s] %s\n", condition ? "PASS" : "FAIL", what);
    std::fflush(stdout);
    if (!condition) ++failures;
}

void check_hdr_policy() {
    using namespace remoe::desktop_hdr;
    DXGI_OUTPUT_DESC1 output{};
    output.AttachedToDesktop = TRUE;
    output.Monitor = reinterpret_cast<HMONITOR>(static_cast<ULONG_PTR>(1));
    output.BitsPerColor = 10;
    output.ColorSpace = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    check(is_hdr10_output(output), "active attached 10-bit BT.2020/PQ is eligible");
    output.BitsPerColor = 8;
    check(!is_hdr10_output(output), "8-bit output is not HDR10");
    output.BitsPerColor = 10;
    output.ColorSpace = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
    check(!is_hdr10_output(output), "10-bit SDR is not HDR10");
    output.ColorSpace = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
    output.AttachedToDesktop = FALSE;
    check(!is_hdr10_output(output), "detached HDR output is not eligible");
    check(select_frame(false, false, true, false) == FrameUse::idle,
          "pointer-only DXGI update cannot bootstrap a desktop snapshot");
    check(select_frame(false, true, false, false) == FrameUse::idle,
          "even an explicit redraw requires a real snapshot");
    check(select_frame(false, false, false, true) == FrameUse::idle,
          "a quiet desktop never replays spontaneously");
    check(select_frame(false, true, false, true) == FrameUse::replay &&
          select_frame(false, false, true, true) == FrameUse::replay,
          "explicit replay or opt-in cursor redraw can use the cached image");
    check(select_frame(true, true, true, true) == FrameUse::fresh,
          "fresh desktop pixels take priority over replay");
}

void check_synthetic_sc_rgb(remoe::DesktopCapture& capture) {
    using Microsoft::WRL::ComPtr;
    using namespace remoe::desktop_hdr;
    auto* device = capture.device();
    auto* context = capture.context();
    const auto okay = [](Status status) {
        if (SUCCEEDED(status.hr)) return true;
        std::printf("  %s: HRESULT=0x%08lX\n", status.stage, static_cast<unsigned long>(status.hr));
        return false;
    };
    const auto module = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto compile = module ? reinterpret_cast<CompileFn>(GetProcAddress(module, "D3DCompile")) : nullptr;
    check(compile != nullptr, "system runtime shader compiler is available");
    if (!compile) return;

    constexpr std::uint16_t z = 0, one = 0x3c00, two = 0x4000, four = 0x4400;
    constexpr UINT w = 16, h = 16;
    constexpr std::uint16_t pixels[h][w][4] = {{
        {z,z,z,one}, {one,one,one,one}, {two,two,two,one}, {four,four,four,one}, {one,z,z,one}, {z,z,one,one},
    }, {
        {z,z,z,one}, {one,one,one,one}, {two,two,two,one}, {four,four,four,one}, {z,z,z,one}, {z,one,z,one},
    }};
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = kScRgb;
    const D3D11_SUBRESOURCE_DATA data{pixels, w * 8, 0};
    ComPtr<ID3D11Texture2D> source;
    const HRESULT created = device->CreateTexture2D(&desc, &data, &source);
    check(okay({"SyntheticSource", created}), "creates a synthetic FP16 texture with no SRV bind flag");
    if (FAILED(created)) return;

    Pipeline pipe;
    const bool remembered = okay(pipe.remember(device, context, source.Get(), desc));
    check(remembered && pipe.has_snapshot(), "copies into an independently owned FP16 snapshot");
    if (!remembered) return;
    source.Reset();
    const auto render_and_read = [&](bool p010, auto&& verify) {
        auto dst = desc;
        dst.Format = p010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_B8G8R8A8_UNORM;
        ComPtr<ID3D11Texture2D> encoded, readback;
        if (!okay({"SyntheticEncoderTexture", device->CreateTexture2D(&dst, nullptr, &encoded)})) return false;
        dst.Usage = D3D11_USAGE_STAGING;
        dst.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (!okay({"SyntheticReadback", device->CreateTexture2D(&dst, nullptr, &readback)})) return false;
        D3D11_PRIMITIVE_TOPOLOGY before{}, after{};
        context->IAGetPrimitiveTopology(&before);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
        pipe.record(p010, 0.5f);
        pipe.commands()->CopyResource(encoded.Get(), pipe.target(p010));
        const bool submitted = okay(pipe.submit(device, context));
        context->IAGetPrimitiveTopology(&after);
        context->IASetPrimitiveTopology(before);
        check(after == D3D11_PRIMITIVE_TOPOLOGY_LINELIST, "conversion preserves immediate graphics state");
        if (!submitted) return false;
        context->CopyResource(readback.Get(), encoded.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (!okay({"SyntheticReadbackMap", context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)})) return false;
        const bool matches = verify(static_cast<const std::uint8_t*>(mapped.pData), mapped.RowPitch);
        context->Unmap(readback.Get(), 0);
        return matches;
    };
    const bool sdr_ready = okay(pipe.prepare(device, compile, false, w, h));
    check(sdr_ready && render_and_read(false, [](const std::uint8_t* pixel, UINT) {
        const auto neutral = [pixel](UINT x) {
            const auto* p = pixel + x * 4;
            return p[0] == p[1] && p[1] == p[2] && p[3] == 255;
        };
        return neutral(0) && neutral(1) && neutral(2) && neutral(3) && pixel[0] == 0 &&
               pixel[4] >= 186 && pixel[4] <= 190 && pixel[8] >= 244 && pixel[8] <= 249 &&
               pixel[12] > pixel[8] && pixel[12] < 255;
    }), "SDR respects reference white and rolls off highlights");

    const auto p010 = pipe.prepare(device, compile, true, w, h);
    const std::string_view stage = p010.stage ? p010.stage : "";
    if (FAILED(p010.hr) && (stage == "HDR10RenderTexture" || stage == "HDR10QueryD3D11Device3" ||
        stage == "HDR10LumaView" || stage == "HDR10ChromaView") &&
        (p010.hr == E_INVALIDARG || p010.hr == E_NOINTERFACE ||
         p010.hr == E_NOTIMPL || p010.hr == DXGI_ERROR_UNSUPPORTED)) {
        std::printf("  [SKIP] driver cannot render both P010 planes\n");
        okay(p010);
    } else {
        check(okay(p010) && render_and_read(true, [](const std::uint8_t* bytes, UINT pitch) {
            const auto* y0 = reinterpret_cast<const std::uint16_t*>(bytes);
            const auto* y1 = reinterpret_cast<const std::uint16_t*>(bytes + pitch);
            const auto* uv = reinterpret_cast<const std::uint16_t*>(bytes + h * pitch);
            const auto code = [](std::uint16_t raw, int expected) {
                return !(raw & 63) && std::abs(static_cast<int>(raw >> 6) - expected) <= 1;
            };
            // PQ at 0, 80, 160, 320 nits; last UV pair averages red/blue/black/green.
            return y0[0] == (64 << 6) && code(y0[1], 490) && code(y0[2], 551) && code(y0[3], 615) &&
                   code(y0[4], 325) && code(y0[5], 226) && code(y1[4], 64) && code(y1[5], 450) &&
                   uv[0] == (512 << 6) && uv[1] == (512 << 6) && code(uv[4], 511) && code(uv[5], 530);
        }), "P010 limited PQ uses both correctly packed planes and centered chroma");
    }
    pipe.forget();
    check(!pipe.has_snapshot(), "invalidation discards the replay source");
}

} // namespace

int main() {
    // Unbuffered: this harness is meant to run under a test runner that may not
    // flush a crashed process's buffered stdout.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    check_hdr_policy();
    std::printf("DesktopCapture acquire() failure contract\n");

    // The setup needs an interactive output and a driver that exposes DXGI
    // duplication. Do not turn unrelated setup failures or acquire() failures
    // into skips. Report the actual cause even on a fully buffered CI runner.
    std::optional<remoe::DesktopCapture> fixture;
    try {
        fixture.emplace(0);
    } catch (const std::exception& error) {
        const std::string_view reason(error.what());
        const bool unavailable =
            reason == "display output index is out of range" ||
            reason == "Query IDXGIOutput1 failed, HRESULT=0x80004002" ||
            reason == "Query ID3D11VideoDevice failed, HRESULT=0x80004002" ||
            reason == "Query ID3D11VideoContext failed, HRESULT=0x80004002" ||
            reason == "D3D11CreateDevice failed, HRESULT=0x887A0004" ||
            reason == "IDXGIOutput1::DuplicateOutput failed, HRESULT=0x887A0004" ||
            reason == "IDXGIOutput1::DuplicateOutput failed, HRESULT=0x887A0028";
        std::fprintf(stderr, "%s: desktop capture setup: %s\n",
                     unavailable ? "SKIP" : "FAILED", error.what());
        return unavailable && failures == 0 ? 77 : 1;
    }
    auto& capture = *fixture;
    check_synthetic_sc_rgb(capture);
    std::printf("  capture constructed (%ux%u)\n", capture.width(), capture.height());

    // The destination texture the caller supplies. DesktopCapture::acquire
    // scales the captured desktop into this texture.
    D3D11_TEXTURE2D_DESC description{};
    description.Width = capture.width();
    description.Height = capture.height();
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (!capture.hdr10_output()) {
        auto p010 = description;
        p010.Width = p010.Height = 16;
        p010.Format = DXGI_FORMAT_P010;
        p010.BindFlags = 0;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> wrong_output;
        if (SUCCEEDED(capture.device()->CreateTexture2D(&p010, nullptr, &wrong_output))) {
            bool idle = true;
            const bool got = capture.acquire(wrong_output.Get(), 16, 16, std::chrono::milliseconds(0), idle);
            const auto fault = capture.last_fault();
            check(!got && !idle && fault.stage && std::string_view(fault.stage) == "HDR10Output" &&
                  FAILED(fault.status), "P010 against an unconfirmed HDR output fails even while idle");
        }
    }
    Microsoft::WRL::ComPtr<ID3D11Texture2D> destination;
    const HRESULT created = capture.device()->CreateTexture2D(&description, nullptr, &destination);
    if (FAILED(created)) {
        std::printf("  could not create the destination texture, HRESULT=0x%08lX\n",
                    static_cast<unsigned long>(created));
        std::printf("FAILED (1 failure(s))\n");
        return 1;
    }

    // Baseline: a healthy capture does not throw, and it must not look like a
    // FAILURE. Whether it yields a frame or reports no_frame depends on whether
    // anything on the desktop moved during the timeout.
    //
    // ★ Measured 2026-09-27: even the FIRST AcquireNextFrame after
    // DuplicateOutput does not hand back the current desktop image on this
    // machine - a motionless desktop times out exactly like every call after it.
    // An assertion requiring a frame here therefore fails on a quiet machine,
    // which is precisely what an earlier revision of this test did. The invariant
    // that matters is the one the session loop depends on: no frame is not an
    // error.
    bool baseline_threw = false;
    bool baseline_ok = false;
    bool baseline_no_frame = false;
    try {
        baseline_ok = capture.acquire(destination.Get(), capture.width(), capture.height(),
                                      std::chrono::milliseconds(250), baseline_no_frame);
    } catch (const std::exception& error) {
        baseline_threw = true;
        std::printf("  baseline threw unexpectedly: %s\n", error.what());
    }
    check(!baseline_threw, "healthy acquire() does not throw");
    check(baseline_ok || baseline_no_frame,
          "healthy acquire() is a frame or no-frame, never a failure");
    if (!baseline_ok) {
        std::printf("  note: nothing changed on the desktop within 250ms\n");
    }

    // Rebuild on the original output after releasing its duplication. This
    // exercises the recovery order even on machines with one monitor.
    capture.release_output();
    {
        remoe::DesktopCapture rebuilt(0);
        check(rebuilt.width() != 0 && rebuilt.height() != 0,
              "a rebuilt capture against the released output succeeds");
    }

    // The next duplication attempt must return E_FAIL, not a static frame.
    remoe::DesktopCaptureFailureTest::invalidate_output(capture);

    bool threw = false;
    bool returned_false = false;
    std::string message;
    // ★ A genuine failure must NOT be reported as no_frame. The session loop
    // backs off and rebuilds for a failure, and merely carries on for no_frame:
    // misreporting a broken duplication as "the screen is still" would retry at
    // 10Hz forever and never repair anything.
    bool failure_no_frame = true;
    try {
        returned_false = !capture.acquire(destination.Get(), capture.width(), capture.height(),
                                          std::chrono::milliseconds(250), failure_no_frame);
    } catch (const std::exception& error) {
        threw = true;
        message = error.what();
    } catch (...) {
        std::printf("  acquire() threw something that is not std::exception\n");
        ++failures;
    }

    check(!threw, "a recreate failure does not throw");
    check(returned_false, "a recreate failure returns false so recovery can run");
    check(!failure_no_frame, "a recreate failure is a failure, not no-frame");
    const auto fault = capture.last_fault();
    check(fault.stage && std::string_view(fault.stage) == "DuplicateOutput" && fault.status == E_FAIL,
          "a recreate failure preserves its operation and HRESULT");
    if (threw) {
        std::printf("  unexpected exception: %s\n", message.c_str());
    }

    std::printf("%s (%d failure(s))\n", failures == 0 ? "ALL PASS" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}

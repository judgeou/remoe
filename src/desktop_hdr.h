#pragma once

#include <d3d11_3.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <type_traits>
#include <utility>

namespace remoe::desktop_hdr {

inline constexpr DXGI_FORMAT kScRgb = DXGI_FORMAT_R16G16B16A16_FLOAT;

inline bool is_hdr10_output(const DXGI_OUTPUT_DESC1& desc) noexcept {
    return desc.AttachedToDesktop && desc.Monitor && desc.BitsPerColor >= 10 &&
           desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
}

enum class FrameUse { idle, fresh, replay };

// A pointer-only DXGI acquisition does not promise any new desktop pixels.
// Never read that acquisition as an image, and never replay without a snapshot.
inline constexpr FrameUse select_frame(bool new_desktop, bool replay_requested,
                                       bool cursor_changed, bool has_snapshot) noexcept {
    if (new_desktop) return FrameUse::fresh;
    return has_snapshot && (replay_requested || cursor_changed) ? FrameUse::replay : FrameUse::idle;
}

using CompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*,
                                   ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);

struct Status {
    const char* stage = nullptr;
    HRESULT hr = S_OK;
};

inline constexpr char kShader[] = R"(
cbuffer Constants : register(b0) { float2 invSize; float invSdrWhite; float padding; };
Texture2D<float4> desktop : register(t0);
SamplerState linearClamp : register(s0);

float4 VS(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float3 sampleLinear(float2 pixel) {
    return desktop.SampleLevel(linearClamp, pixel * invSize, 0.0).rgb;
}

float4 Sdr(float4 pos : SV_Position) : SV_Target {
    float3 rgb = max(0.0, sampleLinear(pos.xy) * invSdrWhite);
    // Preserve shadows/midtones and use one gain above the knee so highlights
    // roll off with their hue instead of whitening by per-channel clipping.
    const float knee = 0.85;
    float peak = max(rgb.r, max(rgb.g, rgb.b));
    if (peak > knee) {
        float above = peak - knee;
        rgb *= (knee + (1.0 - knee) * above / (1.0 - knee + above)) / peak;
    }
    float3 encoded = lerp(12.92 * rgb, 1.055 * pow(rgb, 1.0 / 2.4) - 0.055,
                          step(0.0031308, rgb));
    return float4(encoded, 1.0);
}

float3 pq2020(float2 pixel) {
    // Linear BT.709/scRGB -> linear BT.2020 D65. Keep negative scRGB channels
    // through the gamut matrix: they can describe valid wide-gamut colors.
    float3 rgb2020 = mul(float3x3(0.6274040, 0.3292820, 0.0433136,
                                 0.0690970, 0.9195404, 0.0113612,
                                 0.0163916, 0.0880132, 0.8955950), sampleLinear(pixel));
    // scRGB 1.0 is 80 cd/m²; ST 2084 is absolute with 10000 cd/m² at 1.0.
    const float m1 = 2610.0 / 16384.0, m2 = 2523.0 / 32.0;
    const float c1 = 3424.0 / 4096.0, c2 = 2413.0 / 128.0, c3 = 2392.0 / 128.0;
    float3 lm = pow(saturate(rgb2020 * (80.0 / 10000.0)), m1);
    return pow((c1 + c2 * lm) / (1.0 + c3 * lm), m2);
}

float luma(float3 rgb) {
    return dot(rgb, float3(0.2627, 0.6780, 0.0593));
}

uint Y(float4 pos : SV_Position) : SV_Target {
    return ((uint)floor(64.0 + 876.0 * saturate(luma(pq2020(pos.xy))) + 0.5)) << 6;
}

uint2 UV(float4 pos : SV_Position) : SV_Target {
    // A UV sample is centered on a 2x2 luma block. The BT.2020 NCL transform
    // is linear in *PQ-encoded* RGB, so average PQ values before the transform.
    float2 center = 2.0 * pos.xy;
    float3 rgb = 0.25 * (pq2020(center + float2(-0.5, -0.5)) +
                         pq2020(center + float2( 0.5, -0.5)) +
                         pq2020(center + float2(-0.5,  0.5)) +
                         pq2020(center + float2( 0.5,  0.5)));
    float y = luma(rgb);
    float2 cbcr = float2((rgb.b - y) / 1.8814, (rgb.r - y) / 1.4746);
    return ((uint2)floor(64.0 + 896.0 * saturate(cbcr + 0.5) + 0.5)) << 6;
}
)";

class Pipeline {
    template <class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    struct Target {
        UINT width = 0, height = 0;
        Ptr<ID3D11Texture2D> texture;
        Ptr<ID3D11RenderTargetView> main;
        Ptr<ID3D11RenderTargetView1> y, uv;
    };

public:
    [[nodiscard]] bool has_snapshot() const noexcept { return snapshot_.Get() != nullptr; }
    [[nodiscard]] UINT source_width() const noexcept { return source_width_; }
    [[nodiscard]] UINT source_height() const noexcept { return source_height_; }
    void forget() noexcept {
        source_srv_.Reset();
        snapshot_.Reset();
        source_width_ = source_height_ = 0;
    }

    // The duplication surface ceases to be usable after ReleaseFrame and can
    // lack SRV bind flags. Copy it while still held, into our own sampleable texture.
    Status remember(ID3D11Device* device, ID3D11DeviceContext* immediate,
                    ID3D11Texture2D* source, const D3D11_TEXTURE2D_DESC& desc) {
        if (desc.Format != kScRgb || desc.ArraySize != 1 || desc.MipLevels != 1 ||
            desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality != 0 ||
            desc.Width == 0 || desc.Height == 0) {
            forget();
            return {"ScRGBSourceLayout", E_INVALIDARG};
        }
        if (!snapshot_ || desc.Width != source_width_ || desc.Height != source_height_) {
            forget();
            D3D11_TEXTURE2D_DESC owned = texture_desc(desc.Width, desc.Height, kScRgb,
                                                     D3D11_BIND_SHADER_RESOURCE);
            HRESULT hr = device->CreateTexture2D(&owned, nullptr, &snapshot_);
            if (FAILED(hr)) return {"ScRGBSnapshotTexture", hr};
            hr = device->CreateShaderResourceView(snapshot_.Get(), nullptr, &source_srv_);
            if (FAILED(hr)) {
                forget();
                return {"ScRGBSnapshotView", hr};
            }
            source_width_ = owned.Width;
            source_height_ = owned.Height;
        }
        immediate->CopyResource(snapshot_.Get(), source);
        if (const HRESULT hr = device->GetDeviceRemovedReason(); FAILED(hr)) {
            forget();
            return {"ScRGBSnapshotCopy", hr};
        }
        return {};
    }

    Status prepare(ID3D11Device* device, CompileFn compile, bool p010, UINT width, UINT height) {
        if (!compile) return {"ScRGBShaderCompiler", HRESULT_FROM_WIN32(ERROR_MOD_NOT_FOUND)};
        if (!commands_) {
            HRESULT hr = compile_shader(compile, "VS", "vs_4_0", *device, vertex_);
            if (FAILED(hr)) return {"ScRGBVertexShader", hr};
            D3D11_SAMPLER_DESC sampler{};
            sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
            sampler.MaxLOD = D3D11_FLOAT32_MAX;
            hr = device->CreateSamplerState(&sampler, sampler_.ReleaseAndGetAddressOf());
            if (FAILED(hr)) return {"ScRGBSampler", hr};
            D3D11_BUFFER_DESC buffer{};
            buffer.ByteWidth = 16;
            buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            hr = device->CreateBuffer(&buffer, nullptr, constants_.ReleaseAndGetAddressOf());
            if (FAILED(hr)) return {"ScRGBConstants", hr};
            hr = device->CreateDeferredContext(0, &commands_);
            if (FAILED(hr)) return {"ScRGBDeferredContext", hr};
        }
        if (!p010 && !sdr_shader_) {
            const HRESULT hr = compile_shader(compile, "Sdr", "ps_4_0", *device, sdr_shader_);
            if (FAILED(hr)) return {"ScRGBSdrShader", hr};
        }
        if (p010 && !y_shader_) {
            const HRESULT hr = compile_shader(compile, "Y", "ps_4_0", *device, y_shader_);
            if (FAILED(hr)) return {"HDR10LumaShader", hr};
        }
        if (p010 && !uv_shader_) {
            const HRESULT hr = compile_shader(compile, "UV", "ps_4_0", *device, uv_shader_);
            if (FAILED(hr)) return {"HDR10ChromaShader", hr};
        }
        return prepare_target(device, p010, width, height);
    }

    [[nodiscard]] ID3D11Texture2D* target(bool p010) const noexcept {
        return (p010 ? p010_ : sdr_).texture.Get();
    }
    [[nodiscard]] ID3D11DeviceContext* commands() const noexcept { return commands_.Get(); }

    // prepare and remember must have succeeded. Record into a context with
    // independent graphics state, then execute with immediate state restored.
    void record(bool p010, float inverse_sdr_white) {
        const auto& dst = p010 ? p010_ : sdr_;
        const float constants[4] = {1.0f / dst.width, 1.0f / dst.height, inverse_sdr_white, 0.0f};
        commands_->UpdateSubresource(constants_.Get(), 0, nullptr, constants, 0, 0);
        commands_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        commands_->VSSetShader(vertex_.Get(), nullptr, 0);
        commands_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
        commands_->PSSetShaderResources(0, 1, source_srv_.GetAddressOf());
        commands_->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
        if (p010) {
            draw(dst.y.Get(), y_shader_.Get(), dst.width, dst.height);
            draw(dst.uv.Get(), uv_shader_.Get(), dst.width / 2, dst.height / 2);
        } else {
            draw(dst.main.Get(), sdr_shader_.Get(), dst.width, dst.height);
        }
        commands_->OMSetRenderTargets(0, nullptr, nullptr);
        ID3D11ShaderResourceView* no_view = nullptr;
        commands_->PSSetShaderResources(0, 1, &no_view);
    }

    Status submit(ID3D11Device* device, ID3D11DeviceContext* immediate) {
        Ptr<ID3D11CommandList> command_list;
        const HRESULT hr = commands_->FinishCommandList(FALSE, &command_list);
        if (FAILED(hr)) {
            commands_.Reset();
            return {"ScRGBFinishCommandList", hr};
        }
        immediate->ExecuteCommandList(command_list.Get(), TRUE);
        const HRESULT device_hr = device->GetDeviceRemovedReason();
        return FAILED(device_hr) ? Status{"ScRGBExecuteCommandList", device_hr} : Status{};
    }

private:
    static D3D11_TEXTURE2D_DESC texture_desc(UINT width, UINT height, DXGI_FORMAT format, UINT bind) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = format;
        desc.BindFlags = bind;
        return desc;
    }

    template <class Shader>
    static HRESULT compile_shader(CompileFn compile, const char* entry, const char* profile,
                                  ID3D11Device& device, Ptr<Shader>& shader) {
        Ptr<ID3DBlob> code;
        HRESULT hr = compile(kShader, sizeof(kShader) - 1, "desktop scRGB", nullptr, nullptr,
                             entry, profile, 0, 0, &code, nullptr);
        if (FAILED(hr)) return hr;
        if constexpr (std::is_same_v<Shader, ID3D11VertexShader>) {
            return device.CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(),
                                             nullptr, shader.ReleaseAndGetAddressOf());
        } else {
            return device.CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(),
                                            nullptr, shader.ReleaseAndGetAddressOf());
        }
    }

    Status prepare_target(ID3D11Device* device, bool p010, UINT width, UINT height) {
        auto& current = p010 ? p010_ : sdr_;
        if (current.texture && current.width == width && current.height == height) return {};
        if (!width || !height || (p010 && ((width | height) & 1)))
            return {p010 ? "HDR10Dimensions" : "ScRGBDimensions", E_INVALIDARG};

        Target next;
        auto desc = texture_desc(width, height, p010 ? DXGI_FORMAT_P010 : DXGI_FORMAT_B8G8R8A8_UNORM,
                                 D3D11_BIND_RENDER_TARGET);
        HRESULT hr = device->CreateTexture2D(&desc, nullptr, &next.texture);
        if (FAILED(hr)) return {p010 ? "HDR10RenderTexture" : "ScRGBSdrTexture", hr};
        if (p010) {
            Ptr<ID3D11Device3> planes;
            hr = device->QueryInterface(IID_PPV_ARGS(&planes));
            if (FAILED(hr)) return {"HDR10QueryD3D11Device3", hr};
            D3D11_RENDER_TARGET_VIEW_DESC1 view{};
            view.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            view.Format = DXGI_FORMAT_R16_UINT;
            hr = planes->CreateRenderTargetView1(next.texture.Get(), &view, &next.y);
            if (FAILED(hr)) return {"HDR10LumaView", hr};
            view.Format = DXGI_FORMAT_R16G16_UINT;
            view.Texture2D.PlaneSlice = 1;
            hr = planes->CreateRenderTargetView1(next.texture.Get(), &view, &next.uv);
            if (FAILED(hr)) return {"HDR10ChromaView", hr};
        } else {
            hr = device->CreateRenderTargetView(next.texture.Get(), nullptr, &next.main);
            if (FAILED(hr)) return {"ScRGBSdrView", hr};
        }
        next.width = width;
        next.height = height;
        current = std::move(next);
        return {};
    }

    void draw(ID3D11RenderTargetView* view, ID3D11PixelShader* shader, UINT width, UINT height) {
        const D3D11_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(width),
                                     static_cast<float>(height), 0.0f, 1.0f};
        commands_->RSSetViewports(1, &viewport);
        commands_->OMSetRenderTargets(1, &view, nullptr);
        commands_->PSSetShader(shader, nullptr, 0);
        commands_->Draw(3, 0);
    }

    Ptr<ID3D11Texture2D> snapshot_;
    Ptr<ID3D11ShaderResourceView> source_srv_;
    UINT source_width_ = 0, source_height_ = 0;
    Ptr<ID3D11DeviceContext> commands_;
    Ptr<ID3D11VertexShader> vertex_;
    Ptr<ID3D11PixelShader> sdr_shader_, y_shader_, uv_shader_;
    Ptr<ID3D11SamplerState> sampler_;
    Ptr<ID3D11Buffer> constants_;
    Target sdr_, p010_;
};

} // namespace remoe::desktop_hdr

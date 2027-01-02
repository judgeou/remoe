// No display capture required: upload synthetic limited-range P010 and copy it
// into the actual NVENC input texture. An optional output prefix writes .obu
// and/or .hevc elementary streams for independent ffprobe inspection.
#include "video_encoder.h"

#include "NvEncoder/NvEncoderD3D11.h"
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
using remoe::VideoCodec;
constexpr UINT kWidth = 320;
constexpr UINT kHeight = 180;
constexpr UINT kFps = 30;
constexpr UINT kBitrate = 4'000'000;

void require(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

ComPtr<ID3D11Device> find_nvidia_device() {
    ComPtr<IDXGIFactory1> factory;
    require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))),
            "CreateDXGIFactory1 failed");
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        const HRESULT result = factory->EnumAdapters1(i, adapter.GetAddressOf());
        if (result == DXGI_ERROR_NOT_FOUND) return {};
        require(SUCCEEDED(result), "EnumAdapters1 failed");
        DXGI_ADAPTER_DESC1 desc{};
        require(SUCCEEDED(adapter->GetDesc1(&desc)), "GetDesc1 failed");
        if (desc.VendorId != 0x10de || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        ComPtr<ID3D11Device> device;
        require(SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                           D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                           D3D11_SDK_VERSION, device.GetAddressOf(), nullptr, nullptr)),
                "D3D11CreateDevice failed on NVIDIA adapter");
        return device;
    }
}

class CapabilityProbe final : public NvEncoderD3D11 {
public:
    explicit CapabilityProbe(ID3D11Device* device)
        : NvEncoderD3D11(device, kWidth, kHeight, NV_ENC_BUFFER_FORMAT_ARGB, 0) {}

    bool hdr10(GUID codec) {
        // Only skip on missing capability, not on encoder configuration or texture failures.
        std::uint32_t size = 0;
        NVENC_API_CALL(m_nvenc.nvEncGetEncodeGUIDCount(m_hEncoder, &size));
        if (!size) return false;
        std::vector<GUID> codecs(size);
        std::uint32_t count = 0;
        NVENC_API_CALL(m_nvenc.nvEncGetEncodeGUIDs(m_hEncoder, codecs.data(), size, &count));
        require(count <= size, "invalid NVENC codec count");
        codecs.resize(count);
        if (std::find(codecs.begin(), codecs.end(), codec) == codecs.end()) return false;

        NV_ENC_CAPS_PARAM request{NV_ENC_CAPS_PARAM_VER};
        request.capsToQuery = NV_ENC_CAPS_SUPPORT_10BIT_ENCODE;
        int supported = 0;
        NVENC_API_CALL(m_nvenc.nvEncGetEncodeCaps(m_hEncoder, codec, &request, &supported));
        if (supported != 1) return false;

        NVENC_API_CALL(m_nvenc.nvEncGetInputFormatCount(m_hEncoder, codec, &size));
        if (!size) return false;
        std::vector<NV_ENC_BUFFER_FORMAT> formats(size);
        count = 0;
        NVENC_API_CALL(m_nvenc.nvEncGetInputFormats(m_hEncoder, codec, formats.data(), size, &count));
        require(count <= size, "invalid NVENC format count");
        formats.resize(count);
        return std::find(formats.begin(), formats.end(), NV_ENC_BUFFER_FORMAT_YUV420_10BIT)
               != formats.end();
    }
};

bool has_av1_sequence(std::span<const std::uint8_t> bytes) {
    for (std::size_t p = 0; p < bytes.size();) {
        const auto header = bytes[p++];
        if ((header & 0x81) || !(header & 0x02)) return false;
        if (header & 0x04) {
            if (p == bytes.size()) return false;
            ++p;
        }
        std::uint64_t size = 0;
        unsigned shift = 0;
        for (;;) {
            if (p == bytes.size() || shift == 56) return false;
            const auto next = bytes[p++];
            size |= static_cast<std::uint64_t>(next & 0x7f) << shift;
            if (!(next & 0x80)) break;
            shift += 7;
        }
        if (size > bytes.size() - p) return false;
        if (((header >> 3) & 0x0f) == 1 && size != 0) return true;
        p += static_cast<std::size_t>(size);
    }
    return false;
}

bool has_hevc_parameters(std::span<const std::uint8_t> bytes) {
    unsigned parameter_sets = 0;
    for (std::size_t p = 0; p + 4 < bytes.size(); ++p) {
        if (bytes[p] != 0 || bytes[p + 1] != 0 || bytes[p + 2] != 1) continue;
        const int type = (bytes[p + 3] >> 1) & 0x3f;
        if (type >= 32 && type <= 34) parameter_sets |= 1u << (type - 32);
    }
    return parameter_sets == 7;
}

void smoke_encode(VideoCodec codec, ID3D11Device* device, const std::string& output_prefix) {
    // Confirm the existing factory is still 8-bit BGRA on the same device.
    {
        auto sdr = remoe::create_nvenc_encoder(codec, device, kWidth, kHeight, kFps, kBitrate);
        D3D11_TEXTURE2D_DESC desc{};
        sdr->input_texture()->GetDesc(&desc);
        require(desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM, "legacy input texture changed");
    }

    auto hdr = remoe::create_nvenc_hdr10_encoder(codec, device, kWidth, kHeight, kFps, kBitrate);
    require(hdr->codec() == codec && hdr->device() == device, "wrong HDR encoder identity");
    ComPtr<ID3D11DeviceContext> context;
    device->GetImmediateContext(context.GetAddressOf());
    std::vector<std::uint16_t> samples(kWidth * (kHeight + kHeight / 2), 512u << 6);
    std::vector<remoe::EncodedVideoFrame> frames;
    auto append = [&](std::vector<remoe::EncodedVideoFrame> packets) {
        frames.insert(frames.end(), std::make_move_iterator(packets.begin()),
                      std::make_move_iterator(packets.end()));
    };
    for (UINT index = 0; index < 3; ++index) {
        require(index != 1 || hdr->reconfigure_bitrate(3'000'000), "HDR bitrate reconfigure failed");
        ID3D11Texture2D* target = hdr->input_texture();
        D3D11_TEXTURE2D_DESC desc{};
        target->GetDesc(&desc);
        require(desc.Format == DXGI_FORMAT_P010 && desc.Width == kWidth && desc.Height == kHeight,
                "HDR input texture is not the requested P010 geometry");
        for (UINT y = 0; y < kHeight; ++y) {
            for (UINT x = 0; x < kWidth; ++x) {
                const UINT code = 64 + (x * 877 / kWidth + y + index * 59) % 877;
                samples[y * kWidth + x] = static_cast<std::uint16_t>(code << 6);
            }
        }
        const D3D11_SUBRESOURCE_DATA data{samples.data(), kWidth * 2u, 0};
        ComPtr<ID3D11Texture2D> source;
        require(SUCCEEDED(device->CreateTexture2D(&desc, &data, source.GetAddressOf())),
                "synthetic P010 upload failed");
        context->CopyResource(target, source.Get());
        append(hdr->encode(index != 1));
    }
    append(hdr->drain());
    require(frames.size() == 3 && !frames[1].data.empty(), "missing encoded frames");
    for (const auto index : {0u, 2u}) {
        const auto& key = frames[index];
        require(key.key_frame, "NVENC did not honor forced key frame");
        require(codec == VideoCodec::Av1 ? has_av1_sequence(key.data) : has_hevc_parameters(key.data),
                "missing sequence headers on HDR key frame");
    }
    if (!output_prefix.empty()) {
        std::ofstream output(output_prefix + (codec == VideoCodec::Av1 ? ".obu" : ".hevc"),
                             std::ios::binary);
        for (const auto& frame : frames) {
            output.write(reinterpret_cast<const char*>(frame.data.data()),
                         static_cast<std::streamsize>(frame.data.size()));
        }
        output.close();
        require(static_cast<bool>(output), "could not write encoded stream");
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        require(argc <= 2, "usage: remoe_nvenc_hdr10_smoke [output-prefix]");
        try {
            remoe::create_nvenc_hdr10_encoder(VideoCodec::H264, nullptr, kWidth, kHeight,
                                              kFps, kBitrate);
            throw std::runtime_error("HDR10 factory accepted H.264");
        } catch (const std::invalid_argument& error) {
            require(std::string(error.what()).find("only AV1 and HEVC") != std::string::npos,
                    "HDR10 H.264 rejection did not occur before device setup");
        }

        auto device = find_nvidia_device();
        if (!device) {
            std::cout << "SKIP: no NVIDIA D3D11 adapter\n";
            return 77;
        }
        bool av1 = false;
        bool hevc = false;
        try {
            CapabilityProbe probe(device.Get());
            av1 = probe.hdr10(NV_ENC_CODEC_AV1_GUID);
            hevc = probe.hdr10(NV_ENC_CODEC_HEVC_GUID);
        } catch (const NVENCException& error) {
            const auto code = error.getErrorCode();
            if (code != NV_ENC_ERR_NO_ENCODE_DEVICE && code != NV_ENC_ERR_UNSUPPORTED_DEVICE &&
                code != NV_ENC_ERR_INVALID_VERSION) throw;
            std::cout << "SKIP: " << error.what() << '\n';
            return 77;
        }
        const auto offered = remoe::nvenc_hdr10_mask(device.Get(), kWidth, kHeight);
        require(offered == ((av1 ? remoe::protocol::kCodecBitAv1 : 0u) |
                            (hevc ? remoe::protocol::kCodecBitH265 : 0u)), "offer differs from GPU support");
        const std::string prefix = argc == 2 ? argv[1] : "";
        if (av1) smoke_encode(VideoCodec::Av1, device.Get(), prefix);
        if (hevc) smoke_encode(VideoCodec::H265, device.Get(), prefix);
        std::cout << "NVENC HDR10 AV1=" << (av1 ? "PASS" : "unsupported")
                  << " HEVC=" << (hevc ? "PASS" : "unsupported") << '\n';
        return (av1 || hevc) ? 0 : 77;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}

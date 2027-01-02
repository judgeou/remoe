#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <utility>

namespace remoe {

namespace desktop_hdr { class Pipeline; class MonitorCapture; }

class DesktopCapture {
public:
    explicit DesktopCapture(std::uint32_t output_index);
    ~DesktopCapture();

    DesktopCapture(const DesktopCapture&) = delete;
    DesktopCapture& operator=(const DesktopCapture&) = delete;

    [[nodiscard]] ID3D11Device* device() const noexcept { return device_.Get(); }
    [[nodiscard]] ID3D11DeviceContext* context() const noexcept { return context_.Get(); }
    [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
    [[nodiscard]] std::int32_t left() const noexcept { return left_; }
    [[nodiscard]] std::int32_t top() const noexcept { return top_; }
    [[nodiscard]] bool hdr10_output() const noexcept;
    struct ColorInfo {
        DXGI_FORMAT source = DXGI_FORMAT_UNKNOWN;
        bool snapshot = false;
        bool white_known = false;
        float inverse_white = 1.0f;
    };
    [[nodiscard]] ColorInfo color_info() const noexcept;
    // One redraw of the last real FP16 image (e.g. a new encoder on a still
    // desktop). No effect without a valid snapshot from this duplication.
    void request_replay() noexcept { replay_requested_ = true; }
    void end_hdr_capture() noexcept;

    // Recreate desktop duplication and video processing on another D3D11 device
    // belonging to the same output adapter (used by oneVPL's internal device).
    void use_device(ID3D11Device* device);

    // Returns true when the destination contains a valid desktop image, either
    // freshly acquired or redrawn from a real cached FP16 frame.
    //
    // ★ When it returns false, `no_frame` says WHICH kind of "nothing" this is,
    // and the two are not interchangeable:
    //
    //     no_frame == true   The duplication is alive and simply had nothing new
    //                        to report within the timeout. This is the NORMAL
    //                        state of a screen nobody is touching - DXGI
    //                        coalesces updates and only wakes AcquireNextFrame
    //                        when the desktop changes - so it must not be
    //                        counted as a failure. Counting it as one put the
    //                        session loop into exponential backoff, and into a
    //                        capture rebuild that cannot possibly succeed,
    //                        roughly every two seconds on an idle desktop.
    //                        Measured 2026-09-27 on a 26-second DD scrolling
    //                        test: 11 "capture rebuild failed (0x80070057)" plus
    //                        10 "capture recovered", while the GDI host run in
    //                        the same minute logged ZERO of either. That is the
    //                        jaggedness an operator sees as "the scroll only
    //                        shows the frame it stopped on".
    //
    //     no_frame == false  The capture is genuinely broken for this frame
    //                        (access lost, a display switching away, a UAC
    //                        prompt's secure desktop). Reset and retry.
    bool acquire(ID3D11Texture2D* destination, std::uint32_t content_width,
                 std::uint32_t content_height, std::chrono::milliseconds timeout,
                 bool& no_frame);
    [[nodiscard]] bool take_recovered() noexcept { return std::exchange(recovered_, false); }
    struct Fault { const char* stage = nullptr; HRESULT status = S_OK; };
    [[nodiscard]] Fault last_fault() const noexcept { return last_fault_; }

    // Drops the duplication this object holds on the output.
    //
    // ★ DXGI allows one duplication per output, so a rebuild that constructs a
    // second DesktopCapture for the same output fails inside its constructor
    // unless this has run first - and it always fails the same way, so the loop
    // retries forever. Measured 2026-09-27: 394 rebuild attempts across two
    // sessions, 2 of them successful, and both successes coincided with a
    // geometry change - the one case where DXGI had already invalidated the old
    // duplication by itself. The session loop calls this before building a
    // replacement; if the replacement still fails, acquire() rebuilds the
    // duplication on this object instead.
    void release_output() noexcept;
    [[nodiscard]] const std::wstring& device_name() const noexcept { return device_name_; }
    [[nodiscard]] bool topology_current() const noexcept { return factory_ && factory_->IsCurrent(); }

    // ★★★ 0.8.12: 把一个**可见的**系统光标合成进捕获到的画面。
    //
    // 与 GdiCapture 同名同语义，这样 main.cpp 的重建路径可以一视同仁（不必再为两个后端
    // 各写一份 #if）。语义是"画面里要带光标"，由客户端用 InputType::SetCursorCompositing
    // 明确要求 —— **没人要求时不画**，因为本客户端平时自己画一个指针（跟着手指走），
    // 两头都画就会出现两个光标（用户 2026-09-30 报的"两个都有"）。
    //
    // ★ 为什么 DD 需要自己画：DXGI 的桌面纹理**按设计不含光标** —— 光标是通过
    //   `DXGI_OUTDUPL_FRAME_INFO.PointerPosition` 和 `GetFramePointerShape()` 单独给出的，
    //   由应用自己画上去。（GDI 那边是 DrawIconEx，系统代劳。）实测佐证：用户只会在
    //   "按住左键拖动窗口"时看到画面里冒出实体光标 —— 那是 DWM 把光标连同拖动图像一起
    //   合成进去的那几帧，平时没有。
    //
    // ★ 默认 **false**：保持 DD 的历史行为（从不合成），否则每个现有客户端都会多出一个
    //   光标。GDI 的历史默认相反（它一直开着），所以"客户端没说过"这件事由各自的默认值
    //   决定，而不是在这里统一成一个值。
    void set_cursor_compositing_enabled(bool enabled) noexcept {
        if (enabled != cursor_compositing_enabled_) request_replay();
        cursor_compositing_enabled_ = enabled;
    }
    [[nodiscard]] bool cursor_compositing_enabled() const noexcept {
        return cursor_compositing_enabled_;
    }

    // ★ 0.8.12 —— 给调用方的两个可观测点。
    //
    // 光标合成的管线是**运行期**建起来的（着色器要现编译），所以"建不起来"这件事在编译期
    // 完全不可见；而它的表现是"不勾虚拟光标之后画面里依然没有光标"—— 与"功能没做"一模一样。
    // 主循环拿这两个值各记一行日志，把"没生效"和"没执行"分开（本项目的老规矩）。
    [[nodiscard]] bool cursor_pipeline_failed() const noexcept { return cursor_pipeline_failed_; }
    [[nodiscard]] bool cursor_texture_ready() const noexcept {
        return cursor_texture_view_ != nullptr;
    }

private:
    friend struct DesktopCaptureFailureTest;
    void create_duplication();
    [[nodiscard]] HRESULT try_create_duplication(bool request_hdr = false);
    [[nodiscard]] HRESULT check_hdr10_output() const noexcept;
    bool process_frame(ID3D11Texture2D* destination, const D3D11_TEXTURE2D_DESC& dest,
                       IDXGIResource* resource, const DXGI_OUTDUPL_FRAME_INFO& frame,
                       std::uint32_t content_width, std::uint32_t content_height, bool& no_frame);
    bool convert_sc_rgb(ID3D11Texture2D* destination, const D3D11_TEXTURE2D_DESC& dest,
                        std::uint32_t content_width, std::uint32_t content_height);
    // Returns false on a transient video-processor failure (a resolution change
    // invalidates the cached processor). The caller drops the frame and retries;
    // it must not abort the session.
    [[nodiscard]] bool scale_texture(ID3D11Texture2D* source, ID3D11Texture2D* destination,
                                     std::uint32_t source_width, std::uint32_t source_height,
                                     std::uint32_t destination_width, std::uint32_t destination_height,
                                     DXGI_FORMAT source_format, DXGI_FORMAT destination_format);

    std::uint32_t output_index_ = 0;
    // ★★★ 0.7.22: the Win32 device name (\\.\DISPLAYn) of the output this
    // capture holds, plus the throttle for re-reading its geometry.
    //
    // The geometry below used to be read ONCE, from IDXGIOutput::GetDesc in the
    // constructor, and never again. A pure MODE change (3440x1440 -> 1920x1080
    // at the same position) does not invalidate the duplication, so nothing
    // failed, nothing was rebuilt, and the capture kept reporting the old size
    // for the rest of the session. Measured 2026-09-27: the desktop was back at
    // 1920x1080 while the host still announced and encoded 3440x1440 - the phone
    // stretched a 16:9 picture into a 21:9 box and every touch landed in the
    // wrong place. Both symptoms, one stale number.
    //
    // The GDI back end has re-read its geometry on every frame since 0.7.3; this
    // is the same fix, arriving late on the DD side.
    std::wstring device_name_;
    std::chrono::steady_clock::time_point next_geometry_refresh_{};
    void refresh_geometry();

    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::int32_t left_ = 0;
    std::int32_t top_ = 0;
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory_;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter_;
    Microsoft::WRL::ComPtr<IDXGIOutput1> output_;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
    const char* duplication_stage_ = "DuplicateOutput";
    HRESULT extended_duplication_failure_ = S_OK;
    bool extended_duplication_ = false;
    DXGI_FORMAT source_format_ = DXGI_FORMAT_UNKNOWN;
    bool white_known_ = false;
    std::unique_ptr<desktop_hdr::Pipeline> hdr_;
    std::unique_ptr<desktop_hdr::MonitorCapture> monitor_capture_;
    bool replay_requested_ = false;
    DXGI_OUTDUPL_POINTER_POSITION hdr_pointer_{};
    std::chrono::steady_clock::time_point next_white_refresh_{};
    float inverse_sdr_white_ = 1.0f;
    bool recovered_ = false;
    Fault last_fault_{};
    Microsoft::WRL::ComPtr<ID3D11VideoDevice> video_device_;
    Microsoft::WRL::ComPtr<ID3D11VideoContext> video_context_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> video_enumerator_;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessor> video_processor_;
    std::uint32_t scaler_source_width_ = 0;
    std::uint32_t scaler_source_height_ = 0;
    std::uint32_t scaler_destination_width_ = 0;
    std::uint32_t scaler_destination_height_ = 0;
    DXGI_FORMAT scaler_source_format_ = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT scaler_destination_format_ = DXGI_FORMAT_UNKNOWN;

    // ---- 光标合成（只对 DD 后端有效；见 set_cursor_compositing_enabled） ----
    //
    // ★ 全部**懒创建**：默认配置（客户端自己画指针）下这条路径一次都不走 ——
    //   着色器、混合状态、光标纹理都只在第一次真的需要画光标时才建。
    //   所以"加了这个功能"对默认用户是**零代价**，不只是"代价很小"。
    [[nodiscard]] bool ensure_cursor_pipeline();
    // 只在**形状变化的那一帧**走（`PointerShapeBufferSize != 0`）。把 DXGI 的三种形状格式
    // 统一成"预乘 alpha 的 BGRA"，让绘制端只剩下一件事：采样一张纹理。
    void update_cursor_shape(const DXGI_OUTDUPL_POINTER_SHAPE_INFO& shape, const void* pixels,
                             std::uint32_t byte_count);
    void update_acquired_cursor_shape(const DXGI_OUTDUPL_FRAME_INFO& frame);
    // 把光标画进 destination（此时它已经是本帧的桌面内容）。
    void composite_cursor(ID3D11DeviceContext* draw, ID3D11Texture2D* destination,
                          const DXGI_OUTDUPL_POINTER_POSITION& pointer,
                          std::uint32_t content_width, std::uint32_t content_height);

    bool cursor_compositing_enabled_ = false;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> cursor_vertex_shader_;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> cursor_pixel_shader_;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> cursor_input_layout_;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cursor_vertices_;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> cursor_sampler_;
    Microsoft::WRL::ComPtr<ID3D11BlendState> cursor_blend_;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cursor_texture_;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> cursor_texture_view_;
    // 预乘 alpha 的 BGRA，形状变化时重填一次。
    std::vector<std::uint32_t> cursor_pixels_;
    // GetFramePointerShape 的落地缓冲。**只**在形状变化的那一帧才会被填 —— 平时光标只是
    // 移动，连这次调用都不发生。
    std::vector<std::uint8_t> cursor_shape_buffer_;
    // 目标纹理的 RTV 缓存。destination 是编码器的输入纹理，一个会话里通常是同一张
    // ⇒ 只创建一次，而不是每帧一次。（换了纹理就按指针认出来并重建。）
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> cursor_render_target_;
    ID3D11Texture2D* cursor_render_target_for_ = nullptr;
    std::uint32_t cursor_width_ = 0;
    std::uint32_t cursor_height_ = 0;
    std::int32_t cursor_hotspot_x_ = 0;
    std::int32_t cursor_hotspot_y_ = 0;
    // 管线建不起来（例如机器上没有 d3dcompiler）就不要每帧重试：
    // 这一次会话里永久放弃画光标，画面照旧 —— 宁可少一个光标，也不能卡住捕获。
    bool cursor_pipeline_failed_ = false;
};

} // namespace remoe

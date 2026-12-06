#ifndef CROSSDESK_GUI_PLATFORM_WINDOWS_D3D11_VIDEO_RENDERER_H_
#define CROSSDESK_GUI_PLATFORM_WINDOWS_D3D11_VIDEO_RENDERER_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "platform/video_renderer.h"

namespace crossdesk {

// Native Windows DirectComposition + D3D11 zero-copy video renderer.
//
// Owns a single-HWND, dual-visual DirectComposition tree attached to Slint's
// StreamWindow HWND:
//   - Bottom visual (video_visual): FLIP_DISCARD opaque composition swapchain
//     bound directly to D3D11VideoDecoder's ID3D11Device (zero cross-device
//     copy) and driven by a dedicated high-priority render thread that draws
//     NV12/BGRA textures via HLSL and presents immediately with Present(0, 0).
//   - Top visual (ui_visual): premultiplied-alpha composition swapchain on a
//     dedicated D3D11 UI device updated in Slint's AfterRendering hook via
//     WGL_NV_DX_interop2 ONLY when Slint actually repaints UI chrome/overlays.
//
// Decouples video presentation latency from Slint/winit event-loop ticks,
// OpenGL/WGL overhead, and DWM 143 Hz VSync queuing. Automatically falls back
// to OpenGlVideoRenderer if DirectComposition, 8-bit WGL alpha, or
// WGL_NV_DX_interop2 is unavailable, or when FARLINK_WINDOWS_DCOMP=0.
class WindowsD3D11VideoRenderer final : public VideoRenderer {
 public:
  using UiNotifyCallback = std::function<void()>;

  WindowsD3D11VideoRenderer();
  ~WindowsD3D11VideoRenderer() override;

  WindowsD3D11VideoRenderer(const WindowsD3D11VideoRenderer&) = delete;
  WindowsD3D11VideoRenderer& operator=(const WindowsD3D11VideoRenderer&) = delete;

  // Must run on Slint's UI thread while Slint's OpenGL context is current
  // (RenderingState::RenderingSetup). |native_hwnd| is StreamWindow's HWND.
  // |ui_notify| is invoked from the video render thread ONLY when UI metadata
  // needs updating (first frame presented, resolution change, or fallback).
  bool Setup(void* native_hwnd, UiNotifyCallback ui_notify);
  // Clears the UI notification callback synchronously so Detach() never races
  // with background video thread notifications.
  void ClearUiNotify();

  // Must run on Slint's UI thread while Slint's OpenGL context is current
  // (RenderingState::RenderingTeardown).
  void Teardown();

  // True when DirectComposition dual-visual rendering is active (video runs on
  // its own thread and Slint only repaints UI). False when fallen back to
  // OpenGlVideoRenderer or before Setup().
  bool IsDirectCompositionActive() const;

  bool IsReady() const override;
  bool IsActive() const override;
  bool PresentsIndependently() const override;

  bool SetSelectedStream(std::string remote_id) override;
  void DiscardStream(std::string_view remote_id) override;

  // Thread-safe; called from MiniRTC's decode callback thread or UI seed path.
  SubmitResult SubmitNv12(std::string_view remote_id, const uint8_t* data,
                          size_t size, int width, int height,
                          VideoLatencyFrame timing = {}) override;
  SubmitResult SubmitCachedNv12(std::string_view remote_id, const uint8_t* data,
                                size_t size, int width, int height,
                                VideoLatencyFrame timing = {}) override;
  SubmitResult SubmitNativeFrame(std::string_view remote_id,
                                 const MiniRtcNativeVideoFrame& frame,
                                 VideoLatencyFrame timing = {}) override;

  bool CopyLatestNv12(std::string_view remote_id,
                      std::vector<unsigned char>* output, int* width,
                      int* height) const override;

  // Updates viewport geometry (physical pixels) and wakes the DirectComposition
  // video thread if anything changed. Safe to call from UI thread.
  void UpdateViewport(int target_width, int target_height, int top_inset_pixels,
                      float zoom, int pan_x, int pan_y);

  // Called in Slint RenderingState::BeforeRendering while GL context is current.
  // In DirectComposition mode: clears FBO 0 to transparent alpha=0 and updates
  // viewport geometry. In OpenGL fallback mode: delegates to OpenGlVideoRenderer.
  RenderOutcome OnBeforeRendering(std::string_view remote_id, int target_width,
                                  int target_height, int top_inset_pixels,
                                  int corner_radius_pixels, float zoom,
                                  int pan_x, int pan_y);

  // Called in Slint RenderingState::AfterRendering (before SwapBuffers) while
  // GL context is current. In DirectComposition mode: blits FBO 0 via WGL/DX
  // interop into ui_visual's premultiplied-alpha swapchain. No-op in fallback.
  void OnAfterRendering(int target_width, int target_height);

  // Pending sequence helper for OpenGL fallback mode (returns 0 in DComp mode).
  uint64_t PendingFrameSequence(std::string_view remote_id) const;

  // Latest presented outcome + exact presentation timestamps since the previous
  // drain (for accurate DisplayFpsEstimator updates without per-frame UI ticks).
  RenderOutcome TakePresentedState(
      std::string_view remote_id,
      std::vector<std::chrono::steady_clock::time_point>* timestamps_out);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace crossdesk

#endif  // CROSSDESK_GUI_PLATFORM_WINDOWS_D3D11_VIDEO_RENDERER_H_

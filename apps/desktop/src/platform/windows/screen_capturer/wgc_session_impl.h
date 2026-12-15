#ifndef _WGC_SESSION_IMPL_H_
#define _WGC_SESSION_IMPL_H_

#include <Windows.h>
#include <d3d11_4.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

#include "wgc_session.h"

namespace crossdesk {

class ScRgbNormalizer;

class WgcSessionImpl : public WgcSession,
                       public std::enable_shared_from_this<WgcSessionImpl> {
  struct __declspec(uuid("A9B3D012-3DF2-4EE3-B8D1-8695F457D3C1"))
  IDirect3DDxgiInterfaceAccess : ::IUnknown {
    virtual HRESULT __stdcall GetInterface(GUID const& id, void** object) = 0;
  };

  template <typename T>
  inline auto GetDXGIInterfaceFromObject(
      winrt::Windows::Foundation::IInspectable const& object) {
    auto access = object.as<IDirect3DDxgiInterfaceAccess>();
    winrt::com_ptr<T> result;
    winrt::check_hresult(
        access->GetInterface(winrt::guid_of<T>(), result.put_void()));
    return result;
  }

  struct {
    union {
      HWND hwnd;
      HMONITOR hmonitor;
    };
    bool is_window;
  } target_{0};

 public:
  WgcSessionImpl(int id);
  ~WgcSessionImpl() override;

 public:
  int Initialize(HWND hwnd) override;
  int Initialize(HMONITOR hmonitor) override;

  void RegisterObserver(wgc_session_observer* observer) override;

  int Start(bool show_cursor) override;
  int Stop() override;

  int Pause() override;
  int Resume() override;
  void SetMaxFrameRate(int fps) override {
    max_fps_.store(fps > 0 ? fps : 0, std::memory_order_relaxed);
  }

 private:
  auto CreateD3D11Device();
  auto CreateCaptureItemForWindow(HWND hwnd);
  auto CreateCaptureItemForMonitor(HMONITOR hmonitor);

  HRESULT CreateMappedTexture(ID3D11Texture2D* src_texture, DXGI_FORMAT format,
                              winrt::com_ptr<ID3D11Texture2D>& out_texture,
                              unsigned int width = 0, unsigned int height = 0);
  void ResetMappedTexturesLocked() {
    for (auto& tex : d3d11_texture_mapped_) {
      tex = nullptr;
    }
    staging_slot_index_ = 0;
    has_delivered_frame_ = false;
  }
  HMONITOR TargetMonitor() const {
    return target_.is_window
               ? MonitorFromWindow(target_.hwnd, MONITOR_DEFAULTTONEAREST)
               : target_.hmonitor;
  }
  bool EnsureHdrNormalizerLocked();
  // Returns true when the frame pool pixel format changed and must be
  // recreated by the caller, which owns the current frame.
  bool RefreshFrameColorLocked();
  void OnFrame(
      winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool const&
          sender,
      winrt::Windows::Foundation::IInspectable const& args);
  void OnClosed(winrt::Windows::Graphics::Capture::GraphicsCaptureItem const&,
                winrt::Windows::Foundation::IInspectable const&);

  int InitializeLocked();
  void ReportFrameFailure(HRESULT error);
  int StartLocked(bool show_cursor);
  int StartCaptureLocked(bool show_cursor);
  void StopLocked();
  void CleanUpLocked();

  // void message_func();

 private:
  int id_ = -1;
  std::mutex lock_;
  bool is_initialized_ = false;
  bool is_running_ = false;
  bool is_paused_ = false;
  bool last_show_cursor_ = false;
  bool frame_failure_reported_ = false;

  wgc_session_observer* observer_ = nullptr;

  // wgc
  winrt::Windows::Graphics::Capture::GraphicsCaptureItem capture_item_{nullptr};
  winrt::Windows::Graphics::Capture::GraphicsCaptureSession capture_session_{
      nullptr};
  winrt::Windows::Graphics::SizeInt32 capture_frame_size_;

  winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice
      d3d11_direct_device_{nullptr};
  winrt::com_ptr<ID3D11Device> d3d11_device_{nullptr};
  winrt::com_ptr<ID3D11DeviceContext> d3d11_device_context_{nullptr};
  static constexpr size_t kStagingSlotCount = 2;
  std::array<winrt::com_ptr<ID3D11Texture2D>, kStagingSlotCount>
      d3d11_texture_mapped_{};
  size_t staging_slot_index_ = 0;
  std::atomic<int> max_fps_{0};
  bool has_delivered_frame_ = false;
  std::chrono::steady_clock::time_point last_delivered_frame_at_{};
  std::unique_ptr<ScRgbNormalizer> scrgb_normalizer_;

  // WGC delivers the frame-pool format requested at creation. HDR monitors
  // need FP16 scRGB; SDR monitors stay BGRA8 so the OS conversion is used
  // exactly once.
  winrt::Windows::Graphics::DirectX::DirectXPixelFormat frame_pixel_format_{
      winrt::Windows::Graphics::DirectX::DirectXPixelFormat::
          B8G8R8A8UIntNormalized};
  bool pool_hdr_ = false;
  bool display_hdr_ = false;
  // Set when the shader or the FP16 frame pool is unavailable. The session
  // then uses the OS 8-bit conversion (clipped highlights) instead of
  // repeatedly recreating a path that cannot work.
  bool hdr_capture_disabled_ = false;
  uint32_t sdr_white_level_ = 0;
  ULONGLONG next_color_query_tick_ = 0;

  winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool
      capture_framepool_{nullptr};
  winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::
      FrameArrived_revoker capture_framepool_trigger_;
  winrt::Windows::Graphics::Capture::GraphicsCaptureItem::Closed_revoker
      capture_close_trigger_;

  // message loop
  std::thread loop_;
  HWND hwnd_ = nullptr;
};

// template <typename T>
// inline auto WgcSessionImpl::GetDXGIInterfaceFromObject(
//     winrt::Windows::Foundation::IInspectable const &object) {
//   auto access = object.as<IDirect3DDxgiInterfaceAccess>();
//   winrt::com_ptr<T> result;
//   winrt::check_hresult(
//       access->GetInterface(winrt::guid_of<T>(), result.put_void()));
//   return result;
// }
}  // namespace crossdesk
#endif

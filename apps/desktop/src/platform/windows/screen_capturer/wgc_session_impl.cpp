#include "wgc_session_impl.h"

#include <Windows.Graphics.Capture.Interop.h>

#include <string>

#include "display_color_state.h"
#include "rd_log.h"
#include "scrgb_normalizer.h"

namespace crossdesk {

extern "C" {
HRESULT __stdcall CreateDirect3D11DeviceFromDXGIDevice(
    ::IDXGIDevice* dxgiDevice, ::IInspectable** graphicsDevice);
}

WgcSessionImpl::WgcSessionImpl(int id) : id_(id) {}

WgcSessionImpl::~WgcSessionImpl() { Stop(); }

int WgcSessionImpl::Initialize(HWND hwnd) {
  std::lock_guard locker(lock_);

  target_.hwnd = hwnd;
  target_.is_window = true;
  return InitializeLocked();
}

int WgcSessionImpl::Initialize(HMONITOR hmonitor) {
  std::lock_guard locker(lock_);

  target_.hmonitor = hmonitor;
  target_.is_window = false;
  return InitializeLocked();
}

void WgcSessionImpl::RegisterObserver(wgc_session_observer* observer) {
  std::lock_guard locker(lock_);
  observer_ = observer;
}

int WgcSessionImpl::Start(bool show_cursor) {
  std::lock_guard locker(lock_);

  return StartLocked(show_cursor);
}

int WgcSessionImpl::Stop() {
  std::lock_guard locker(lock_);

  CleanUpLocked();
  return 0;
}

int WgcSessionImpl::Pause() {
  std::lock_guard locker(lock_);

  is_paused_ = true;
  has_delivered_frame_ = false;

  if (!is_initialized_) {
    LOG_ERROR("AE_NEED_INIT");
    return 4;
  }
  return 0;
}

int WgcSessionImpl::Resume() {
  std::lock_guard locker(lock_);

  is_paused_ = false;
  has_delivered_frame_ = false;

  if (!is_initialized_) {
    LOG_ERROR("AE_NEED_INIT");
    return 4;
  }
  return 0;
}

auto WgcSessionImpl::CreateD3D11Device() {
  winrt::com_ptr<ID3D11Device> d3d_device;
  HRESULT hr;

  WINRT_ASSERT(!d3d_device);

  D3D_DRIVER_TYPE type = D3D_DRIVER_TYPE_HARDWARE;
  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  hr = D3D11CreateDevice(nullptr, type, nullptr, flags, nullptr, 0,
                         D3D11_SDK_VERSION, d3d_device.put(), nullptr, nullptr);

  if (DXGI_ERROR_UNSUPPORTED == hr) {
    // change D3D_DRIVER_TYPE
    type = D3D_DRIVER_TYPE_WARP;
    hr = D3D11CreateDevice(nullptr, type, nullptr, flags, nullptr, 0,
                           D3D11_SDK_VERSION, d3d_device.put(), nullptr,
                           nullptr);
  }

  winrt::check_hresult(hr);

  winrt::com_ptr<::IInspectable> d3d11_device;
  winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(
      d3d_device.as<IDXGIDevice>().get(), d3d11_device.put()));
  return d3d11_device
      .as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
}

auto WgcSessionImpl::CreateCaptureItemForWindow(HWND hwnd) {
  auto activation_factory = winrt::get_activation_factory<
      winrt::Windows::Graphics::Capture::GraphicsCaptureItem>();
  auto interop_factory = activation_factory.as<IGraphicsCaptureItemInterop>();
  winrt::Windows::Graphics::Capture::GraphicsCaptureItem item = {nullptr};
  winrt::check_hresult(interop_factory->CreateForWindow(
      hwnd,
      winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(),
      reinterpret_cast<void**>(winrt::put_abi(item))));
  return item;
}

auto WgcSessionImpl::CreateCaptureItemForMonitor(HMONITOR hmonitor) {
  auto activation_factory = winrt::get_activation_factory<
      winrt::Windows::Graphics::Capture::GraphicsCaptureItem>();
  auto interop_factory = activation_factory.as<IGraphicsCaptureItemInterop>();
  winrt::Windows::Graphics::Capture::GraphicsCaptureItem item = {nullptr};
  winrt::check_hresult(interop_factory->CreateForMonitor(
      hmonitor,
      winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(),
      reinterpret_cast<void**>(winrt::put_abi(item))));
  return item;
}

HRESULT WgcSessionImpl::CreateMappedTexture(
    ID3D11Texture2D* src_texture, DXGI_FORMAT format,
    winrt::com_ptr<ID3D11Texture2D>& out_texture, unsigned int width,
    unsigned int height) {
  if (!src_texture || !d3d11_device_) return E_INVALIDARG;
  D3D11_TEXTURE2D_DESC src_desc{};
  src_texture->GetDesc(&src_desc);
  D3D11_TEXTURE2D_DESC map_desc{};
  map_desc.Width = width == 0 ? src_desc.Width : width;
  map_desc.Height = height == 0 ? src_desc.Height : height;
  map_desc.MipLevels = 1;
  map_desc.ArraySize = 1;
  map_desc.Format = format;
  map_desc.SampleDesc.Count = 1;
  map_desc.Usage = D3D11_USAGE_STAGING;
  map_desc.BindFlags = 0;
  map_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  map_desc.MiscFlags = 0;
  return d3d11_device_->CreateTexture2D(&map_desc, nullptr, out_texture.put());
}

bool WgcSessionImpl::EnsureHdrNormalizerLocked() {
  if (hdr_capture_disabled_) return false;
  if (!d3d11_device_) {
    hdr_capture_disabled_ = true;
    return false;
  }
  if (!scrgb_normalizer_) {
    scrgb_normalizer_ = std::make_unique<ScRgbNormalizer>(d3d11_device_.get());
  }
  if (!scrgb_normalizer_->Initialize()) {
    hdr_capture_disabled_ = true;
    scrgb_normalizer_.reset();
    return false;
  }
  return true;
}

bool WgcSessionImpl::RefreshFrameColorLocked() {
  const ULONGLONG now = GetTickCount64();
  if (now < next_color_query_tick_) return false;
  next_color_query_tick_ = now + 1000;
  const auto state = QueryDisplayColorState(TargetMonitor());
  if (!state.queried) return false;
  display_hdr_ = state.hdr10;
  sdr_white_level_ = state.sdr_white_level;
  if (state.hdr10 == pool_hdr_) return false;
  if (state.hdr10 && !EnsureHdrNormalizerLocked()) return false;
  pool_hdr_ = state.hdr10;
  frame_pixel_format_ =
      pool_hdr_ ? winrt::Windows::Graphics::DirectX::DirectXPixelFormat::
                      R16G16B16A16Float
                : winrt::Windows::Graphics::DirectX::DirectXPixelFormat::
                      B8G8R8A8UIntNormalized;
  LOG_INFO(
      "WGC: session {} display color changed, fp16={}, hdr={}, "
      "sdr_white_level={}",
      id_, pool_hdr_, display_hdr_, sdr_white_level_);
  return true;
}

int WgcSessionImpl::StartCaptureLocked(bool show_cursor) {
  if (!is_initialized_) {
    LOG_ERROR("AE_NEED_INIT");
    return 4;
  }
  if (!capture_item_) {
    LOG_ERROR("WGC: capture item is null");
    return 4;
  }

  try {
    if (!capture_session_) {
      auto current_size = capture_item_.Size();
      const auto color = QueryDisplayColorState(TargetMonitor());
      display_hdr_ = color.queried && color.hdr10;
      sdr_white_level_ = color.sdr_white_level;
      next_color_query_tick_ = GetTickCount64() + 1000;
      pool_hdr_ = display_hdr_ && EnsureHdrNormalizerLocked();
      if (display_hdr_ && !pool_hdr_) {
        LOG_WARN(
            "WGC: HDR monitor {} has no scRGB normalization; using 8-bit "
            "BGRA and accepting highlight clipping",
            id_);
      }
      frame_pixel_format_ =
          pool_hdr_ ? winrt::Windows::Graphics::DirectX::DirectXPixelFormat::
                          R16G16B16A16Float
                    : winrt::Windows::Graphics::DirectX::DirectXPixelFormat::
                          B8G8R8A8UIntNormalized;
      try {
        capture_framepool_ =
            winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::
                CreateFreeThreaded(d3d11_direct_device_, frame_pixel_format_, 2,
                                   current_size);
      } catch (const winrt::hresult_error& error) {
        if (!pool_hdr_) throw;
        LOG_WARN(
            "WGC: FP16 frame pool failed (hr=0x{:08X}); using 8-bit BGRA "
            "and accepting highlight clipping",
            static_cast<uint32_t>(error.code().value));
        pool_hdr_ = false;
        hdr_capture_disabled_ = true;
        frame_pixel_format_ =
            winrt::Windows::Graphics::DirectX::DirectXPixelFormat::
                B8G8R8A8UIntNormalized;
        capture_framepool_ =
            winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::
                CreateFreeThreaded(d3d11_direct_device_, frame_pixel_format_, 2,
                                   current_size);
      }
      capture_session_ = capture_framepool_.CreateCaptureSession(capture_item_);
      capture_frame_size_ = current_size;
      // Revocation cannot retract an event already queued on a WinRT worker.
      // Keep the session alive only for the duration of each callback.
      const auto weak = weak_from_this();
      capture_framepool_trigger_ = capture_framepool_.FrameArrived(
          winrt::auto_revoke, [weak](const auto& sender, const auto& args) {
            if (auto session = weak.lock()) session->OnFrame(sender, args);
          });
      capture_close_trigger_ = capture_item_.Closed(
          winrt::auto_revoke, [weak](const auto& sender, const auto& args) {
            if (auto session = weak.lock()) session->OnClosed(sender, args);
          });
    }

    if (!capture_framepool_ || !capture_session_) {
      throw std::exception();
    }

    capture_session_.IsCursorCaptureEnabled(show_cursor);
    LOG_INFO(
        "WGC: session {} cursor capture enabled={} fp16={} hdr={} "
        "sdr_white_level={}",
        id_, capture_session_.IsCursorCaptureEnabled(), pool_hdr_,
        display_hdr_, sdr_white_level_);
    capture_session_.StartCapture();
    is_running_ = true;
    return 0;
  } catch (const winrt::hresult_error& error) {
    LOG_ERROR("WGC: start capture failed, hr=0x{:08X}, thread={}",
              static_cast<uint32_t>(error.code().value), GetCurrentThreadId());
    return 86;
  } catch (...) {
    LOG_ERROR("AE_WGC_CREATE_CAPTURER_FAILED");
    return 86;
  }
}

int WgcSessionImpl::StartLocked(bool show_cursor) {
  const bool was_paused = is_paused_;
  if (is_running_) {
    if (last_show_cursor_ == show_cursor) return 0;
    // Replace the pool along with the setting, so buffered frames from the
    // previous cursor mode cannot be labeled with the new mode.
    StopLocked();
  }

  last_show_cursor_ = show_cursor;
  if (!is_initialized_) {
    const int init_ret = InitializeLocked();
    if (init_ret != 0) {
      return init_ret;
    }
  }

  int ret = StartCaptureLocked(show_cursor);
  if (ret == 0) {
    return 0;
  }

  LOG_WARN("WGC: start capture failed, rebuilding capture item");
  CleanUpLocked();
  is_paused_ = was_paused;
  ret = InitializeLocked();
  if (ret != 0) {
    return ret;
  }
  return StartCaptureLocked(show_cursor);
}

void WgcSessionImpl::StopLocked() {
  is_running_ = false;

  // if (loop_.joinable()) loop_.join();

  if (capture_framepool_trigger_) capture_framepool_trigger_.revoke();
  if (capture_close_trigger_) capture_close_trigger_.revoke();

  if (capture_session_) {
    try {
      capture_session_.Close();
    } catch (...) {
      LOG_WARN("WGC: capture session close failed");
    }
    capture_session_ = nullptr;
  }

  if (capture_framepool_) {
    try {
      capture_framepool_.Close();
    } catch (...) {
      LOG_WARN("WGC: frame pool close failed");
    }
    capture_framepool_ = nullptr;
  }

  ResetMappedTexturesLocked();
}

void WgcSessionImpl::OnFrame(
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool const& sender,
    [[maybe_unused]] winrt::Windows::Foundation::IInspectable const& args) {
  std::lock_guard locker(lock_);

  if (!is_running_ || sender != capture_framepool_) return;

  try {
    auto frame = sender.TryGetNextFrame();
    if (!frame || is_paused_) return;
    const auto frame_size = frame.ContentSize();
    if (frame_size.Width <= 0 || frame_size.Height <= 0) return;

    if (RefreshFrameColorLocked()) {
      // The current surface belongs to the retired pool format.
      frame.Close();
      ResetMappedTexturesLocked();
      capture_framepool_.Recreate(d3d11_direct_device_, frame_pixel_format_, 2,
                                  frame_size);
      capture_frame_size_ = frame_size;
      return;
    }

    if (frame_size.Width != capture_frame_size_.Width ||
        frame_size.Height != capture_frame_size_.Height) {
      // ContentSize already describes the new content, while this surface
      // still belongs to the old pool. Retire it before mapping any pixels.
      frame.Close();
      ResetMappedTexturesLocked();
      capture_framepool_.Recreate(d3d11_direct_device_, frame_pixel_format_, 2,
                                  frame_size);
      capture_frame_size_ = frame_size;
      return;
    }

    auto frame_captured =
        GetDXGIInterfaceFromObject<ID3D11Texture2D>(frame.Surface());
    D3D11_TEXTURE2D_DESC desc{};
    frame_captured->GetDesc(&desc);
    const bool fp16_frame = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (desc.Width != static_cast<UINT>(frame_size.Width) ||
        desc.Height != static_cast<UINT>(frame_size.Height) ||
        (!fp16_frame && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM)) {
      return;
    }

    // Drop excess high-refresh-rate frames (e.g. 144/240Hz -> 30/60fps) BEFORE
    // HDR shader normalization, CopyResource, Map, and CPU ARGB->NV12. Allow
    // 15% cadence jitter so a 60Hz monitor at target 60fps never halves to 30.
    const int max_fps = max_fps_.load(std::memory_order_relaxed);
    const auto now = std::chrono::steady_clock::now();
    if (max_fps > 0 && has_delivered_frame_) {
      const auto min_interval =
          std::chrono::nanoseconds(850'000'000LL / max_fps);
      if (now - last_delivered_frame_at_ < min_interval) {
        frame.Close();
        return;
      }
    }

    ID3D11Texture2D* content = frame_captured.get();
    const bool pq = fp16_frame && display_hdr_ && observer_ && observer_->WantsHdr10();
    if (fp16_frame) {
      if (!EnsureHdrNormalizerLocked()) {
        LOG_WARN(
            "WGC: scRGB normalization unavailable; falling back to 8-bit "
            "BGRA");
        hdr_capture_disabled_ = true;
        pool_hdr_ = false;
        frame_pixel_format_ =
            winrt::Windows::Graphics::DirectX::DirectXPixelFormat::
                B8G8R8A8UIntNormalized;
        ResetMappedTexturesLocked();
        frame.Close();
        capture_framepool_.Recreate(d3d11_direct_device_, frame_pixel_format_,
                                    2, frame_size);
        capture_frame_size_ = frame_size;
        return;
      }
      const auto plan =
          PlanSdrNormalization(true, display_hdr_, sdr_white_level_);
      content = scrgb_normalizer_->Convert(frame_captured.get(), plan, pq, 0,
                                            pq && observer_->DesktopHdrMapping());
      if (!content) {
        LOG_WARN(
            "WGC: scRGB normalization failed; falling back to 8-bit BGRA");
        hdr_capture_disabled_ = true;
        pool_hdr_ = false;
        frame_pixel_format_ =
            winrt::Windows::Graphics::DirectX::DirectXPixelFormat::
                B8G8R8A8UIntNormalized;
        ResetMappedTexturesLocked();
        frame.Close();
        capture_framepool_.Recreate(d3d11_direct_device_, frame_pixel_format_,
                                    2, frame_size);
        capture_frame_size_ = frame_size;
        return;
      }
    }

    auto& staging = d3d11_texture_mapped_[staging_slot_index_];
    staging_slot_index_ = (staging_slot_index_ + 1) % kStagingSlotCount;
    const auto format = pq ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
    if (staging) {
      D3D11_TEXTURE2D_DESC previous{};
      staging->GetDesc(&previous);
      if (previous.Format != format) staging = nullptr;
    }
    if (!staging) {
      HRESULT tex_hr = CreateMappedTexture(
          content, format, staging,
          static_cast<unsigned int>(frame_size.Width),
          static_cast<unsigned int>(frame_size.Height));
      if (FAILED(tex_hr)) {
        ReportFrameFailure(tex_hr);
        return;
      }
    }

    d3d11_device_context_->CopyResource(staging.get(), content);

    D3D11_MAPPED_SUBRESOURCE map_result;
    HRESULT hr = d3d11_device_context_->Map(
        staging.get(), 0, D3D11_MAP_READ,
        0 /*coz we use CreateFreeThreaded, so we cant use flags
             D3D11_MAP_FLAG_DO_NOT_WAIT*/
        ,
        &map_result);
    if (FAILED(hr)) {
      ReportFrameFailure(hr);
      return;
    }
    last_delivered_frame_at_ = now;
    has_delivered_frame_ = true;

    {
      struct UnmapOnExit {
        ID3D11DeviceContext* context;
        ID3D11Texture2D* texture;
        ~UnmapOnExit() { context->Unmap(texture, 0); }
      } unmap{d3d11_device_context_.get(), staging.get()};
      // copy data from map_result.pData
      if (map_result.pData && observer_) {
        CURSORINFO cursor{};
        cursor.cbSize = sizeof(cursor);
        const bool cursor_captured =
            last_show_cursor_ && GetCursorInfo(&cursor) && cursor.hCursor &&
            (cursor.flags & CURSOR_SHOWING) != 0 &&
            (target_.is_window ||
             MonitorFromPoint(cursor.ptScreenPos, MONITOR_DEFAULTTONULL) ==
                 target_.hmonitor);
        observer_->OnFrame(
            wgc_session_frame{static_cast<unsigned int>(frame_size.Width),
                              static_cast<unsigned int>(frame_size.Height),
                              map_result.RowPitch,
                              const_cast<const unsigned char*>(
                                  (unsigned char*)map_result.pData),
                              cursor_captured, pq, fp16_frame && display_hdr_},
            id_);
        frame_failure_reported_ = false;
      }
    }
  } catch (const winrt::hresult_error& error) {
    ReportFrameFailure(error.code());
  } catch (...) {
    ReportFrameFailure(E_FAIL);
  }
}

void WgcSessionImpl::ReportFrameFailure(HRESULT error) {
  if (frame_failure_reported_) return;
  frame_failure_reported_ = true;
  LOG_WARN("WGC: frame processing failed, hr=0x{:08X}", static_cast<uint32_t>(error));
  // Let both normal and secure capture advance to GDI rather than replay a
  // stale image indefinitely after a readback/device failure.
  if (observer_) observer_->OnFrame({}, id_);
}

void WgcSessionImpl::OnClosed(
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem const& sender,
    winrt::Windows::Foundation::IInspectable const&) {
  std::lock_guard locker(lock_);
  if (!is_running_ || sender != capture_item_) return;
  if (observer_) observer_->OnFrame({}, id_);
  const bool was_paused = is_paused_;
  try {
    CleanUpLocked();
    is_paused_ = was_paused;
    if (InitializeLocked() == 0) {
      int ret = StartCaptureLocked(last_show_cursor_);
      if (ret == 0) {
        OutputDebugStringW(L"WgcSessionImpl::OnClosed: auto recovered");
      } else {
        OutputDebugStringW(L"WgcSessionImpl::OnClosed: recover Start failed");
      }
    } else {
      OutputDebugStringW(
          L"WgcSessionImpl::OnClosed: recover Initialize failed");
    }
  } catch (...) {
    OutputDebugStringW(L"WgcSessionImpl::OnClosed: exception during recover");
  }
}

int WgcSessionImpl::InitializeLocked() {
  if (is_initialized_) return 0;

  ResetMappedTexturesLocked();
  d3d11_device_context_ = nullptr;
  d3d11_direct_device_ = nullptr;
  capture_frame_size_ = {};

  if (!(d3d11_direct_device_ = CreateD3D11Device())) {
    LOG_ERROR("AE_D3D_CREATE_DEVICE_FAILED");
    return 1;
  }

  try {
    if (target_.is_window)
      capture_item_ = CreateCaptureItemForWindow(target_.hwnd);
    else
      capture_item_ = CreateCaptureItemForMonitor(target_.hmonitor);
    if (!capture_item_) {
      LOG_ERROR("WGC: create capture item returned null");
      return 86;
    }

    // Set up
    d3d11_device_ =
        GetDXGIInterfaceFromObject<ID3D11Device>(d3d11_direct_device_);
    d3d11_device_->GetImmediateContext(d3d11_device_context_.put());

  } catch (const winrt::hresult_error& error) {
    LOG_ERROR("WGC: create capture item failed, hr=0x{:08X}, thread={}",
              static_cast<uint32_t>(error.code().value), GetCurrentThreadId());
    return 86;
  } catch (...) {
    return 86;
  }

  is_initialized_ = true;

  return 0;
}

void WgcSessionImpl::CleanUpLocked() {
  StopLocked();

  scrgb_normalizer_.reset();
  capture_item_ = nullptr;
  ResetMappedTexturesLocked();
  d3d11_device_context_ = nullptr;
  d3d11_device_ = nullptr;
  d3d11_direct_device_ = nullptr;
  capture_frame_size_ = {};
  pool_hdr_ = false;
  display_hdr_ = false;
  hdr_capture_disabled_ = false;
  sdr_white_level_ = 0;
  next_color_query_tick_ = 0;
  frame_pixel_format_ =
      winrt::Windows::Graphics::DirectX::DirectXPixelFormat::
          B8G8R8A8UIntNormalized;
  is_initialized_ = false;
  is_paused_ = false;
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM w_param,
                            LPARAM l_param) {
  return DefWindowProc(window, message, w_param, l_param);
}

// void WgcSessionImpl::message_func() {
//   const std::wstring kClassName = L"am_fake_window";

//   WNDCLASS wc = {};

//   wc.style = CS_HREDRAW | CS_VREDRAW;
//   wc.lpfnWndProc = DefWindowProc;
//   wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
//   wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW);
//   wc.lpszClassName = kClassName.c_str();

//   if (!::RegisterClassW(&wc)) return;

//   hwnd_ = ::CreateWindowW(kClassName.c_str(), nullptr, WS_OVERLAPPEDWINDOW,
//   0,
//                           0, 0, 0, nullptr, nullptr, nullptr, nullptr);
//   MSG msg;
//   while (is_running_) {
//     while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
//       if (!is_running_) break;
//       TranslateMessage(&msg);
//       DispatchMessage(&msg);
//     }
//     Sleep(10);
//   }

//   ::CloseWindow(hwnd_);
//   ::DestroyWindow(hwnd_);
// }
}  // namespace crossdesk

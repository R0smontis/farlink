#include "farlink_native_plugin.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <flutter/flutter_engine.h>
#include <flutter/plugin_registrar.h>
#include <flutter/plugin_registrar_windows.h>
#include <flutter/standard_method_codec.h>
#include <flutter_windows.h>
#include <windows.h>
#include <imm.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wincrypt.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "farlink_core.h"
#include "farlink_dxgi_surface.h"
#include "farlink_hdr_presenter.h"
#include "farlink_native_pixel_frame.h"
#include "farlink_raster_mailbox.h"
#include "farlink_remote_frame_win.h"
#include "resource.h"

#pragma comment(lib, "Comctl32.lib")
#pragma comment(lib, "Crypt32.lib")
#pragma comment(lib, "Windowscodecs.lib")

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

namespace {
constexpr char kNativeChannel[] = "cn.farlink.app/native";
constexpr char kHistoryChannel[] = "cn.farlink.app/connection-history";
constexpr size_t kMaximumTextureBytes = 512u * 1024u * 1024u;

using VideoCallbackSetter =
    void(__cdecl*)(FarlinkCore*, FarlinkVideoFrameCallback, void*);
using ShellDragCommand = int32_t(__cdecl*)(FarlinkCore*, void*, const char*);

using farlink::windows_runner::DxgiPresenter;
using farlink::windows_runner::DxgiSurface;
using farlink::windows_runner::HdrLayout;
using farlink::windows_runner::NativePixelFrame;
using farlink::windows_runner::RemoteFrameRequests;
using farlink::windows_runner::VideoSurface;
namespace remote_jpeg = farlink::windows_runner::remote_jpeg;

struct PixelBufferLease {
  std::shared_ptr<const NativePixelFrame> frame;
  FlutterDesktopPixelBuffer buffer{};
};

void ReleasePixelBuffer(void* context) {
  delete static_cast<PixelBufferLease*>(context);
}

struct RemoteFrameCapture {
  std::shared_ptr<NativePixelFrame> pixels;
  VideoSurface surface;
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  int64_t max_width = 0, max_height = 0;
  std::shared_ptr<RemoteFrameRequests> requests;
  std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result;

  flutter::EncodableValue Encode() {
    using Microsoft::WRL::ComPtr;
    using flutter::EncodableValue;
    const UINT width = pixels ? static_cast<UINT>(pixels->width) : surface.width;
    const UINT height = pixels ? static_cast<UINT>(pixels->height) : surface.height;
    const auto size = farlink::windows_runner::FitRemoteFrame(
        width, height, max_width, max_height);
    if (!size.width || !size.height ||
        static_cast<size_t>(width) * height * 4 > kMaximumTextureBytes) return EncodableValue();
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
      return EncodableValue();
    }
    ComPtr<IWICBitmap> bitmap;
    if (pixels) {
      if (FAILED(factory->CreateBitmapFromMemory(
              width, height, GUID_WICPixelFormat32bppRGBA, width * 4,
              width * height * 4, pixels->pixels(), &bitmap))) return EncodableValue();
      pixels.reset();
    } else {
      bitmap = remote_jpeg::ReadSurface(factory.Get(), adapter.Get(), surface.handle,
                                        width, height);
      surface = {};
    }
    auto bytes = remote_jpeg::Encode(factory.Get(), bitmap.Get(), size);
    if (bytes.empty()) return EncodableValue();
    flutter::EncodableMap response;
    response.emplace(EncodableValue("bytes"), EncodableValue(std::move(bytes)));
    response.emplace(EncodableValue("width"), EncodableValue(static_cast<int>(size.width)));
    response.emplace(EncodableValue("height"), EncodableValue(static_cast<int>(size.height)));
    return EncodableValue(std::move(response));
  }

  static void CALLBACK Run(PTP_CALLBACK_INSTANCE, void* context) {
    std::unique_ptr<RemoteFrameCapture> capture(static_cast<RemoteFrameCapture*>(context));
    flutter::EncodableValue response;
    if (capture->requests->IsRegistered() &&
        SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
      try {
        response = capture->Encode();
      } catch (const std::bad_alloc&) {
        // Return a null frame on allocation failure.
      }
      CoUninitialize();
    }
    // Flutter's Windows reply handler supports background threads. The
    // job owns its leases and never dereferences the plugin or registrar.
    capture->requests->Finish([&](bool registered) {
      if (registered) capture->result->Success(response);
      else capture->result->Success();
    });
  }
};

class VideoTextureState final {
 public:
  VideoTextureState(flutter::TextureRegistrar* registrar, std::string remote_id)
      : registrar_(registrar), remote_id_(std::move(remote_id)) {}

  ~VideoTextureState() { Deactivate(); }

  bool EnableDxgi(IDXGIAdapter* adapter) {
    auto presenter = std::make_unique<DxgiPresenter>();
    if (!presenter->Initialize(adapter)) return false;
    adapter_ = adapter;
    presenter_ = std::move(presenter);
    return true;
  }

  void DisableDxgi() {
    presenter_.reset();
    adapter_.Reset();
  }

  int LayoutHdr(HWND window, RECT bounds, bool visible, const HdrLayout& layout) {
    if (!presenter_) return -1;
    bool redraw = false;
    const int status = hdr_.Layout(window, bounds, visible, layout, redraw);
    if (redraw) {
      std::lock_guard lock(pending_mutex_);
      redraw_hdr_ = true;
      pending_cv_.notify_one();
    }
    return status;
  }

  auto HdrLevels() { return hdr_.Luminance(); }

  bool SubmitGpu(const char* remote_id, const FarlinkD3D11Frame& frame) {
    if (!presenter_ || !remote_id || remote_id_ != remote_id) return false;
    std::lock_guard lock(pending_mutex_);
    if (stop_worker_) return false;
    VideoSurface surface;
    if (!presenter_->Import(frame, surface)) return false;
    surface.retain = frame.retain;
    if (frame.hdr10_texture) {
      hdr_.Present(static_cast<ID3D11Device*>(frame.device),
                   static_cast<ID3D11Texture2D*>(frame.hdr10_texture), frame.width, frame.height,
                   frame.owner, frame.retain, frame.release);
    }
    pending_surface_ = std::move(surface);
    QueueLocked();
    return true;
  }

  const FlutterDesktopGpuSurfaceDescriptor* AcquireSurface() {
    std::unique_lock lock(mutex_);
    if (!active_) return nullptr;
    auto frame = ready_.Take(Clock::now());
    if (!frame) return descriptor_.handle ? &descriptor_ : nullptr;
    // Both publishes may have scheduled the same Flutter frame. Request a
    // distinct raster pass for the second, even if the stream now goes idle.
    const bool rearm = frame->producer && ready_.NeedsNextPass();
    lock.unlock();
    // The engine can hold its texture registry while calling AcquireSurface.
    // Never call the registrar back synchronously from that callback.
    if (rearm) {
      std::lock_guard pending(pending_mutex_);
      if (!stop_worker_) {
        raster_again_ = true;
        pending_cv_.notify_one();
      }
    }

    // Only the raster thread writes the stable ANGLE texture. Keep the GPU
    // fence wait out of the publication lock so the worker can hand off N+1.
    HANDLE handle = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    const bool stable = presenter_->PresentToStable(*frame, &handle, &format);
    lock.lock();
    if (!active_) return nullptr;
    descriptor_.struct_size = sizeof(descriptor_);
    descriptor_.visible_width = descriptor_.width = frame->width;
    descriptor_.visible_height = descriptor_.height = frame->height;
    // A completed stable copy no longer needs the decoder slot. Only direct
    // handles need pinning through ANGLE's rebind on the next acquisition.
    previous_direct_ = std::move(direct_);
    direct_.reset();
    if (!stable) {
      handle = frame->handle;
      format = frame->upload ? frame->upload->format : DXGI_FORMAT_B8G8R8A8_UNORM;
      direct_ = std::move(frame);
    }
    descriptor_.handle = handle;
    descriptor_.format = format == DXGI_FORMAT_R8G8B8A8_UNORM
        ? kFlutterDesktopPixelFormatRGBA8888 : kFlutterDesktopPixelFormatBGRA8888;
    RecordAcquisition();
    return &descriptor_;
  }

  int32_t RasterFps(const char* remote_id) {
    if (!remote_id || remote_id_ != remote_id) return -1;
    // Diagnostics run on the platform thread. A busy raster pass must
    // never hold up window messages for a frame-rate sample.
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !active_ || !published_once_) return -1;
    return Clock::now() - last_acquired_ >= std::chrono::seconds(1) ? 0 : fps_;
  }

  void SetTextureId(int64_t texture_id) {
    std::lock_guard lock(mutex_);
    texture_id_ = texture_id;
  }

  bool PinRemoteFrame(int64_t texture_id, RemoteFrameCapture& capture) {
    std::lock_guard lock(mutex_);
    if (!active_ || texture_id_ != texture_id) return false;
    if (latest_frame_) {
      capture.pixels = latest_frame_;
      return true;
    }
    if (!latest_surface_.handle) return false;
    capture.adapter = adapter_;
    capture.surface = latest_surface_.Pin();
    return capture.surface.handle != nullptr;
  }

  void Deactivate() {
    {
      std::lock_guard lock(pending_mutex_);
      stop_worker_ = true;
      pending_ready_ = false;
      pending_surface_.reset();
    }
    hdr_.Clear();
    pending_cv_.notify_all();
    if (worker_.joinable()) {
      worker_.join();
    }
    std::lock_guard lock(mutex_);
    active_ = false;
    latest_frame_.reset();
    latest_surface_ = {};
  }

  const FlutterDesktopPixelBuffer* CopyPixelBuffer() {
    std::lock_guard lock(mutex_);
    if (!active_ || !latest_frame_) return nullptr;
    auto* lease = new (std::nothrow) PixelBufferLease;
    if (!lease) return nullptr;
    lease->frame = latest_frame_;
    if (pixel_updated_) {
      RecordAcquisition();
      pixel_updated_ = false;
    }
    lease->buffer.buffer = lease->frame->pixels();
    lease->buffer.width = lease->frame->width;
    lease->buffer.height = lease->frame->height;
    lease->buffer.release_callback = ReleasePixelBuffer;
    lease->buffer.release_context = lease;
    return &lease->buffer;
  }

  void Submit(const char* remote_id, const uint8_t* nv12, size_t nv12_size,
              int32_t width, int32_t height) {
    if (!remote_id || remote_id_ != remote_id || !nv12 ||
        width <= 0 || height <= 0 || (width & 1) || (height & 1) ||
        width > 16384 || height > 16384) {
      return;
    }
    const size_t w = static_cast<size_t>(width);
    const size_t h = static_cast<size_t>(height);
    if (w > std::numeric_limits<size_t>::max() / h) return;
    const size_t pixels = w * h;
    if (pixels > std::numeric_limits<size_t>::max() / 4 ||
        pixels > std::numeric_limits<size_t>::max() - pixels / 2) {
      return;
    }
    const size_t nv12_required = pixels + pixels / 2;
    const size_t rgba_size = pixels * 4;
    const bool is_bgra = nv12_size == rgba_size;
    if ((!is_bgra && nv12_size < nv12_required) ||
        rgba_size > kMaximumTextureBytes) {
      return;
    }
    const size_t copy_bytes = is_bgra ? rgba_size : nv12_required;

    // Decouple MiniRTC's decode thread from 2K/4K RGBA conversion using a
    // 1-slot latest-frame mailbox (drop-stale) so the decoder never builds
    // backlog and CopyPixelBuffer() never waits behind conversion.
    {
      std::lock_guard lock(pending_mutex_);
      if (stop_worker_) return;
      pending_surface_.reset();
      pending_buf_.resize(copy_bytes);
      std::memcpy(pending_buf_.data(), nv12, copy_bytes);
      pending_w_ = w;
      pending_h_ = h;
      pending_is_bgra_ = is_bgra;
      QueueLocked();
    }
  }

 private:
  using Clock = std::chrono::steady_clock;

  void RecordAcquisition() {
    const auto now = Clock::now();
    if (last_acquired_ == Clock::time_point{} || now - last_acquired_ >= std::chrono::seconds(1)) {
      window_start_ = now;
      acquired_ = 0;
      fps_ = -1;
    } else {
      ++acquired_;
      const double elapsed = std::chrono::duration<double>(now - window_start_).count();
      if (elapsed >= 1.0) {
        fps_ = static_cast<int32_t>(std::lround(acquired_ / elapsed));
        acquired_ = 0;
        window_start_ = now;
      }
    }
    last_acquired_ = now;
  }

  void QueueLocked() {
    if (!worker_.joinable()) worker_ = std::thread([this] { WorkerLoop(); });
    pending_ready_ = true;
    pending_cv_.notify_one();
  }

  void PublishSurface(VideoSurface surface) {
    {
      std::lock_guard lock(mutex_);
      if (!active_ || !registrar_) return;
      latest_surface_ = surface.Pin();
      ready_.Publish(std::move(surface), Clock::now());
      published_once_ = true;
    }
    // Registration stays alive until Deactivate joins this worker. Never
    // hold the same lock needed by the raster callback across engine calls.
    registrar_->MarkTextureFrameAvailable(texture_id_);
  }

  void WorkerLoop() {
    std::vector<uint8_t> working_buf;
    while (true) {
      size_t w = 0, h = 0;
      bool is_bgra = false;
      std::optional<VideoSurface> surface;
      {
        std::unique_lock lock(pending_mutex_);
        pending_cv_.wait(lock, [this] {
          return pending_ready_ || raster_again_ || redraw_hdr_ || stop_worker_;
        });
        if (stop_worker_) return;
        if (raster_again_) {
          raster_again_ = false;
          lock.unlock();
          registrar_->MarkTextureFrameAvailable(texture_id_);
          lock.lock();
          if (stop_worker_) return;
          if (!pending_ready_ && !redraw_hdr_) continue;
        }
        if (redraw_hdr_) {
          redraw_hdr_ = false;
          lock.unlock();
          const bool retry = hdr_.Redraw();
          lock.lock();
          if (stop_worker_) return;
          if (retry && !pending_ready_) {
            // DXGI may have both buffers in flight. A new live frame can
            // satisfy this request without another pass on the worker.
            redraw_hdr_ = true;
            pending_cv_.wait_for(lock, std::chrono::milliseconds(8),
                                 [this] { return pending_ready_ || stop_worker_; });
          }
          if (stop_worker_) return;
          if (!pending_ready_) continue;
        }
        if (pending_surface_) {
          surface.swap(pending_surface_);
        } else {
          working_buf.swap(pending_buf_);
          w = pending_w_;
          h = pending_h_;
          is_bgra = pending_is_bgra_;
        }
        pending_ready_ = false;
      }
      if (surface) {
        if (presenter_->Finish(*surface)) PublishSurface(std::move(*surface));
        continue;
      }
      if (presenter_ && is_bgra) {
        VideoSurface upload;
        if (presenter_->Upload(working_buf.data(), static_cast<UINT>(w), static_cast<UINT>(h),
                               true, upload)) PublishSurface(std::move(upload));
        continue;
      }
      const size_t rgba_size = w * h * 4;
      std::shared_ptr<NativePixelFrame> writable;
      {
        std::lock_guard lock(mutex_);
        if (!active_ || !registrar_) return;
        // Pick a free pool slot that is NOT latest_frame_ and has no active
        // Flutter raster lease, so we can safely convert completely outside
        // mutex_ with zero contention against CopyPixelBuffer().
        size_t chosen = frame_pool_.size();
        for (size_t i = 0; i < frame_pool_.size(); ++i) {
          const auto& candidate = frame_pool_[i];
          if (candidate && (candidate == latest_frame_ || candidate.use_count() > 1)) {
            continue;
          }
          if (chosen == frame_pool_.size()) chosen = i;
          if (candidate && candidate->HasRgbaCapacity(rgba_size)) {
            chosen = i;
            break;
          }
        }
        if (chosen == frame_pool_.size()) continue;
        if (!frame_pool_[chosen]) {
          frame_pool_[chosen] = std::make_shared<NativePixelFrame>();
        }
        writable = frame_pool_[chosen];
      }
      const bool ok = is_bgra
          ? writable->WriteBgra(working_buf.data(), w, h)
          : writable->WriteNv12(working_buf.data(), w, h);
      if (!ok) continue;
      if (presenter_) {
        VideoSurface upload;
        if (presenter_->Upload(writable->pixels(), static_cast<UINT>(w), static_cast<UINT>(h),
                               false, upload)) PublishSurface(std::move(upload));
        continue;
      }
      {
        std::lock_guard lock(mutex_);
        if (!active_ || !registrar_) return;
        latest_frame_ = std::move(writable);
        pixel_updated_ = published_once_ = true;
      }
      registrar_->MarkTextureFrameAvailable(texture_id_);
    }
  }

  std::mutex mutex_;
  flutter::TextureRegistrar* registrar_ = nullptr;
  const std::string remote_id_;
  int64_t texture_id_ = -1;
  bool active_ = true;
  std::array<std::shared_ptr<NativePixelFrame>, 4> frame_pool_{};
  std::shared_ptr<NativePixelFrame> latest_frame_;
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter_;
  VideoSurface latest_surface_;
  std::unique_ptr<DxgiPresenter> presenter_;
  farlink::windows_runner::HdrPresenter hdr_;
  farlink::windows_runner::RasterMailbox<DxgiSurface> ready_;
  std::optional<DxgiSurface> direct_, previous_direct_;
  FlutterDesktopGpuSurfaceDescriptor descriptor_{};
  Clock::time_point window_start_{}, last_acquired_{};
  int32_t fps_ = -1;
  int acquired_ = 0;
  bool pixel_updated_ = false, published_once_ = false;

  std::mutex pending_mutex_;
  std::optional<VideoSurface> pending_surface_;
  std::condition_variable pending_cv_;
  std::thread worker_;
  std::vector<uint8_t> pending_buf_;
  size_t pending_w_ = 0;
  size_t pending_h_ = 0;
  bool pending_is_bgra_ = false;
  bool pending_ready_ = false;
  bool redraw_hdr_ = false;
  bool raster_again_ = false;
  bool stop_worker_ = false;
};

class VideoRegistrationRegistry final {
 public:
  static VideoRegistrationRegistry& Instance() {
    static VideoRegistrationRegistry registry;
    return registry;
  }

  uintptr_t Insert(const std::shared_ptr<VideoTextureState>& state) {
    std::lock_guard lock(mutex_);
    const auto token = ++last_token_;
    states_.emplace(token, state);
    return token;
  }

  void Remove(uintptr_t token) {
    std::lock_guard lock(mutex_);
    states_.erase(token);
  }

  std::shared_ptr<VideoTextureState> Find(uintptr_t token) {
    std::lock_guard lock(mutex_);
    const auto found = states_.find(token);
    return found == states_.end() ? nullptr : found->second;
  }

 private:
  std::mutex mutex_;
  uintptr_t last_token_ = 0;
  std::unordered_map<uintptr_t, std::shared_ptr<VideoTextureState>> states_;
};

int32_t OnGpuFrame(void* user_data, const char* remote_id, const FarlinkD3D11Frame* frame) {
  auto state = VideoRegistrationRegistry::Instance().Find(reinterpret_cast<uintptr_t>(user_data));
  return state && frame && state->SubmitGpu(remote_id, *frame) ? 1 : 0;
}

int32_t RasterFps(void* user_data, const char* remote_id) {
  auto state = VideoRegistrationRegistry::Instance().Find(reinterpret_cast<uintptr_t>(user_data));
  return state ? state->RasterFps(remote_id) : -1;
}

void __cdecl OnVideoFrame(void* user_data, const char* remote_id,
                          int32_t width, int32_t height,
                          const uint8_t* nv12_data, size_t nv12_size,
                          void* /* native_pixel_buffer */, uint64_t /* sequence */) {
  auto state = VideoRegistrationRegistry::Instance().Find(
      reinterpret_cast<uintptr_t>(user_data));
  if (state) state->Submit(remote_id, nv12_data, nv12_size, width, height);
}

const flutter::EncodableValue* FindValue(const flutter::EncodableMap& map,
                                         const char* key) {
  const auto found = map.find(flutter::EncodableValue(std::string(key)));
  return found == map.end() ? nullptr : &found->second;
}

bool ReadString(const flutter::EncodableMap& map, const char* key,
                std::string* output) {
  const auto* value = FindValue(map, key);
  if (!value) return false;
  const auto* text = std::get_if<std::string>(value);
  if (!text) return false;
  *output = *text;
  return true;
}

bool ReadInt64(const flutter::EncodableMap& map, const char* key,
               int64_t* output) {
  const auto* value = FindValue(map, key);
  if (!value) return false;
  if (const auto* number = std::get_if<int64_t>(value)) {
    *output = *number;
    return true;
  }
  if (const auto* number = std::get_if<int32_t>(value)) {
    *output = *number;
    return true;
  }
  return false;
}

bool ReadBool(const flutter::EncodableMap& map, const char* key, bool* output) {
  const auto* value = FindValue(map, key);
  if (!value) return false;
  if (const auto* flag = std::get_if<bool>(value)) {
    *output = *flag;
    return true;
  }
  return false;
}

bool ReadDouble(const flutter::EncodableMap& map, const char* key,
                double* output) {
  const auto* value = FindValue(map, key);
  if (!value) return false;
  if (const auto* number = std::get_if<double>(value)) {
    *output = *number;
    return true;
  }
  if (const auto* number = std::get_if<int64_t>(value)) {
    *output = static_cast<double>(*number);
    return true;
  }
  if (const auto* number = std::get_if<int32_t>(value)) {
    *output = static_cast<double>(*number);
    return true;
  }
  return false;
}

std::wstring Utf8ToWide(const std::string& utf8) {
  if (utf8.empty()) return L"Farlink";
  const int required = MultiByteToWideChar(
      CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (required <= 0) return L"Farlink";
  std::wstring out(static_cast<size_t>(required), L'\0');
  const int written = MultiByteToWideChar(
      CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), required);
  if (written <= 0) return L"Farlink";
  return out;
}

template <typename Fn>
Fn LoadProc(const wchar_t* module_name, const char* proc_name) {
  const HMODULE mod = GetModuleHandleW(module_name);
  if (!mod) return nullptr;
  const FARPROC proc = GetProcAddress(mod, proc_name);
  if (!proc) return nullptr;
  Fn fn = nullptr;
  std::memcpy(&fn, &proc, sizeof(fn));
  return fn;
}

struct FlutterDesktopViewControllerPropertiesLocal {
  int width;
  int height;
};

using EngineForIdFn = FlutterDesktopEngineRef (*)(int64_t);
using CreateViewControllerFn = FlutterDesktopViewControllerRef (*)(
    FlutterDesktopEngineRef, const FlutterDesktopViewControllerPropertiesLocal*);
using GetSystemMetricsForDpiFn = int(WINAPI*)(int, UINT);

int GetSystemMetricsDpi(int index, UINT dpi) {
  static const auto fn =
      LoadProc<GetSystemMetricsForDpiFn>(L"user32.dll", "GetSystemMetricsForDpi");
  if (fn && dpi > 0) {
    return fn(index, dpi);
  }
  return GetSystemMetrics(index);
}

UINT SafeDpiForWindow(HWND hwnd) {
  if (!hwnd) return 96;
  const UINT dpi = FlutterDesktopGetDpiForHWND(hwnd);
  return dpi > 0 ? dpi : 96;
}

void ApplyDarkFrameAndExtendTop(HWND hwnd) {
  if (!hwnd) return;
  const BOOL dark = TRUE;
  DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
  const MARGINS margins = {0, 0, 1, 0};
  DwmExtendFrameIntoClientArea(hwnd, &margins);
}

void ApplyWindowOpacityAndTopmost(HWND hwnd, bool enabled, double opacity,
                                  const RECT* target_rect) {
  if (!hwnd) return;
  LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
  const double clamped = std::clamp(opacity, 0.2, 1.0);
  if (enabled && clamped < 0.999) {
    if ((ex_style & WS_EX_LAYERED) == 0) {
      SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex_style | WS_EX_LAYERED);
    }
    const BYTE alpha = static_cast<BYTE>(std::clamp(std::lround(clamped * 255.0), 50L, 255L));
    SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA);
  } else if ((ex_style & WS_EX_LAYERED) != 0) {
    SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE,
                      ex_style & ~static_cast<LONG_PTR>(WS_EX_LAYERED));
  }

  const HWND z_order = enabled ? HWND_TOPMOST : HWND_NOTOPMOST;
  if (target_rect) {
    SetWindowPos(hwnd, z_order, target_rect->left, target_rect->top,
                 target_rect->right - target_rect->left,
                 target_rect->bottom - target_rect->top,
                 SWP_NOACTIVATE | SWP_FRAMECHANGED);
  } else {
    SetWindowPos(hwnd, z_order, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  }
}

HCURSOR SystemCursor(const std::string& shape) {
  if (shape == "none") return nullptr;
  LPCWSTR id = IDC_ARROW;
  if (shape == "pointer" || shape == "grab" || shape == "alias" || shape == "copy") {
    id = IDC_HAND;
  } else if (shape == "text") {
    id = IDC_IBEAM;
  } else if (shape == "move" || shape == "all_scroll" || shape == "grabbing") {
    id = IDC_SIZEALL;
  } else if (shape == "ew_resize" || shape == "col_resize" ||
             shape == "e_resize" || shape == "w_resize") {
    id = IDC_SIZEWE;
  } else if (shape == "ns_resize" || shape == "row_resize" ||
             shape == "n_resize" || shape == "s_resize") {
    id = IDC_SIZENS;
  } else if (shape == "nesw_resize" || shape == "ne_resize" || shape == "sw_resize") {
    id = IDC_SIZENESW;
  } else if (shape == "nwse_resize" || shape == "nw_resize" || shape == "se_resize") {
    id = IDC_SIZENWSE;
  } else if (shape == "crosshair") {
    id = IDC_CROSS;
  } else if (shape == "wait") {
    id = IDC_WAIT;
  } else if (shape == "progress") {
    id = IDC_APPSTARTING;
  } else if (shape == "not_allowed" || shape == "no_drop") {
    id = IDC_NO;
  } else if (shape == "help") {
    id = IDC_HELP;
  }
  return LoadCursorW(nullptr, id);
}

HCURSOR BitmapCursor(const flutter::EncodableMap& args,
                     const std::string& encoded, UINT dpi) {
  using Microsoft::WRL::ComPtr;
  if (encoded.empty() || encoded.size() > 128 * 1024 || encoded.size() % 4) {
    return nullptr;
  }
  DWORD size = static_cast<DWORD>(encoded.size() / 4 * 3);
  std::vector<BYTE> bytes(size);
  if (!CryptStringToBinaryA(encoded.data(), static_cast<DWORD>(encoded.size()),
                            CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT,
                            bytes.data(), &size, nullptr, nullptr)) {
    return nullptr;
  }
  int64_t width = 0, height = 0, hot_x = 0, hot_y = 0;
  double image_scale = 1.0;
  ReadInt64(args, "imageWidth", &width);
  ReadInt64(args, "imageHeight", &height);
  ReadInt64(args, "hotspotX", &hot_x);
  ReadInt64(args, "hotspotY", &hot_y);
  ReadDouble(args, "imageScale", &image_scale);
  if (!std::isfinite(image_scale) || image_scale < 0.25 || image_scale > 8.0) {
    return nullptr;
  }

  ComPtr<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                              CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
    return nullptr;
  }
  ComPtr<IWICBitmapSource> source;
  if (width > 0 && width <= 128 && height > 0 && height <= 128 &&
      size == static_cast<DWORD>(width * height * 4)) {
    // Core snapshots contain straight RGBA8, already expanded from the wire RLE.
    ComPtr<IWICBitmap> bitmap;
    if (FAILED(factory->CreateBitmapFromMemory(
            static_cast<UINT>(width), static_cast<UINT>(height),
            GUID_WICPixelFormat32bppRGBA, static_cast<UINT>(width * 4), size,
            bytes.data(), &bitmap))) {
      return nullptr;
    }
    source = std::move(bitmap);
  } else {
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT w = 0, h = 0;
    if (FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(bytes.data(), size)) ||
        FAILED(factory->CreateDecoder(GUID_ContainerFormatPng, nullptr, &decoder)) ||
        FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h)) ||
        !w || !h || w > 128 || h > 128) {
      return nullptr;
    }
    width = w;
    height = h;
    source = std::move(frame);
  }
  ComPtr<IWICBitmapSource> bgra;
  if (FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppPBGRA, source.Get(), &bgra))) {
    return nullptr;
  }
  const double scale = static_cast<double>(dpi) / (96.0 * image_scale);
  const LONG w = std::clamp(std::lround(static_cast<double>(width) * scale), 1L, 512L);
  const LONG h = std::clamp(std::lround(static_cast<double>(height) * scale), 1L, 512L);
  if (w != width || h != height) {
    ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(bgra.Get(), w, h, WICBitmapInterpolationModeFant))) {
      return nullptr;
    }
    bgra = std::move(scaler);
  }

  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = w;
  info.bmiHeader.biHeight = -h;  // top-down
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* pixels = nullptr;
  ICONINFO icon{};  // fIcon == FALSE creates a cursor with a hotspot.
  icon.hbmColor = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
  if (!icon.hbmColor) return nullptr;
  HCURSOR cursor = nullptr;
  if (SUCCEEDED(bgra->CopyPixels(nullptr, w * 4, w * h * 4, static_cast<BYTE*>(pixels)))) {
    const auto hotspot = [](int64_t point, int64_t extent, LONG scaled) {
      point = std::clamp<int64_t>(point, 0, extent - 1);
      return static_cast<DWORD>(std::min<int64_t>(scaled - 1, (point * scaled + extent / 2) / extent));
    };
    icon.xHotspot = hotspot(hot_x, width, w);
    icon.yHotspot = hotspot(hot_y, height, h);
    // 32-bit color bitmaps carry their own alpha channel. An all-zero AND
    // mask lets Windows alpha-blend the PBGRA pixels; an all-ones mask would
    // erase every pixel of a cursor bitmap from macOS.
    const std::vector<BYTE> mask(static_cast<size_t>((w + 15) / 16 * 2 * h), 0x00);
    icon.hbmMask = CreateBitmap(w, h, 1, 1, mask.data());
    if (icon.hbmMask) {
      cursor = CreateIconIndirect(&icon);
      DeleteObject(icon.hbmMask);
    }
  }
  DeleteObject(icon.hbmColor);
  return cursor;
}

// Set only the control HWND's grouping key. Leaving the shared case unset
// preserves the identity of the installed shortcut and its pinned icon.
bool SetSessionTaskbarGroup(HWND hwnd, bool separate) {
  Microsoft::WRL::ComPtr<IPropertyStore> properties;
  if (FAILED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&properties)))) {
    return false;
  }
  PROPVARIANT id{};
  if (separate && FAILED(InitPropVariantFromString(L"Farlink.Desktop.Control", &id))) {
    return false;
  }
  const HRESULT hr = properties->SetValue(PKEY_AppUserModel_ID, id);
  PropVariantClear(&id);
  return SUCCEEDED(hr);
}

constexpr wchar_t kSessionWindowClassName[] = L"FARLINK_SESSION_WINDOW";
constexpr wchar_t kAboutWindowClassName[] = L"FARLINK_ABOUT_WINDOW";
constexpr wchar_t kHistoryWindowClassName[] = L"FARLINK_HISTORY_WINDOW";
constexpr wchar_t kFileTransferWindowClassName[] = L"FARLINK_FILE_TRANSFER_WINDOW";
constexpr UINT kInterceptedKeyMessage = WM_APP + 102;
}  // namespace

class FarlinkNativePlugin::PointerState final {
 public:
  explicit PointerState(flutter::MethodChannel<flutter::EncodableValue>* channel)
      : channel_(channel) {}

  ~PointerState() { Reset(); }

  void Reset() {
    capture_system_keys_ = false;
    StopKeyHook();
    ClearRemoteCursor();
    Unlock();
    const UINT_PTR id = reinterpret_cast<UINT_PTR>(this);
    if (view_ && view_ != root_) RemoveWindowSubclass(view_, WindowProc, id);
    if (root_) RemoveWindowSubclass(root_, WindowProc, id);
    root_ = nullptr;
    view_ = nullptr;
  }

  bool SetSystemKeyCapture(bool enabled, HWND hwnd, HWND view) {
    if (!enabled) {
      capture_system_keys_ = false;
      StopKeyHook();
      return true;
    }
    if (!Attach(hwnd, view)) return false;
    capture_system_keys_ = true;
    if (StartKeyHook()) return true;
    capture_system_keys_ = false;
    return false;
  }

  bool SetLock(bool enabled, HWND hwnd, HWND view) {
    if (!enabled) {
      // The method result acknowledges a requested unlock. A second async
      // notification can race the next lock when Alt is tapped quickly.
      Unlock(false);
      ApplyCursor();
      return true;
    }
    if (!hwnd || GetForegroundWindow() != hwnd || !Attach(hwnd, view)) return false;
    SetFocus(view);
    if (GetFocus() != view) return false;
    if (pointer_locked_) return true;
    // Preserve legacy mouse buttons/wheel for Flutter while collecting raw motion.
    RAWINPUTDEVICE device{0x01, 0x02, 0, hwnd};
    if (!RegisterRawInputDevices(&device, 1, sizeof(device))) return false;
    raw_input_registered_ = true;
    locked_hwnd_ = hwnd;
    if (!CenterPointer()) {
      Unlock();
      return false;
    }
    do {
      ++cursor_hidden_for_lock_;
    } while (ShowCursor(FALSE) >= 0);
    SetCursor(nullptr);
    pointer_locked_ = true;
    NotifyLock();
    return true;
  }

  void SetRemoteCursor(const flutter::EncodableMap& args, HWND hwnd, HWND view) {
    bool active = false, visible = true;
    ReadBool(args, "active", &active);
    if (!active || !Attach(hwnd, view)) {
      ClearRemoteCursor();
      return;
    }
    ReadBool(args, "visible", &visible);
    remote_active_ = true;
    remote_cursor_ = nullptr;
    if (visible) {
      const auto* image = FindValue(args, "imageBase64");
      const auto* encoded = image ? std::get_if<std::string>(image) : nullptr;
      if (encoded && !encoded->empty()) {
        int64_t sequence = 0;
        ReadInt64(args, "imageSeq", &sequence);
        const UINT dpi = SafeDpiForWindow(hwnd);
        if (!custom_cursor_ || !sequence || sequence != image_sequence_ || dpi != image_dpi_) {
          ReleaseBitmap();
          custom_cursor_ = BitmapCursor(args, *encoded, dpi);
          image_sequence_ = sequence;
          image_dpi_ = dpi;
        }
        remote_cursor_ = custom_cursor_;
      }
      if (!remote_cursor_) {
        std::string shape;
        ReadString(args, "shape", &shape);
        remote_cursor_ = SystemCursor(shape);
      }
    }
    ApplyCursor();
  }

 private:
  bool Attach(HWND hwnd, HWND view) {
    if (!hwnd || !view) return false;
    if (root_ == hwnd && view_ == view) return true;
    Reset();
    // Flutter consumes WM_SETCURSOR on its own child HWND. The parent receives
    // WM_INPUT and activation changes, so both must be hooked for either view.
    const UINT_PTR id = reinterpret_cast<UINT_PTR>(this);
    if (!SetWindowSubclass(hwnd, WindowProc, id, 0)) return false;
    if (view != hwnd && !SetWindowSubclass(view, WindowProc, id, 0)) {
      RemoveWindowSubclass(hwnd, WindowProc, id);
      return false;
    }
    root_ = hwnd;
    view_ = view;
    return true;
  }

  bool HasFocus() const {
    if (!root_ || GetForegroundWindow() != root_) return false;
    const HWND focus = GetFocus();
    return focus == root_ || focus == view_;
  }

  // WH_KEYBOARD_LL must use thread ID zero. Windows delivers callbacks on the
  // installing thread. Keep the owner local to that thread and gate every edge
  // on the foreground Flutter window, including during activation transitions.
  bool StartKeyHook() {
    if (!capture_system_keys_ || key_hook_ || !HasFocus()) return true;
    if (hook_owner_) return false;
    key_hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardProc, GetModuleHandleW(nullptr), 0);
    if (!key_hook_) return false;
    hook_owner_ = this;
    // Only the focused remote viewport bypasses local composition. Restore
    // each window's original input context on blur, dialogs and teardown.
    root_ime_ = ImmAssociateContext(root_, nullptr);
    if (view_ != root_) view_ime_ = ImmAssociateContext(view_, nullptr);
    ++capture_generation_;
    return true;
  }

  void StopKeyHook() {
    if (!key_hook_) return;
    hook_owner_ = nullptr;
    UnhookWindowsHookEx(key_hook_);
    key_hook_ = nullptr;
    if (root_ime_ && IsWindow(root_)) ImmAssociateContext(root_, root_ime_);
    if (view_ime_ && IsWindow(view_)) ImmAssociateContext(view_, view_ime_);
    root_ime_ = view_ime_ = nullptr;
    captured_keys_.fill(false);
    // A pending down can be discarded. A down already sent to Dart needs an up
    // even if the physical release now goes to a different window.
    for (size_t key = 0; key < delivered_keys_.size(); ++key) {
      if (delivered_keys_[key]) SendInterceptedKey(static_cast<LPARAM>(key) | kForcedUp);
    }
  }

  static LRESULT CALLBACK KeyboardProc(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION && hook_owner_ && hook_owner_->capture_system_keys_ &&
        hook_owner_->HasFocus() &&
        hook_owner_->InterceptKey(message, *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data))) {
      return 1;
    }
    return CallNextHookEx(nullptr, code, message, data);
  }

  // Pack each edge into a posted message so the low-level hook never calls the
  // Flutter engine or waits for a platform-channel reply.
  static constexpr LPARAM kKeyDown = 1 << 8;
  static constexpr LPARAM kAltDown = 1 << 9;
  static constexpr LPARAM kCtrlDown = 1 << 10;
  static constexpr LPARAM kShiftDown = 1 << 11;
  static constexpr LPARAM kWinDown = 1 << 12;
  // The capture ended with the key still held. The user did not release it.
  static constexpr LPARAM kForcedUp = 1 << 13;

  bool InterceptKey(WPARAM message, const KBDLLHOOKSTRUCT& key) {
    const DWORD vk = key.vkCode;
    if (vk >= captured_keys_.size()) return false;
    const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
    const bool win_key = vk == VK_LWIN || vk == VK_RWIN;
    const bool win_held = captured_keys_[VK_LWIN] || captured_keys_[VK_RWIN];

    // Flutter owns both edges of the ordinary modifiers. In particular, let
    // Ctrl+Alt through even during a Win chord so it can escape pointer lock.
    if (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
        vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
        vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT) return false;
    const bool alt = (key.flags & LLKHF_ALTDOWN) || (GetAsyncKeyState(VK_MENU) & 0x8000);
    const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    // Intercept bare Alt+<key> (and Alt+Shift+<key>) at WH_KEYBOARD_LL so
    // local overlays/shell hotkeys such as NVIDIA Overlay (Alt+R / Alt+Z),
    // Alt+Tab, Alt+Space, and Alt+F4 are forwarded to the remote host instead
    // of firing locally. Ctrl+Alt stays untouched for AltGr, Ctrl+Alt+Del,
    // pointer-lock escape, and local Ctrl+Alt session shortcuts (07-02).
    const bool alt_chord = alt && !ctrl;
    if (!captured_keys_[vk]) {
      if (!down) return false;
      if (ctrl && alt && (pointer_locked_ || vk == VK_DELETE)) {
        return false;
      }
      // TSF IMEs can process printable keys before Flutter even when the
      // IMM context is detached. Own both edges here, but leave Ctrl/AltGr
      // chords to the session shortcut resolver.
      const bool text_key = !ctrl && !alt &&
          ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z') ||
           (vk >= VK_NUMPAD0 && vk <= VK_DIVIDE) || (vk >= VK_OEM_1 && vk <= VK_OEM_3) ||
           (vk >= VK_OEM_4 && vk <= VK_OEM_8) || vk == VK_OEM_102 || vk == VK_SPACE);
      // Consume browser/media/launch keys while the viewport owns input so
      // Windows does not also handle the corresponding local app command.
      const bool consumer_key = vk >= VK_BROWSER_BACK && vk <= VK_LAUNCH_APP2;
      if (!consumer_key && !text_key && !win_key && !win_held && vk != VK_SNAPSHOT && !alt_chord &&
          !(vk == VK_ESCAPE && ctrl)) return false;
      // Do not swallow a repeat/up whose initial down went to the local app.
      if (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000) return false;
    }
    const bool win = (vk == VK_LWIN ? down : captured_keys_[VK_LWIN]) ||
                     (vk == VK_RWIN ? down : captured_keys_[VK_RWIN]);
    LPARAM edge = static_cast<LPARAM>(vk);
    if (down) edge |= kKeyDown;
    if (alt) edge |= kAltDown;
    if (ctrl) edge |= kCtrlDown;
    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) edge |= kShiftDown;
    if (win) edge |= kWinDown;
    if (!PostMessageW(root_, kInterceptedKeyMessage, capture_generation_, edge)) return false;
    captured_keys_[vk] = down;
    return true;
  }

  void SendInterceptedKey(LPARAM edge) {
    const auto vk = static_cast<int32_t>(edge & 0xff);
    const bool down = (edge & kKeyDown) != 0;
    delivered_keys_[static_cast<size_t>(vk)] = down;
    using flutter::EncodableValue;
    flutter::EncodableMap args{
        {EncodableValue("vk"), EncodableValue(vk)},
        {EncodableValue("down"), EncodableValue(down)},
        {EncodableValue("alt"), EncodableValue((edge & kAltDown) != 0)},
        {EncodableValue("ctrl"), EncodableValue((edge & kCtrlDown) != 0)},
        {EncodableValue("shift"), EncodableValue((edge & kShiftDown) != 0)},
        {EncodableValue("win"), EncodableValue((edge & kWinDown) != 0)},
        {EncodableValue("forced"), EncodableValue((edge & kForcedUp) != 0)},
    };
    channel_->InvokeMethod("onInterceptedKey", std::make_unique<EncodableValue>(std::move(args)));
  }

  bool CenterPointer() {
    RECT client{};
    if (!GetClientRect(view_, &client) || IsRectEmpty(&client)) return false;
    center_ = {(client.left + client.right) / 2, (client.top + client.bottom) / 2};
    if (!ClientToScreen(view_, &center_)) return false;
    RECT clip{center_.x, center_.y, center_.x + 1, center_.y + 1};
    return ClipCursor(&clip) && SetCursorPos(center_.x, center_.y);
  }

  void Unlock(bool notify = true) {
    if (locked_hwnd_) {
      ClipCursor(nullptr);
      locked_hwnd_ = nullptr;
    }
    if (raw_input_registered_) {
      RAWINPUTDEVICE remove{0x01, 0x02, RIDEV_REMOVE, nullptr};
      RegisterRawInputDevices(&remove, 1, sizeof(remove));
      raw_input_registered_ = false;
    }
    while (cursor_hidden_for_lock_ > 0) {
      ShowCursor(TRUE);
      --cursor_hidden_for_lock_;
    }
    if (pointer_locked_) {
      pointer_locked_ = false;
      SetCursor(LoadCursorW(nullptr, IDC_ARROW));
      if (notify) NotifyLock();
    }
  }

  void NotifyLock() {
    flutter::EncodableMap args;
    args.emplace(flutter::EncodableValue("locked"), flutter::EncodableValue(pointer_locked_));
    channel_->InvokeMethod("onPointerLockChanged",
                           std::make_unique<flutter::EncodableValue>(std::move(args)));
  }

  void OnRawInput(HRAWINPUT handle) {
    RAWINPUT input{};
    UINT size = sizeof(input);
    if (GetRawInputData(handle, RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) ==
            static_cast<UINT>(-1) || input.header.dwType != RIM_TYPEMOUSE) {
      return;
    }
    const auto& mouse = input.data.mouse;
    POINT pos{};
    if (GetCursorPos(&pos) && (pos.x != center_.x || pos.y != center_.y) &&
        !SetCursorPos(center_.x, center_.y)) {
      Unlock();
      return;
    }
    if ((mouse.usFlags & MOUSE_MOVE_ABSOLUTE) || (!mouse.lLastX && !mouse.lLastY)) return;
    flutter::EncodableMap args;
    args.emplace(flutter::EncodableValue("dx"), flutter::EncodableValue(static_cast<double>(mouse.lLastX)));
    args.emplace(flutter::EncodableValue("dy"), flutter::EncodableValue(static_cast<double>(mouse.lLastY)));
    channel_->InvokeMethod("onRelativeMouseDelta",
                           std::make_unique<flutter::EncodableValue>(std::move(args)));
  }

  HCURSOR ActiveCursor() const { return pointer_locked_ ? nullptr : remote_cursor_; }

  void ApplyCursor() const {
    if (!remote_active_ || pointer_locked_ || GetForegroundWindow() != root_) return;
    POINT pos{};
    if (GetCursorPos(&pos) && WindowFromPoint(pos) == view_) SetCursor(ActiveCursor());
  }

  void ReleaseBitmap() {
    if (!custom_cursor_) return;
    if (GetCursor() == custom_cursor_) SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    DestroyIcon(custom_cursor_);
    custom_cursor_ = nullptr;
  }

  void ClearRemoteCursor() {
    if (remote_active_ && !pointer_locked_ && GetCursor() == remote_cursor_) {
      SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    }
    remote_active_ = false;
    remote_cursor_ = nullptr;
    ReleaseBitmap();
  }

  static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam,
                                      LPARAM lparam, UINT_PTR id, DWORD_PTR) {
    auto* self = reinterpret_cast<PointerState*>(id);
    switch (message) {
      case kInterceptedKeyMessage:
        if (hwnd == self->root_ && self->key_hook_ && wparam == self->capture_generation_ &&
            self->HasFocus()) self->SendInterceptedKey(lparam);
        return 0;
      case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT && (self->pointer_locked_ ||
            (self->remote_active_ && GetForegroundWindow() == self->root_))) {
          SetCursor(self->ActiveCursor());
          return TRUE;
        }
        break;
      case WM_INPUT:
        if (self->pointer_locked_ && hwnd == self->locked_hwnd_) {
          self->OnRawInput(reinterpret_cast<HRAWINPUT>(lparam));
        }
        break;  // Foreground raw input still needs DefWindowProc cleanup.
      case WM_KEYDOWN:
      case WM_SYSKEYDOWN:
        if (self->pointer_locked_ &&
            (GetKeyState(VK_CONTROL) & 0x8000) && (GetKeyState(VK_MENU) & 0x8000)) {
          self->Unlock();
        }
        [[fallthrough]];
      case WM_KEYUP:
      case WM_SYSKEYUP:
        // Some virtual keyboards supply only a VK. Without a scan code
        // Flutter aliases all such keys to the same unknown physical key.
        // Reconstruct only missing codes on the focused session view, and
        // preserve the original extended, repeat, context and release bits.
        if (self->capture_system_keys_ && hwnd == self->view_ &&
            (lparam & 0x00ff0000) == 0 && wparam > 0 && wparam < 256 &&
            wparam != VK_PACKET && wparam != VK_PROCESSKEY) {
          const UINT scan = MapVirtualKeyW(static_cast<UINT>(wparam), MAPVK_VK_TO_VSC_EX);
          lparam |= static_cast<LPARAM>(scan & 0xff) << 16;
          if ((scan & 0xff00) == 0xe000) lparam |= 1L << 24;
        }
        break;
      case WM_SIZE:
      case WM_MOVE:
        if (self->pointer_locked_ &&
            ((message == WM_SIZE && wparam == SIZE_MINIMIZED) || !self->CenterPointer())) {
          self->Unlock();
        }
        break;
      case WM_SETFOCUS:
        self->StartKeyHook();
        break;
      case WM_ACTIVATE:
        if (LOWORD(wparam) != WA_INACTIVE) {
          self->StartKeyHook();
          break;
        }
        [[fallthrough]];
      case WM_KILLFOCUS:
        if (message == WM_KILLFOCUS && (reinterpret_cast<HWND>(wparam) == self->view_ ||
            reinterpret_cast<HWND>(wparam) == self->root_)) break;
        [[fallthrough]];
      case WM_CLOSE:
        self->StopKeyHook();
        self->Unlock();
        if (self->remote_active_ && GetCursor() == self->remote_cursor_) {
          SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        }
        break;
      case WM_DESTROY:
        self->Reset();
        break;
    }
    return DefSubclassProc(hwnd, message, wparam, lparam);
  }

  flutter::MethodChannel<flutter::EncodableValue>* channel_;
  HWND root_ = nullptr;
  HWND view_ = nullptr;
  HWND locked_hwnd_ = nullptr;
  inline static thread_local PointerState* hook_owner_ = nullptr;
  HHOOK key_hook_ = nullptr;
  HIMC root_ime_ = nullptr;
  HIMC view_ime_ = nullptr;
  bool capture_system_keys_ = false;
  WPARAM capture_generation_ = 0;
  std::array<bool, 256> captured_keys_{};
  std::array<bool, 256> delivered_keys_{};
  POINT center_{};
  bool pointer_locked_ = false;
  int cursor_hidden_for_lock_ = 0;
  bool raw_input_registered_ = false;
  bool remote_active_ = false;
  HCURSOR remote_cursor_ = nullptr;
  HCURSOR custom_cursor_ = nullptr;
  int64_t image_sequence_ = 0;
  UINT image_dpi_ = 0;
};

class FarlinkNativePlugin::AuxiliaryWindow final {
 public:
  AuxiliaryWindow(WindowKind kind, flutter::MethodChannel<flutter::EncodableValue>* channel)
      : kind_(kind), channel_(channel) {}

  ~AuxiliaryWindow() { Close(); }

  AuxiliaryWindow(const AuxiliaryWindow&) = delete;
  AuxiliaryWindow& operator=(const AuxiliaryWindow&) = delete;

  bool Open(int64_t engine_id, HWND main_hwnd, const std::string& title,
            double width_dips, double height_dips, std::optional<POINT> origin,
            bool independent_icon) {
    if (hwnd_ && controller_) {
      UpdateTitle(title);
      Focus();
      return true;
    }

    const auto engine_for_id =
        LoadProc<EngineForIdFn>(L"flutter_windows.dll", "FlutterDesktopEngineForId");
    const auto create_vc = LoadProc<CreateViewControllerFn>(
        L"flutter_windows.dll", "FlutterDesktopEngineCreateViewController");
    if (!engine_for_id || !create_vc) return false;

    FlutterDesktopEngineRef engine_ref = engine_for_id(engine_id);
    if (!engine_ref) return false;

    const wchar_t* class_name =
        kind_ == WindowKind::kSession ? kSessionWindowClassName :
        kind_ == WindowKind::kAbout ? kAboutWindowClassName :
        kind_ == WindowKind::kHistory ? kHistoryWindowClassName :
        kFileTransferWindowClassName;
    if (!RegisterAuxiliaryClass(class_name)) return false;

    const HMONITOR monitor = origin
        ? MonitorFromPoint(*origin, MONITOR_DEFAULTTONEAREST)
        : MonitorFromWindow(main_hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    RECT work{0, 0, 1440, 900};
    if (monitor && GetMonitorInfoW(monitor, &mi)) {
      work = mi.rcWork;
    }
    const UINT monitor_dpi =
        monitor ? std::max<UINT>(96, FlutterDesktopGetDpiForMonitor(monitor)) : 96;
    const double scale = static_cast<double>(monitor_dpi) / 96.0;

    const int work_w = std::max(1, static_cast<int>(work.right - work.left));
    const int work_h = std::max(1, static_cast<int>(work.bottom - work.top));
    const int min_w_px = static_cast<int>(std::lround((kind_ == WindowKind::kAbout ? 280.0 : 480.0) * scale));
    const int min_h_px = static_cast<int>(std::lround(320.0 * scale));
    const int max_w_px = std::max(min_w_px, static_cast<int>(std::floor(work_w * 0.85)));
    const int max_h_px = std::max(min_h_px, static_cast<int>(std::floor(work_h * 0.85)));
    const int target_w = static_cast<int>(std::lround(
        std::clamp<double>(width_dips * scale, min_w_px, max_w_px)));
    const int target_h = static_cast<int>(std::lround(
        std::clamp<double>(height_dips * scale, min_h_px, max_h_px)));
    const LONG origin_x = origin
        ? std::clamp(origin->x, work.left, std::max(work.left, work.right - target_w))
        : work.left + (work_w - target_w) / 2;
    const LONG origin_y = origin
        ? std::clamp(origin->y, work.top, std::max(work.top, work.bottom - target_h))
        : work.top + (work_h - target_h) / 2;

    const std::wstring wide_title = Utf8ToWide(title);
    programmatic_close_ = false;
    fullscreen_ = false;
    small_window_mode_ = false;
    last_maximized_ = false;
    user_frame_restored_ =
        kind_ == WindowKind::kSession && origin.has_value();
    min_width_dips_ = kind_ == WindowKind::kAbout ? 280 : 480;
    min_height_dips_ = 320;
    saved_small_rect_.reset();
    pre_fullscreen_rect_.reset();

    HWND created = CreateWindowExW(
        0, class_name, wide_title.c_str(),
        (kind_ == WindowKind::kAbout ? WS_CAPTION | WS_SYSMENU : WS_OVERLAPPEDWINDOW) | WS_CLIPCHILDREN, origin_x, origin_y, target_w,
        target_h, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    if (!created) return false;

    if (kind_ == WindowKind::kSession) {
      ApplyDarkFrameAndExtendTop(hwnd_);
    } else if (kind_ == WindowKind::kHistory) {
      // Keep the standard resizable frame, system caption buttons and Snap.
      const BOOL dark = TRUE;
      DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    } else if (kind_ == WindowKind::kFileTransfer) {
      // Flutter paints the transfer title and toolbar in the same row.
      // Keep the OS frame for snapping, resizing and the system menu.
      const MARGINS margins{0, 0, 1, 0};
      DwmExtendFrameIntoClientArea(hwnd_, &margins);
    }

    RECT client{};
    GetClientRect(hwnd_, &client);
    const int client_w = std::max(1, static_cast<int>(client.right - client.left));
    const int client_h = std::max(1, static_cast<int>(client.bottom - client.top));
    const FlutterDesktopViewControllerPropertiesLocal props{client_w, client_h};
    controller_ = create_vc(engine_ref, &props);
    if (!controller_) {
      programmatic_close_ = true;
      DestroyWindow(hwnd_);
      hwnd_ = nullptr;
      return false;
    }

    view_id_ = static_cast<int64_t>(FlutterDesktopViewControllerGetViewId(controller_));
    FlutterDesktopViewRef view_ref = FlutterDesktopViewControllerGetView(controller_);
    child_hwnd_ = view_ref ? FlutterDesktopViewGetHWND(view_ref) : nullptr;
    if (!child_hwnd_) {
      Close();
      return false;
    }

    SetParent(child_hwnd_, hwnd_);
    if (GetParent(child_hwnd_) != hwnd_) {
      Close();
      return false;
    }
    MoveWindow(child_hwnd_, client.left, client.top, client_w, client_h, TRUE);
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);

    if (kind_ == WindowKind::kSession && independent_icon) {
      separate_icon_ = SetSessionTaskbarGroup(hwnd_, true);
    }
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    UpdateWindow(hwnd_);
    SetForegroundWindow(hwnd_);
    SetFocus(child_hwnd_);
    FlutterDesktopViewControllerForceRedraw(controller_);
    EmitFocusChanged(true);
    return true;
  }

  void BindShellDrag(FarlinkCore* core, ShellDragCommand command) {
    drag_core_ = core;
    drag_command_ = command;
  }

  void Close() {
    user_frame_restored_ = false;
    if (!hwnd_ && !controller_) return;
    programmatic_close_ = true;
    // A lock or account change must remove the last frame before waiting for
    // the engine to release the secondary view.
    if (kind_ == WindowKind::kHistory && hwnd_) ShowWindow(hwnd_, SW_HIDE);
    DetachShellDrag();
    if (controller_) {
      auto* controller = controller_;
      controller_ = nullptr;
      child_hwnd_ = nullptr;
      FlutterDesktopViewControllerDestroy(controller);
    }
    if (hwnd_) {
      HWND window = hwnd_;
      if (separate_icon_) {
        SetSessionTaskbarGroup(window, false);
        separate_icon_ = false;
      }
      hwnd_ = nullptr;
      DestroyWindow(window);
    }
    view_id_.reset();
    fullscreen_ = false;
    small_window_mode_ = false;
    last_maximized_ = false;
    saved_small_rect_.reset();
    pre_fullscreen_rect_.reset();
    programmatic_close_ = false;
  }

  void UpdateSessionIcon(const std::vector<uint8_t>& png) {
    if (!hwnd_ || !separate_icon_ || png.size() > 256 * 1024) return;
    HICON icon = nullptr;
    if (!png.empty()) {
      // A PNG is a single RT_ICON resource on all supported Windows versions.
      icon = CreateIconFromResourceEx(const_cast<PBYTE>(png.data()),
          static_cast<DWORD>(png.size()), TRUE, 0x00030000, 256, 256, LR_DEFAULTCOLOR);
      if (!icon) return;
    }
    SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
    SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
    if (session_icon_) DestroyIcon(session_icon_);
    session_icon_ = icon;
  }

  void UpdateTitle(const std::string& title) {
    if (!hwnd_) return;
    const std::wstring wide_title = Utf8ToWide(title);
    SetWindowTextW(hwnd_, wide_title.c_str());
  }

  void Focus() {
    if (!hwnd_) return;
    if (IsIconic(hwnd_)) {
      ShowWindow(hwnd_, SW_RESTORE);
    } else {
      ShowWindow(hwnd_, SW_SHOW);
    }
    SetForegroundWindow(hwnd_);
    if (child_hwnd_) {
      SetFocus(child_hwnd_);
    }
    EmitFocusChanged(true);
  }

  void StartDrag() {
    if (!hwnd_ || fullscreen_) return;
    ReleaseCapture();
    POINT point{};
    GetCursorPos(&point);
    SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(point.x, point.y));
  }

  void Minimize() {
    if (hwnd_) ShowWindow(hwnd_, SW_MINIMIZE);
  }

  void ToggleMaximize() {
    if (!hwnd_ || fullscreen_) return;
    ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
  }

  bool IsMaximized() const {
    return hwnd_ != nullptr && !fullscreen_ && IsZoomed(hwnd_) != FALSE;
  }

  void SetFullscreen(bool enabled) {
    if (!hwnd_ || fullscreen_ == enabled) return;
    if (enabled) {
      if (small_window_mode_) {
        ApplySmallMode(false, 1.0);
      }
      pre_fullscreen_was_zoomed_ = (IsZoomed(hwnd_) != FALSE);
      if (pre_fullscreen_was_zoomed_) {
        ShowWindow(hwnd_, SW_RESTORE);
      }
      RECT rect{};
      if (GetWindowRect(hwnd_, &rect)) {
        pre_fullscreen_rect_ = rect;
      }
      pre_fullscreen_style_ = GetWindowLongPtrW(hwnd_, GWL_STYLE);

      HMONITOR monitor = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
      MONITORINFO mi{};
      mi.cbSize = sizeof(mi);
      if (!monitor || !GetMonitorInfoW(monitor, &mi)) return;

      fullscreen_ = true;
      SetWindowLongPtrW(
          hwnd_, GWL_STYLE,
          pre_fullscreen_style_ & ~static_cast<LONG_PTR>(WS_CAPTION | WS_THICKFRAME));
      SetWindowPos(hwnd_, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                   mi.rcMonitor.right - mi.rcMonitor.left,
                   mi.rcMonitor.bottom - mi.rcMonitor.top,
                   SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
      EmitFullscreenChanged(true);
    } else {
      fullscreen_ = false;
      const LONG_PTR restore_style =
          pre_fullscreen_style_ != 0
              ? pre_fullscreen_style_
              : static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN);
      SetWindowLongPtrW(hwnd_, GWL_STYLE, restore_style);
      if (pre_fullscreen_rect_.has_value()) {
        const RECT& r = *pre_fullscreen_rect_;
        SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left,
                     r.bottom - r.top,
                     SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
      } else {
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
      }
      if (pre_fullscreen_was_zoomed_) {
        ShowWindow(hwnd_, SW_MAXIMIZE);
      }
      pre_fullscreen_rect_.reset();
      pre_fullscreen_was_zoomed_ = false;
      EmitFullscreenChanged(false);
    }
  }

  void ApplySmallMode(bool enabled, double opacity) {
    if (!hwnd_) return;
    if (enabled && fullscreen_) {
      SetFullscreen(false);
    }
    small_window_mode_ = enabled;
    const UINT dpi = SafeDpiForWindow(hwnd_);
    const double scale = static_cast<double>(dpi) / 96.0;

    if (enabled) {
      if (IsZoomed(hwnd_)) {
        ShowWindow(hwnd_, SW_RESTORE);
      }
      RECT cur{};
      if (GetWindowRect(hwnd_, &cur)) {
        if (!saved_small_rect_.has_value()) {
          saved_small_rect_ = cur;
        }
        const int target_w = static_cast<int>(std::lround(440.0 * scale));
        const int target_h = static_cast<int>(std::lround(276.0 * scale));
        const int cur_w = cur.right - cur.left;
        const int threshold_w = static_cast<int>(std::lround(520.0 * scale));
        if (cur_w > threshold_w) {
          const RECT compact{cur.right - target_w, cur.top, cur.right,
                             cur.top + target_h};
          ApplyWindowOpacityAndTopmost(hwnd_, true, opacity, &compact);
          return;
        }
      }
      ApplyWindowOpacityAndTopmost(hwnd_, true, opacity, nullptr);
    } else {
      if (saved_small_rect_.has_value()) {
        const RECT restore = *saved_small_rect_;
        saved_small_rect_.reset();
        ApplyWindowOpacityAndTopmost(hwnd_, false, 1.0, &restore);
      } else {
        ApplyWindowOpacityAndTopmost(hwnd_, false, 1.0, nullptr);
      }
    }
  }

  void LowerMinSizeDips(int min_w, int min_h) {
    min_width_dips_ = std::min(min_width_dips_, min_w);
    min_height_dips_ = std::min(min_height_dips_, min_h);
  }

  HWND hwnd() const { return hwnd_; }
  HWND child_hwnd() const { return child_hwnd_; }
  std::optional<int64_t> view_id() const { return view_id_; }
  bool fullscreen() const { return fullscreen_; }
  bool small_window_mode() const { return small_window_mode_; }
  bool user_frame_restored() const { return user_frame_restored_; }
  bool in_move_or_size() const { return in_move_or_size_; }
  void MarkUserFrameRestored() { user_frame_restored_ = true; }

  void SetSessionAspect(double aspect, double chrome, bool locked) {
    video_aspect_ = aspect;
    top_chrome_dips_ = chrome;
    lock_aspect_ = locked;
  }

 private:
  bool UsesSystemCaption() const {
    return kind_ == WindowKind::kAbout || kind_ == WindowKind::kHistory;
  }

  static bool RegisterAuxiliaryClass(const wchar_t* class_name) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    if (GetClassInfoExW(instance, class_name, &wc)) return true;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &AuxiliaryWindow::WndProc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(10, 11, 14));
    wc.lpszClassName = class_name;
    if (RegisterClassExW(&wc)) return true;
    const DWORD error = GetLastError();
    DeleteObject(wc.hbrBackground);
    return error == ERROR_CLASS_ALREADY_EXISTS;
  }

  static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam,
                                  LPARAM lparam) noexcept {
    if (message == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
      auto* self = static_cast<AuxiliaryWindow*>(cs->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
      if (self) self->hwnd_ = hwnd;
      return TRUE;
    }
    auto* self = reinterpret_cast<AuxiliaryWindow*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self) {
      return self->MessageHandler(hwnd, message, wparam, lparam);
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
  }

  LRESULT MessageHandler(HWND hwnd, UINT message, WPARAM wparam,
                         LPARAM lparam) noexcept {
    switch (message) {
      case WM_NCCALCSIZE: {
        if (UsesSystemCaption()) break;
        if (wparam == TRUE) {
          auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
          if (fullscreen_) {
            return 0;
          }
          if (IsZoomed(hwnd)) {
            HMONITOR mon =
                MonitorFromRect(&params->rgrc[0], MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (mon && GetMonitorInfoW(mon, &mi)) {
              params->rgrc[0] = mi.rcWork;
            }
            return 0;
          }
          const UINT dpi = SafeDpiForWindow(hwnd);
          const int padded = GetSystemMetricsDpi(SM_CXPADDEDBORDER, dpi);
          const int frame_x = GetSystemMetricsDpi(SM_CXSIZEFRAME, dpi) + padded;
          const int frame_y = GetSystemMetricsDpi(SM_CYSIZEFRAME, dpi) + padded;
          params->rgrc[0].left += frame_x;
          params->rgrc[0].right -= frame_x;
          params->rgrc[0].bottom -= frame_y;
          return 0;
        }
        break;
      }

      case WM_NCACTIVATE: {
        if (UsesSystemCaption()) break;
        if (!IsIconic(hwnd)) {
          return 1;
        }
        break;
      }

      case WM_NCHITTEST: {
        if (UsesSystemCaption()) break;
        const LRESULT def_hit = DefWindowProcW(hwnd, message, wparam, lparam);
        if (def_hit == HTCLIENT && !fullscreen_ && !IsZoomed(hwnd)) {
          RECT wr{};
          if (GetWindowRect(hwnd, &wr)) {
            const int x = static_cast<int>(static_cast<short>(LOWORD(lparam)));
            const int y = static_cast<int>(static_cast<short>(HIWORD(lparam)));
            const UINT dpi = SafeDpiForWindow(hwnd);
            const int border = std::max(4, GetSystemMetricsDpi(SM_CYFRAME, dpi));
            const int corner = std::max(8, GetSystemMetricsDpi(SM_CXFRAME, dpi) * 2);
            if (y >= wr.top && y < wr.top + border) {
              if (x < wr.left + corner) return HTTOPLEFT;
              if (x >= wr.right - corner) return HTTOPRIGHT;
              return HTTOP;
            }
          }
        }
        return def_hit;
      }

      case WM_ENTERSIZEMOVE:
        in_move_or_size_ = true;
        GetWindowRect(hwnd, &sizing_start_);
        height_driven_.reset();
        break;
      case WM_EXITSIZEMOVE:
        in_move_or_size_ = false;
        height_driven_.reset();
        break;
      case WM_SIZING: {
        if (kind_ != WindowKind::kSession || fullscreen_ || small_window_mode_ ||
            video_aspect_ <= 0 || (!lock_aspect_ && !(GetKeyState(VK_SHIFT) & 0x8000))) break;
        auto& rect = *reinterpret_cast<RECT*>(lparam);
        const UINT dpi = SafeDpiForWindow(hwnd);
        const double scale = dpi / 96.0;
        // Match WM_NCCALCSIZE: both sides and bottom, no native top frame.
        const int pad = GetSystemMetricsDpi(SM_CXPADDEDBORDER, dpi);
        const int dx = 2 * (GetSystemMetricsDpi(SM_CXSIZEFRAME, dpi) + pad);
        const int dy = GetSystemMetricsDpi(SM_CYSIZEFRAME, dpi) + pad +
                       static_cast<int>(std::lround(top_chrome_dips_ * scale));
        const double w = rect.right - rect.left - dx;
        const double h = rect.bottom - rect.top - dy;
        // Use a stable drag axis. Comparing to the last corrected frame can
        // switch axes on every corner event, even when the cursor barely moves.
        if (!height_driven_) {
          const double dw = w + dx - (sizing_start_.right - sizing_start_.left);
          const double dh = h + dy - (sizing_start_.bottom - sizing_start_.top);
          if (dw == 0 && dh == 0) break;
          height_driven_ = wparam == WMSZ_TOP || wparam == WMSZ_BOTTOM ||
              (wparam != WMSZ_LEFT && wparam != WMSZ_RIGHT &&
               std::abs(dh) * video_aspect_ > std::abs(dw));
        }
        const bool vertical = *height_driven_;
        const double width = std::max({vertical ? h * video_aspect_ : w,
            min_width_dips_ * scale - dx, (min_height_dips_ * scale - dy) * video_aspect_});
        const LONG outer_w = std::lround(width) + dx;
        const LONG outer_h = std::lround(width / video_aspect_) + dy;
        if (wparam == WMSZ_LEFT || wparam == WMSZ_TOPLEFT || wparam == WMSZ_BOTTOMLEFT)
          rect.left = rect.right - outer_w;
        else
          rect.right = rect.left + outer_w;
        if (wparam == WMSZ_TOP || wparam == WMSZ_TOPLEFT || wparam == WMSZ_TOPRIGHT)
          rect.top = rect.bottom - outer_h;
        else
          rect.bottom = rect.top + outer_h;
        return TRUE;
      }

      case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lparam);
        if (mmi) {
          const UINT dpi = SafeDpiForWindow(hwnd);
          const double scale = static_cast<double>(dpi) / 96.0;
          const int min_w = small_window_mode_ ? 440 : min_width_dips_;
          const int min_h = small_window_mode_ ? 276 : min_height_dips_;
          mmi->ptMinTrackSize.x = static_cast<LONG>(std::lround(min_w * scale));
          mmi->ptMinTrackSize.y = static_cast<LONG>(std::lround(min_h * scale));
        }
        return 0;
      }

      case WM_DPICHANGED: {
        const auto* rect = reinterpret_cast<const RECT*>(lparam);
        if (rect && in_move_or_size_) sizing_start_ = *rect;
        if (rect) {
          SetWindowPos(hwnd, nullptr, rect->left, rect->top,
                       rect->right - rect->left, rect->bottom - rect->top,
                       SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
      }

      case WM_SIZE: {
        if (wparam != SIZE_MINIMIZED && child_hwnd_) {
          RECT client{};
          GetClientRect(hwnd, &client);
          MoveWindow(child_hwnd_, client.left, client.top,
                     client.right - client.left, client.bottom - client.top, TRUE);
        }
        if (kind_ == WindowKind::kSession && !fullscreen_ && wparam != SIZE_MINIMIZED) {
          const bool maximized = (IsZoomed(hwnd) != FALSE);
          if (maximized != last_maximized_) {
            last_maximized_ = maximized;
            EmitMaximizedChanged(maximized);
          }
        }
        return 0;
      }

      case WM_ACTIVATE: {
        const bool focused = (LOWORD(wparam) != WA_INACTIVE);
        if (focused && child_hwnd_) {
          SetFocus(child_hwnd_);
        }
        EmitFocusChanged(focused);
        return 0;
      }

      case WM_CLOSE: {
        if (!programmatic_close_) {
          if (UsesSystemCaption()) {
            const auto closed_id = view_id_;
            Close();
            if (closed_id) {
              channel_->InvokeMethod(
                  kind_ == WindowKind::kHistory ? "closed" : "onAboutWindowClosed",
                  std::make_unique<flutter::EncodableValue>(*closed_id));
            }
          } else if (kind_ == WindowKind::kFileTransfer) {
            Close();
            channel_->InvokeMethod("onFileTransferWindowCloseRequested", nullptr);
          } else {
            channel_->InvokeMethod("onSessionWindowCloseRequested", nullptr);
          }
          return 0;
        }
        break;
      }

      case WM_DESTROY: {
        if (session_icon_) {
          DestroyIcon(session_icon_);
          session_icon_ = nullptr;
        }
        if (separate_icon_) {
          SetSessionTaskbarGroup(hwnd, false);
          separate_icon_ = false;
        }
        DetachShellDrag();
        if (controller_) {
          auto* controller = controller_;
          controller_ = nullptr;
          child_hwnd_ = nullptr;
          FlutterDesktopViewControllerDestroy(controller);
        }
        hwnd_ = nullptr;
        if (kind_ == WindowKind::kHistory && !programmatic_close_ && view_id_) {
          // Also handle destruction that bypasses WM_CLOSE.
          const auto id = *view_id_;
          view_id_.reset();
          channel_->InvokeMethod("closed", std::make_unique<flutter::EncodableValue>(id));
        }
        return 0;
      }

      case WM_NCDESTROY: {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
      }
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
  }

  FarlinkCore* drag_core_ = nullptr;
  ShellDragCommand drag_command_ = nullptr;

  void DetachShellDrag() {
    if (drag_command_ && child_hwnd_) drag_command_(drag_core_, child_hwnd_, nullptr);
    drag_command_ = nullptr;
    drag_core_ = nullptr;
  }

  void EmitFullscreenChanged(bool enabled) {
    if (channel_ && !programmatic_close_) {
      flutter::EncodableMap args;
      args[flutter::EncodableValue("fullscreen")] = flutter::EncodableValue(enabled);
      channel_->InvokeMethod(
          "onSessionFullscreenChanged",
          std::make_unique<flutter::EncodableValue>(std::move(args)));
    }
  }

  void EmitMaximizedChanged(bool maximized) {
    if (channel_ && !programmatic_close_) {
      flutter::EncodableMap args;
      args[flutter::EncodableValue("maximized")] =
          flutter::EncodableValue(maximized);
      channel_->InvokeMethod(
          "onSessionMaximizedChanged",
          std::make_unique<flutter::EncodableValue>(std::move(args)));
    }
  }

  void EmitFocusChanged(bool focused) {
    if (kind_ == WindowKind::kSession && channel_ && !programmatic_close_) {
      flutter::EncodableMap args;
      args[flutter::EncodableValue("focused")] = flutter::EncodableValue(focused);
      channel_->InvokeMethod(
          "onSessionWindowFocusChanged",
          std::make_unique<flutter::EncodableValue>(std::move(args)));
    }
  }

  const WindowKind kind_;
  flutter::MethodChannel<flutter::EncodableValue>* channel_ = nullptr;
  HWND hwnd_ = nullptr;
  HWND child_hwnd_ = nullptr;
  FlutterDesktopViewControllerRef controller_ = nullptr;
  std::optional<int64_t> view_id_;
  bool separate_icon_ = false;
  HICON session_icon_ = nullptr;
  bool programmatic_close_ = false;
  bool fullscreen_ = false;
  bool small_window_mode_ = false;
  bool user_frame_restored_ = false;
  bool last_maximized_ = false;
  bool pre_fullscreen_was_zoomed_ = false;
  LONG_PTR pre_fullscreen_style_ = 0;
  double video_aspect_ = 0;
  double top_chrome_dips_ = 0;
  bool lock_aspect_ = false;
  bool in_move_or_size_ = false;
  RECT sizing_start_{};
  std::optional<bool> height_driven_;
  int min_width_dips_ = 480;
  int min_height_dips_ = 320;
  std::optional<RECT> saved_small_rect_;
  std::optional<RECT> pre_fullscreen_rect_;
};

struct FarlinkNativePlugin::VideoRegistration {
  FarlinkCore* core = nullptr;
  VideoCallbackSetter setter = nullptr;
  int64_t texture_id = -1;
  uintptr_t token = 0;
  std::shared_ptr<VideoTextureState> state;
  std::shared_ptr<flutter::TextureVariant> texture;
  std::shared_ptr<RemoteFrameRequests> requests = std::make_shared<RemoteFrameRequests>();
};

FarlinkNativePlugin::FarlinkNativePlugin(flutter::FlutterEngine* engine,
                                         void* view) : engine_(engine), view_(view) {
  if (!engine) return;
  const auto registrar_ref = engine->GetRegistrarForPlugin("FarlinkNativePlugin");
  auto* registrar = flutter::PluginRegistrarManager::GetInstance()
                        ->GetRegistrar<flutter::PluginRegistrarWindows>(registrar_ref);
  texture_registrar_ = registrar->texture_registrar();
  channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      engine->messenger(), kNativeChannel,
      &flutter::StandardMethodCodec::GetInstance());
  pointer_ = std::make_unique<PointerState>(channel_.get());
  channel_->SetMethodCallHandler(
      [this](const auto& call, auto result) {
        HandleMethodCall(call, std::move(result));
      });
  history_channel_ = std::make_unique<flutter::MethodChannel<flutter::EncodableValue>>(
      engine->messenger(), kHistoryChannel, &flutter::StandardMethodCodec::GetInstance());
  history_channel_->SetMethodCallHandler(
      [this](const auto& call, auto result) {
        HandleHistoryCall(call, std::move(result));
      });
}

FarlinkNativePlugin::~FarlinkNativePlugin() {
  if (history_channel_) history_channel_->SetMethodCallHandler(nullptr);
  history_window_.reset();
  CloseSessionWindow();
  about_window_.reset();
  file_transfer_window_.reset();
  if (channel_) channel_->SetMethodCallHandler(nullptr);
  while (!registrations_.empty()) {
    UnregisterVideoTexture(registrations_.begin()->first, false);
  }
}

HWND FarlinkNativePlugin::MainRootWindow() const {
  HWND view_hwnd = static_cast<HWND>(view_);
  if (!view_hwnd) return nullptr;
  HWND root = GetAncestor(view_hwnd, GA_ROOT);
  return root ? root : view_hwnd;
}

HWND FarlinkNativePlugin::ActiveTargetWindow() const {
  if (session_window_ && session_window_->hwnd()) {
    return session_window_->hwnd();
  }
  return MainRootWindow();
}

std::optional<int64_t> FarlinkNativePlugin::OpenAuxiliaryWindow(
    WindowKind kind, int64_t engine_id, const std::string& title,
    double width, double height, std::optional<POINT> origin,
    bool independent_icon) {
  auto& window = kind == WindowKind::kSession ? session_window_ :
      kind == WindowKind::kAbout ? about_window_ :
      kind == WindowKind::kHistory ? history_window_ : file_transfer_window_;
  if (!window) {
    if (kind == WindowKind::kSession) pointer_->Reset();
    window = std::make_unique<AuxiliaryWindow>(
        kind, kind == WindowKind::kHistory ? history_channel_.get() : channel_.get());
  }
  if (!window->Open(engine_id, MainRootWindow(), title, width, height, origin, independent_icon)) {
    window.reset();
    return std::nullopt;
  }
  return window->view_id();
}

void FarlinkNativePlugin::HandleHistoryCall(
    const flutter::MethodCall<flutter::EncodableValue>& call,
    std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
  // The default messenger dispatches on the Win32 platform thread. Never
  // enqueue a blind WM_CLOSE that could dismiss a subsequently reopened view.
  if (!engine_->IsPlatformThread()) {
    result->Error("wrong_thread", "History requires the platform thread");
    return;
  }
  const auto* args = call.arguments();
  const auto* map = args ? std::get_if<flutter::EncodableMap>(args) : nullptr;
  if (call.method_name() == "open") {
    int64_t engine_id = 0;
    std::string title = u8"\u8fde\u63a5\u8bb0\u5f55";
    double width = 920, height = 600;
    if (!map || !ReadInt64(*map, "engineId", &engine_id)) {
      result->Success();
      return;
    }
    ReadString(*map, "title", &title);
    ReadDouble(*map, "width", &width);
    ReadDouble(*map, "height", &height);
    if (!std::isfinite(width) || !std::isfinite(height)) {
      result->Success();
      return;
    }
    const auto id = OpenAuxiliaryWindow(WindowKind::kHistory, engine_id, title,
                                        width, height, std::nullopt);
    if (id) {
      result->Success(flutter::EncodableValue(*id));
    } else {
      result->Success();
    }
  } else if (call.method_name() == "close") {
    int64_t id = 0;
    if (map && ReadInt64(*map, "viewId", &id) && history_window_ &&
        history_window_->view_id() == id) {
      history_window_->Close();
    }
    result->Success();
  } else {
    result->NotImplemented();
  }
}

void FarlinkNativePlugin::CloseSessionWindow() {
  if (pointer_) pointer_->Reset();
  if (session_window_) {
    session_window_->Close();
    session_window_.reset();
  }
}

void FarlinkNativePlugin::FitWindowToRemoteAspect(int video_width,
                                                  int video_height,
                                                  double top_chrome_height,
                                                  bool save_restore_frame,
                                                  bool native_size) {
  if (video_width <= 0 || video_height <= 0) return;
  HWND hwnd = ActiveTargetWindow();
  if (!hwnd || IsIconic(hwnd)) return;
  if (session_window_ && session_window_->in_move_or_size()) return;
  if (native_size && IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);
  if (IsZoomed(hwnd)) return;
  if (session_window_ &&
      (session_window_->fullscreen() || session_window_->small_window_mode() ||
       (!native_size && session_window_->user_frame_restored()))) {
    return;
  }
  if (!session_window_ && inline_small_window_) {
    return;
  }

  if (save_restore_frame && !session_window_ &&
      !saved_pre_session_rect_.has_value()) {
    RECT initial_rect{};
    if (GetWindowRect(hwnd, &initial_rect)) {
      saved_pre_session_rect_ = initial_rect;
    }
  }

  HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (!monitor || !GetMonitorInfoW(monitor, &mi)) return;

  const UINT dpi = SafeDpiForWindow(hwnd);
  const double scale = static_cast<double>(dpi) / 96.0;
  const int padded = GetSystemMetricsDpi(SM_CXPADDEDBORDER, dpi);
  const int frame_x = session_window_
                          ? (GetSystemMetricsDpi(SM_CXSIZEFRAME, dpi) + padded)
                          : 0;
  const int frame_y = session_window_
                          ? (GetSystemMetricsDpi(SM_CYSIZEFRAME, dpi) + padded)
                          : 0;

  const RECT& work = mi.rcWork;
  const double chrome_px = std::max(0.0, top_chrome_height) * scale;
  const double min_video_w = 320.0 * scale;
  const double min_video_h = 240.0 * scale;
  const double work_w = static_cast<double>(work.right - work.left);
  const double work_h = static_cast<double>(work.bottom - work.top);
  const double fraction = native_size ? 1.0 : 0.90;
  const double max_video_w = std::max(min_video_w, std::floor(work_w * fraction) - frame_x * 2);
  const double max_video_h =
      std::max(min_video_h, std::floor(work_h * fraction) - chrome_px - frame_y);
  const double aspect =
      static_cast<double>(video_width) / static_cast<double>(video_height);

  double target_video_w = static_cast<double>(video_width);
  if (!native_size && aspect >= 1.0) {
    target_video_w = std::max(target_video_w, std::min(780.0 * scale, max_video_w));
  }
  target_video_w = std::min(target_video_w, max_video_w);
  double target_video_h = target_video_w / aspect;
  if (target_video_h > max_video_h) {
    target_video_h = max_video_h;
    target_video_w = target_video_h * aspect;
  }

  const int final_w = std::max(
      static_cast<int>(std::lround(min_video_w)),
      static_cast<int>(std::lround(target_video_w)) + frame_x * 2);
  const int final_h = std::max(
      static_cast<int>(std::lround(min_video_h)),
      static_cast<int>(std::lround(target_video_w / aspect + chrome_px)) + frame_y);

  if (session_window_) {
    const int dip_w = std::max(320, static_cast<int>(std::lround(final_w / scale)));
    const int dip_h = std::max(240, static_cast<int>(std::lround(final_h / scale)));
    session_window_->LowerMinSizeDips(dip_w, dip_h);
    if (native_size) session_window_->MarkUserFrameRestored();
  }

  RECT cur{};
  if (!GetWindowRect(hwnd, &cur)) return;
  const int mid_x = (cur.left + cur.right) / 2;
  const int mid_y = (cur.top + cur.bottom) / 2;
  const int origin_x = std::clamp(mid_x - final_w / 2, static_cast<int>(work.left),
                                  std::max(static_cast<int>(work.left),
                                           static_cast<int>(work.right) - final_w));
  const int origin_y = std::clamp(mid_y - final_h / 2, static_cast<int>(work.top),
                                  std::max(static_cast<int>(work.top),
                                           static_cast<int>(work.bottom) - final_h));
  SetWindowPos(hwnd, nullptr, origin_x, origin_y, final_w, final_h,
               SWP_NOZORDER | SWP_NOACTIVATE);
}

void FarlinkNativePlugin::RestorePreSessionWindowFrame() {
  if (!saved_pre_session_rect_.has_value()) return;
  HWND hwnd = MainRootWindow();
  const RECT restore = *saved_pre_session_rect_;
  saved_pre_session_rect_.reset();
  if (!hwnd || IsZoomed(hwnd)) return;
  SetWindowPos(hwnd, nullptr, restore.left, restore.top,
               restore.right - restore.left, restore.bottom - restore.top,
               SWP_NOZORDER | SWP_NOACTIVATE);
}

void FarlinkNativePlugin::ApplySmallWindowMode(bool enabled, double opacity) {
  if (session_window_) {
    session_window_->ApplySmallMode(enabled, opacity);
    return;
  }
  HWND hwnd = MainRootWindow();
  if (!hwnd) return;
  inline_small_window_ = enabled;
  const UINT dpi = SafeDpiForWindow(hwnd);
  const double scale = static_cast<double>(dpi) / 96.0;
  if (enabled) {
    if (IsZoomed(hwnd)) {
      ShowWindow(hwnd, SW_RESTORE);
    }
    RECT cur{};
    if (GetWindowRect(hwnd, &cur)) {
      if (!saved_inline_small_rect_.has_value()) {
        saved_inline_small_rect_ = cur;
      }
      const int target_w = static_cast<int>(std::lround(440.0 * scale));
      const int target_h = static_cast<int>(std::lround(276.0 * scale));
      if (cur.right - cur.left > static_cast<int>(std::lround(520.0 * scale))) {
        const RECT compact{cur.right - target_w, cur.top, cur.right,
                           cur.top + target_h};
        ApplyWindowOpacityAndTopmost(hwnd, true, opacity, &compact);
        return;
      }
    }
    ApplyWindowOpacityAndTopmost(hwnd, true, opacity, nullptr);
  } else {
    if (saved_inline_small_rect_.has_value()) {
      const RECT restore = *saved_inline_small_rect_;
      saved_inline_small_rect_.reset();
      ApplyWindowOpacityAndTopmost(hwnd, false, 1.0, &restore);
    } else {
      ApplyWindowOpacityAndTopmost(hwnd, false, 1.0, nullptr);
    }
  }
}

void FarlinkNativePlugin::HandleMethodCall(
    const flutter::MethodCall<flutter::EncodableValue>& call,
    std::unique_ptr<flutter::MethodResult<flutter::EncodableValue>> result) {
  const auto* args = call.arguments();
  const auto* map = args ? std::get_if<flutter::EncodableMap>(args) : nullptr;
#ifdef FARLINK_UI_PREVIEW
  // The UI preview owns real windows, but never captures system input, takes
  // over shell drag targets or attaches to a core video callback.
  if (call.method_name() == "setPointerLock" ||
      call.method_name() == "setSystemKeyCapture" ||
      call.method_name() == "shellDragView") {
    result->Success(flutter::EncodableValue(false));
    return;
  }
#endif
  if (call.method_name() == "quitApplication") {
    // Use the same path as the tray Quit command. Post so the engine remains
    // alive until the platform-channel result has been sent.
    const UINT quit_message = RegisterWindowMessageW(L"FarlinkFlutterQuit");
    const HWND main = MainRootWindow();
    if (!quit_message || !main || !PostMessageW(main, quit_message, 0, 0)) {
      result->Error("quit_failed", "Unable to post the application quit request");
    } else {
      result->Success();
    }
    return;
  }
  if (call.method_name() == "windowDisplayPixels") {
    HWND target = ActiveTargetWindow();
    const HMONITOR monitor =
        MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!monitor || !GetMonitorInfoW(monitor, &info) ||
        !EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) ||
        !mode.dmPelsWidth || !mode.dmPelsHeight) {
      result->Success();
      return;
    }
    flutter::EncodableMap metrics{
        {flutter::EncodableValue("width"), flutter::EncodableValue(static_cast<int>(mode.dmPelsWidth))},
        {flutter::EncodableValue("height"), flutter::EncodableValue(static_cast<int>(mode.dmPelsHeight))},
    };
    // Frequencies 0 and 1 both mean the monitor's default rate.
    if (mode.dmDisplayFrequency > 1) {
      metrics.emplace(flutter::EncodableValue("refreshHz"),
                      flutter::EncodableValue(static_cast<int>(mode.dmDisplayFrequency)));
    }
    result->Success(flutter::EncodableValue(std::move(metrics)));
    return;
  }
  if (call.method_name() == "setPointerLock" || call.method_name() == "setRemoteCursor" ||
      call.method_name() == "setSystemKeyCapture") {
    const HWND root = ActiveTargetWindow();
    const HWND view = session_window_ && session_window_->child_hwnd()
                          ? session_window_->child_hwnd()
                          : static_cast<HWND>(view_);
    if (call.method_name() == "setRemoteCursor") {
      if (map) pointer_->SetRemoteCursor(*map, root, view);
      result->Success();
    } else {
      bool enabled = false;
      if (map) ReadBool(*map, "enabled", &enabled);
      if (call.method_name() == "setSystemKeyCapture") {
        result->Success(flutter::EncodableValue(pointer_->SetSystemKeyCapture(enabled, root, view)));
      } else {
        result->Success(flutter::EncodableValue(pointer_->SetLock(enabled, root, view)));
      }
    }
    return;
  }
  if (call.method_name() == "shellDragView") {
    int64_t core_address = 0, command_address = 0;
    bool for_session = false;
    std::string request;
    if (map) {
      ReadBool(*map, "forSessionWindow", &for_session);
    }
    void* target_view = for_session
        ? (session_window_ ? static_cast<void*>(session_window_->child_hwnd()) : nullptr)
        : view_;
    if (!map || !target_view || !ReadInt64(*map, "coreHandleAddress", &core_address) ||
        !ReadInt64(*map, "commandAddress", &command_address) ||
        !ReadString(*map, "request", &request) || core_address <= 0 || command_address <= 0) {
      result->Success(flutter::EncodableValue(false));
      return;
    }
    auto* core = reinterpret_cast<FarlinkCore*>(static_cast<uintptr_t>(core_address));
    auto command = reinterpret_cast<ShellDragCommand>(static_cast<uintptr_t>(command_address));
    const bool accepted = command(core, target_view, request.c_str()) == 0;
    if (for_session && accepted) session_window_->BindShellDrag(core, command);
    result->Success(flutter::EncodableValue(accepted));
    return;
  }
  if (call.method_name() == "closeAboutWindow") {
    if (about_window_ && about_window_->hwnd()) PostMessageW(about_window_->hwnd(), WM_CLOSE, 0, 0);
    result->Success();
    return;
  }
  if (call.method_name() == "openSessionWindow" || call.method_name() == "openFileTransferWindow" ||
      call.method_name() == "openAboutWindow") {
    const bool session = call.method_name() == "openSessionWindow";
    int64_t engine_id = 0;
    std::string title = "Farlink";
    double width = session ? 1120.0 : 960.0;
    double height = session ? 700.0 : 640.0;
    if (!map || !ReadInt64(*map, "engineId", &engine_id)) {
      result->Success();
      return;
    }
    ReadString(*map, "title", &title);
    ReadDouble(*map, "width", &width);
    ReadDouble(*map, "height", &height);
    if (!std::isfinite(width) || !std::isfinite(height)) {
      result->Success();
      return;
    }
    std::optional<POINT> origin;
    double x = 0, y = 0;
    if (ReadDouble(*map, "x", &x) && ReadDouble(*map, "y", &y) &&
        std::isfinite(x) && std::isfinite(y) &&
        x >= std::numeric_limits<LONG>::min() && x <= std::numeric_limits<LONG>::max() &&
        y >= std::numeric_limits<LONG>::min() && y <= std::numeric_limits<LONG>::max()) {
      origin = POINT{std::lround(x), std::lround(y)};
    }
    bool independent_icon = false;
    if (session) ReadBool(*map, "independentIcon", &independent_icon);
    const auto view_id = OpenAuxiliaryWindow(
        session ? WindowKind::kSession : call.method_name() == "openAboutWindow" ? WindowKind::kAbout : WindowKind::kFileTransfer,
        engine_id, title, width, height, origin, independent_icon);
    if (view_id.has_value()) {
      result->Success(flutter::EncodableValue(*view_id));
    } else {
      result->Success();
    }
    return;
  }
  if (call.method_name() == "fileTransferWindowAction") {
    int64_t view_id = 0;
    std::string action;
    auto* window = file_transfer_window_.get();
    if (!window || !window->hwnd() || !map ||
        !ReadInt64(*map, "viewId", &view_id) || window->view_id() != view_id ||
        !ReadString(*map, "action", &action)) {
      result->Success();
      return;
    }
    // Never route a caption event through ActiveTargetWindow(): it may be
    // the desktop session. Reuse WM_CLOSE for the controller's close callback.
    if (action == "close") {
      PostMessageW(window->hwnd(), WM_CLOSE, 0, 0);
    } else if (action == "minimize") {
      window->Minimize();
    } else if (action == "zoom") {
      window->ToggleMaximize();
    } else if (action == "drag") {
      window->StartDrag();
    } else if (action == "maximized") {
      result->Success(flutter::EncodableValue(window->IsMaximized()));
      return;
    }
    result->Success();
    return;
  }
  if (call.method_name() == "closeFileTransferWindow") {
    file_transfer_window_.reset();
    result->Success();
    return;
  }
  if (call.method_name() == "focusFileTransferWindow") {
    if (file_transfer_window_) file_transfer_window_->Focus();
    result->Success();
    return;
  }
  if (call.method_name() == "closeSessionWindow") {
    CloseSessionWindow();
    result->Success();
    return;
  }
  if (call.method_name() == "setSessionIcon") {
    int64_t view_id = -1;
    if (session_window_ && map && ReadInt64(*map, "viewId", &view_id) &&
        session_window_->view_id() == view_id) {
      if (const auto* bytes = FindValue(*map, "png")) {
        if (const auto* png = std::get_if<std::vector<uint8_t>>(bytes)) {
          session_window_->UpdateSessionIcon(*png);
        }
      }
    }
    result->Success();
    return;
  }
  if (call.method_name() == "setSessionWindowTitle") {
    std::string title;
    if (session_window_ && session_window_->hwnd() && map &&
        ReadString(*map, "title", &title)) {
      session_window_->UpdateTitle(title);
    }
    result->Success();
    return;
  }
  if (call.method_name() == "focusSessionWindow") {
    if (session_window_) session_window_->Focus();
    result->Success();
    return;
  }
  if (call.method_name() == "startSessionWindowDrag") {
    if (session_window_) session_window_->StartDrag();
    result->Success();
    return;
  }
  if (call.method_name() == "minimizeSessionWindow") {
    if (session_window_) session_window_->Minimize();
    result->Success();
    return;
  }
  if (call.method_name() == "toggleMaximizeSessionWindow" ||
      call.method_name() == "zoomSessionWindow") {
    if (session_window_) session_window_->ToggleMaximize();
    result->Success();
    return;
  }
  if (call.method_name() == "isSessionWindowMaximized") {
    const bool maximized =
        session_window_ ? session_window_->IsMaximized() : false;
    result->Success(flutter::EncodableValue(maximized));
    return;
  }
  if (call.method_name() == "getSessionWindowFrame") {
    if (!session_window_ || !session_window_->hwnd()) {
      result->Success();
      return;
    }
    RECT rect{};
    if (!GetWindowRect(session_window_->hwnd(), &rect)) {
      result->Success();
      return;
    }
    flutter::EncodableMap frame;
    frame[flutter::EncodableValue("x")] =
        flutter::EncodableValue(static_cast<double>(rect.left));
    frame[flutter::EncodableValue("y")] =
        flutter::EncodableValue(static_cast<double>(rect.top));
    frame[flutter::EncodableValue("width")] =
        flutter::EncodableValue(static_cast<double>(rect.right - rect.left));
    frame[flutter::EncodableValue("height")] =
        flutter::EncodableValue(static_cast<double>(rect.bottom - rect.top));
    result->Success(flutter::EncodableValue(frame));
    return;
  }
  if (call.method_name() == "setSessionWindowFrame") {
    double x = 0, y = 0, width = 0, height = 0;
    if (!session_window_ || !session_window_->hwnd() || !map ||
        !ReadDouble(*map, "x", &x) || !ReadDouble(*map, "y", &y) ||
        !ReadDouble(*map, "width", &width) ||
        !ReadDouble(*map, "height", &height) ||
        width < 200.0 || height < 150.0) {
      result->Success(flutter::EncodableValue(false));
      return;
    }
    session_window_->MarkUserFrameRestored();
    RECT target{static_cast<LONG>(x), static_cast<LONG>(y),
                static_cast<LONG>(x + width), static_cast<LONG>(y + height)};
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    HMONITOR mon = MonitorFromRect(&target, MONITOR_DEFAULTTONEAREST);
    if (mon && GetMonitorInfoW(mon, &mi)) {
      const LONG w = (std::min)(static_cast<LONG>(width),
                                mi.rcWork.right - mi.rcWork.left);
      const LONG h = (std::min)(static_cast<LONG>(height),
                                mi.rcWork.bottom - mi.rcWork.top);
      LONG left = (std::max)(mi.rcWork.left,
                             (std::min)(static_cast<LONG>(x),
                                        mi.rcWork.right - w));
      LONG top = (std::max)(mi.rcWork.top,
                            (std::min)(static_cast<LONG>(y),
                                       mi.rcWork.bottom - h));
      SetWindowPos(session_window_->hwnd(), nullptr, left, top, w, h,
                   SWP_NOZORDER | SWP_NOACTIVATE);
    } else {
      SetWindowPos(session_window_->hwnd(), nullptr,
                   static_cast<int>(x), static_cast<int>(y),
                   static_cast<int>(width), static_cast<int>(height),
                   SWP_NOZORDER | SWP_NOACTIVATE);
    }
    result->Success(flutter::EncodableValue(true));
    return;
  }
  if (call.method_name() == "setSessionFullscreen") {
    bool enabled = false;
    if (map) ReadBool(*map, "enabled", &enabled);
    if (session_window_) session_window_->SetFullscreen(enabled);
    result->Success();
    return;
  }
  if (call.method_name() == "setSmallWindowMode") {
    bool enabled = false;
    double opacity = 1.0;
    if (map) {
      ReadBool(*map, "enabled", &enabled);
      ReadDouble(*map, "opacity", &opacity);
    }
    ApplySmallWindowMode(enabled, opacity);
    result->Success();
    return;
  }
  if (call.method_name() == "setSessionAspect") {
    double aspect = 0, chrome = 0;
    bool locked = false;
    if (session_window_ && map && ReadDouble(*map, "aspect", &aspect) &&
        ReadDouble(*map, "chrome", &chrome) && ReadBool(*map, "locked", &locked) &&
        aspect >= 0.05 && aspect <= 20 && chrome >= 0 && chrome <= 512) {
      session_window_->SetSessionAspect(aspect, chrome, locked);
    }
    result->Success();
    return;
  }
  if (call.method_name() == "fitWindowToRemoteAspect") {
    int64_t vw = 0;
    int64_t vh = 0;
    double chrome_h = 0.0;
    bool save_restore = true, native_size = false;
    if (map) {
      ReadInt64(*map, "videoWidth", &vw);
      ReadInt64(*map, "videoHeight", &vh);
      ReadDouble(*map, "topChromeHeight", &chrome_h);
      ReadBool(*map, "saveRestoreFrame", &save_restore);
      ReadBool(*map, "nativeSize", &native_size);
    }
    FitWindowToRemoteAspect(static_cast<int>(vw), static_cast<int>(vh),
                            chrome_h, save_restore, native_size);
    result->Success();
    return;
  }
  if (call.method_name() == "restorePreSessionWindowFrame") {
    RestorePreSessionWindowFrame();
    result->Success();
    return;
  }
  if (call.method_name() == "hdrLevels") {
    int64_t texture = -1;
    if (map && ReadInt64(*map, "texture", &texture)) {
      for (const auto& entry : registrations_) {
        if (entry.second->texture_id != texture) continue;
        const auto levels = entry.second->state->HdrLevels();
        result->Success(flutter::EncodableValue(std::vector<double>{
            levels.center, levels.peak, levels.full_frame}));
        return;
      }
    }
    result->Success();
    return;
  }
  if (call.method_name() == "hdrViewport") {
    int64_t texture = -1, x = 0, y = 0, width = 0, height = 0;
    bool visible = false;
    int status = -1;
    if (map && ReadInt64(*map, "texture", &texture) && ReadBool(*map, "visible", &visible) &&
        ReadInt64(*map, "x", &x) && ReadInt64(*map, "y", &y) &&
        ReadInt64(*map, "width", &width) && ReadInt64(*map, "height", &height)) {
      HdrLayout layout;
      int64_t percent = 100;
      ReadInt64(*map, "highlights", &percent);
      layout.settings = {static_cast<float>(width), static_cast<float>(height),
                         static_cast<float>(std::clamp<int64_t>(percent, 100, 150)) / 100.f, 0.f};
      const auto* value = FindValue(*map, "panels");
      const auto* panels = value ? std::get_if<std::vector<int32_t>>(value) : nullptr;
      if (panels && panels->size() % 5 == 0 && panels->size() <= HdrLayout::kCapacity * 5) {
        for (size_t i = 0; i < panels->size(); i += 5) {
          const auto* r = panels->data() + i;
          layout.Add(static_cast<float>(r[0] - x), static_cast<float>(r[1] - y),
                     static_cast<float>(r[2] - x), static_cast<float>(r[3] - y),
                     static_cast<float>(r[4]));
        }
      }
      const RECT bounds{static_cast<LONG>(x), static_cast<LONG>(y),
                        static_cast<LONG>(x + width), static_cast<LONG>(y + height)};
      for (const auto& entry : registrations_) {
        if (entry.second->texture_id != texture) continue;
        status = entry.second->state->LayoutHdr(width && height ? ActiveTargetWindow() : nullptr,
                                                 bounds, visible, layout);
        break;
      }
    }
    result->Success(flutter::EncodableValue(status));
    return;
  }
  if (call.method_name() == "captureRemoteFrame") {
    std::string remote_id;
    int64_t texture_id = -1, max_width = 0, max_height = 0;
    if (!map || !ReadString(*map, "remoteId", &remote_id) || remote_id.empty() ||
        !ReadInt64(*map, "textureId", &texture_id) || texture_id < 0 ||
        !ReadInt64(*map, "maxWidth", &max_width) || max_width <= 0 ||
        !ReadInt64(*map, "maxHeight", &max_height) || max_height <= 0) {
      result->Success();
      return;
    }
    const auto found = registrations_.find(remote_id);
    if (found == registrations_.end() || found->second->texture_id != texture_id) {
      result->Success();
      return;
    }
    const auto& registration = *found->second;
    auto* capture = new (std::nothrow) RemoteFrameCapture;
    if (!capture || !registration.state->PinRemoteFrame(texture_id, *capture) ||
        !registration.requests->Begin()) {
      delete capture;
      result->Success();
      return;
    }
    capture->max_width = max_width;
    capture->max_height = max_height;
    capture->requests = registration.requests;
    capture->result = std::move(result);
    if (!TrySubmitThreadpoolCallback(RemoteFrameCapture::Run, capture, nullptr)) {
      capture->requests->Finish([&](bool) { capture->result->Success(); });
      delete capture;
    }
    return;
  }
  if (call.method_name() == "registerVideoTexture") {
    std::string remote_id;
    int64_t core_address = 0;
    int64_t setter_address = 0;
    if (!map || !ReadString(*map, "remoteId", &remote_id) || remote_id.empty() ||
        remote_id.find('\0') != std::string::npos ||
        !ReadInt64(*map, "coreHandleAddress", &core_address) ||
        !ReadInt64(*map, "videoCallbackSetterAddress", &setter_address)) {
      result->Success(flutter::EncodableValue());
      return;
    }
    const int64_t texture_id =
        RegisterVideoTexture(remote_id, core_address, setter_address);
    if (texture_id < 0) {
      result->Success(flutter::EncodableValue());
      return;
    }
    result->Success(flutter::EncodableValue(texture_id));
    return;
  }

  if (call.method_name() == "unregisterVideoTexture") {
    std::string remote_id;
    if (map && ReadString(*map, "remoteId", &remote_id)) {
      UnregisterVideoTexture(remote_id, true);
    }
    result->Success();
    return;
  }
  result->NotImplemented();
}

int64_t FarlinkNativePlugin::RegisterVideoTexture(
    const std::string& remote_id, int64_t core_address,
    int64_t setter_address) {
#ifdef FARLINK_UI_PREVIEW
  return -1;
#else
  if (!texture_registrar_ || core_address <= 0 || setter_address <= 0) return -1;
  auto* core = reinterpret_cast<FarlinkCore*>(
      static_cast<uintptr_t>(core_address));
  auto setter = reinterpret_cast<VideoCallbackSetter>(
      static_cast<uintptr_t>(setter_address));

  const auto existing = registrations_.find(remote_id);
  if (existing != registrations_.end()) {
    if (existing->second->core == core && existing->second->setter == setter) {
      return existing->second->texture_id;
    }
    UnregisterVideoTexture(remote_id, existing->second->core == core);
  }

  auto registration = std::make_shared<VideoRegistration>();
  registration->core = core;
  registration->setter = setter;
  registration->state = std::make_shared<VideoTextureState>(texture_registrar_, remote_id);
  const bool native_core = setter == &farlink_core_set_video_callback;
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  if (native_core && engine_->GetGraphicsAdapter(&adapter) &&
      registration->state->EnableDxgi(adapter.Get())) {
    registration->texture = std::make_shared<flutter::TextureVariant>(
        std::in_place_type<flutter::GpuSurfaceTexture>,
        kFlutterDesktopGpuSurfaceTypeDxgiSharedHandle,
        [state = registration->state](size_t, size_t) { return state->AcquireSurface(); });
    registration->texture_id = texture_registrar_->RegisterTexture(registration->texture.get());
  }
  if (registration->texture_id < 0) {
    registration->state->DisableDxgi();
    registration->texture = std::make_shared<flutter::TextureVariant>(
        std::in_place_type<flutter::PixelBufferTexture>,
        [state = registration->state](size_t, size_t) { return state->CopyPixelBuffer(); });
    registration->texture_id = texture_registrar_->RegisterTexture(registration->texture.get());
    if (registration->texture_id < 0) return -1;
  }

  registration->state->SetTextureId(registration->texture_id);
  registration->token = VideoRegistrationRegistry::Instance().Insert(registration->state);
  registrations_.emplace(remote_id, registration);
  auto* token = reinterpret_cast<void*>(registration->token);
  if (native_core) {
    farlink_core_set_windows_video_sink(core, OnVideoFrame, token, {OnGpuFrame, RasterFps});
  } else {
    setter(core, OnVideoFrame, token);
  }
  return registration->texture_id;
#endif
}

void FarlinkNativePlugin::UnregisterVideoTexture(const std::string& remote_id,
                                                 bool detach_core) {
  const auto found = registrations_.find(remote_id);
  if (found == registrations_.end()) return;
  found->second->requests->Invalidate();
  auto registration = std::move(found->second);
  registrations_.erase(found);

  // Mark inactive before removing the registry entry or detaching the core.
  // An already-snapshotted callback only uses this shared state and never
  // dereferences its userdata, so this also closes the unregister race.
  registration->state->Deactivate();
  VideoRegistrationRegistry::Instance().Remove(registration->token);
  if (detach_core) registration->setter(registration->core, nullptr, nullptr);

  auto texture = std::move(registration->texture);
  if (texture_registrar_ && registration->texture_id >= 0) {
    texture_registrar_->UnregisterTexture(
        registration->texture_id,
        [texture = std::move(texture)]() mutable { texture.reset(); });
  }
}

#include "farlink_native_plugin.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <flutter/flutter_engine.h>
#include <flutter/plugin_registrar.h>
#include <flutter/plugin_registrar_windows.h>
#include <flutter/standard_method_codec.h>
#include <flutter_windows.h>
#include <windows.h>
#include <wincodec.h>
#include <wincrypt.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "farlink_core.h"
#include "farlink_native_pixel_frame.h"
#include "resource.h"

#pragma comment(lib, "Comctl32.lib")
#pragma comment(lib, "Crypt32.lib")
#pragma comment(lib, "Windowscodecs.lib")

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

namespace {
constexpr char kNativeChannel[] = "cn.farlink.app/native";
constexpr size_t kMaximumTextureBytes = 512u * 1024u * 1024u;

using VideoCallbackSetter =
    void(__cdecl*)(FarlinkCore*, FarlinkVideoFrameCallback, void*);
using ShellDragCommand = int32_t(__cdecl*)(FarlinkCore*, void*, const char*);

using farlink::windows_runner::FindWritablePixelFrameSlot;
using farlink::windows_runner::NativePixelFrame;

struct PixelBufferLease {
  std::shared_ptr<const NativePixelFrame> frame;
  FlutterDesktopPixelBuffer buffer{};
};

void ReleasePixelBuffer(void* context) {
  delete static_cast<PixelBufferLease*>(context);
}

class VideoTextureState final {
 public:
  VideoTextureState(flutter::TextureRegistrar* registrar, std::string remote_id)
      : registrar_(registrar), remote_id_(std::move(remote_id)) {}

  void SetTextureId(int64_t texture_id) {
    std::lock_guard lock(mutex_);
    texture_id_ = texture_id;
  }

  void Deactivate() {
    std::lock_guard lock(mutex_);
    active_ = false;
    latest_frame_.reset();
  }

  const FlutterDesktopPixelBuffer* CopyPixelBuffer() {
    std::lock_guard lock(mutex_);
    if (!active_ || !latest_frame_) return nullptr;
    auto* lease = new (std::nothrow) PixelBufferLease;
    if (!lease) return nullptr;
    lease->frame = latest_frame_;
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

    std::lock_guard lock(mutex_);
    if (!active_ || !registrar_) return;

    const size_t slot =
        FindWritablePixelFrameSlot(frame_pool_, latest_frame_, rgba_size);
    if (slot == frame_pool_.size()) return;
    auto& frame = frame_pool_[slot];
    if (!frame) frame = std::make_shared<NativePixelFrame>();
    auto writable = frame;
    if (is_bgra) {
      if (!writable->WriteBgra(nv12, w, h)) return;
    } else {
      if (!writable->WriteNv12(nv12, w, h)) return;
    }
    latest_frame_ = std::move(writable);

    // Serialize against Deactivate(): after it returns no producer can touch
    // the registrar, even if the core had already snapshotted our callback.
    registrar_->MarkTextureFrameAvailable(texture_id_);
  }

 private:
  std::mutex mutex_;
  flutter::TextureRegistrar* registrar_ = nullptr;
  const std::string remote_id_;
  int64_t texture_id_ = -1;
  bool active_ = true;
  std::array<std::shared_ptr<NativePixelFrame>, 3> frame_pool_{};
  std::shared_ptr<NativePixelFrame> latest_frame_;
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
    // A fully transparent cursor has no nonzero alpha. Give the legacy AND
    // mask all ones so Windows still treats those pixels as transparent.
    const std::vector<BYTE> mask(static_cast<size_t>((w + 15) / 16 * 2 * h), 0xff);
    icon.hbmMask = CreateBitmap(w, h, 1, 1, mask.data());
    if (icon.hbmMask) {
      cursor = CreateIconIndirect(&icon);
      DeleteObject(icon.hbmMask);
    }
  }
  DeleteObject(icon.hbmColor);
  return cursor;
}

constexpr wchar_t kSessionWindowClassName[] = L"FARLINK_SESSION_WINDOW";
}  // namespace

class FarlinkNativePlugin::PointerState final {
 public:
  explicit PointerState(flutter::MethodChannel<flutter::EncodableValue>* channel)
      : channel_(channel) {}

  ~PointerState() { Reset(); }

  void Reset() {
    ClearRemoteCursor();
    Unlock();
    const UINT_PTR id = reinterpret_cast<UINT_PTR>(this);
    if (view_ && view_ != root_) RemoveWindowSubclass(view_, WindowProc, id);
    if (root_) RemoveWindowSubclass(root_, WindowProc, id);
    root_ = nullptr;
    view_ = nullptr;
  }

  bool SetLock(bool enabled, HWND hwnd, HWND view) {
    if (!enabled) {
      Unlock();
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

  bool CenterPointer() {
    RECT client{};
    if (!GetClientRect(view_, &client) || IsRectEmpty(&client)) return false;
    center_ = {(client.left + client.right) / 2, (client.top + client.bottom) / 2};
    if (!ClientToScreen(view_, &center_)) return false;
    RECT clip{center_.x, center_.y, center_.x + 1, center_.y + 1};
    return ClipCursor(&clip) && SetCursorPos(center_.x, center_.y);
  }

  void Unlock() {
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
      NotifyLock();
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

  void ApplyCursor() const {
    if (!remote_active_ || pointer_locked_ || GetForegroundWindow() != root_) return;
    POINT pos{};
    if (GetCursorPos(&pos) && WindowFromPoint(pos) == view_) SetCursor(remote_cursor_);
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
      case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT && (self->pointer_locked_ ||
            (self->remote_active_ && GetForegroundWindow() == self->root_))) {
          SetCursor(self->pointer_locked_ ? nullptr : self->remote_cursor_);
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
        if (self->pointer_locked_ && (GetKeyState(VK_CONTROL) & 0x8000) &&
            (GetKeyState(VK_MENU) & 0x8000)) {
          self->Unlock();
        }
        break;  // Forward both key edges to Flutter through DefSubclassProc.
      case WM_SIZE:
      case WM_MOVE:
        if (self->pointer_locked_ &&
            ((message == WM_SIZE && wparam == SIZE_MINIMIZED) || !self->CenterPointer())) {
          self->Unlock();
        }
        break;
      case WM_ACTIVATE:
        if (LOWORD(wparam) != WA_INACTIVE) break;
        [[fallthrough]];
      case WM_KILLFOCUS:
      case WM_CLOSE:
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

class FarlinkNativePlugin::SessionWindow final {
 public:
  explicit SessionWindow(
      flutter::MethodChannel<flutter::EncodableValue>* channel)
      : channel_(channel) {}

  ~SessionWindow() { Close(); }

  SessionWindow(const SessionWindow&) = delete;
  SessionWindow& operator=(const SessionWindow&) = delete;

  bool Open(int64_t engine_id, HWND main_hwnd, const std::string& title,
            double width_dips, double height_dips) {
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

    if (!RegisterSessionClass()) return false;

    HMONITOR monitor =
        main_hwnd ? MonitorFromWindow(main_hwnd, MONITOR_DEFAULTTONEAREST)
                  : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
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
    const int min_w_px = static_cast<int>(std::lround(480.0 * scale));
    const int min_h_px = static_cast<int>(std::lround(320.0 * scale));
    const int max_w_px = std::max(min_w_px, static_cast<int>(std::floor(work_w * 0.85)));
    const int max_h_px = std::max(min_h_px, static_cast<int>(std::floor(work_h * 0.85)));
    const int desired_w_px =
        static_cast<int>(std::lround(std::max(480.0, width_dips) * scale));
    const int desired_h_px =
        static_cast<int>(std::lround(std::max(320.0, height_dips) * scale));
    const int target_w = std::clamp(desired_w_px, min_w_px, max_w_px);
    const int target_h = std::clamp(desired_h_px, min_h_px, max_h_px);
    const int origin_x = work.left + (work_w - target_w) / 2;
    const int origin_y = work.top + (work_h - target_h) / 2;

    const std::wstring wide_title = Utf8ToWide(title);
    programmatic_close_ = false;
    fullscreen_ = false;
    small_window_mode_ = false;
    last_maximized_ = false;
    min_width_dips_ = 480;
    min_height_dips_ = 320;
    saved_small_rect_.reset();
    pre_fullscreen_rect_.reset();

    HWND created = CreateWindowExW(
        0, kSessionWindowClassName, wide_title.c_str(),
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, origin_x, origin_y, target_w,
        target_h, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    if (!created) return false;

    ApplyDarkFrameAndExtendTop(hwnd_);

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
    MoveWindow(child_hwnd_, client.left, client.top, client_w, client_h, TRUE);
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);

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
    if (!hwnd_ && !controller_) return;
    programmatic_close_ = true;
    DetachShellDrag();
    if (controller_) {
      auto* controller = controller_;
      controller_ = nullptr;
      child_hwnd_ = nullptr;
      FlutterDesktopViewControllerDestroy(controller);
    }
    if (hwnd_) {
      HWND window = hwnd_;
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
    SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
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

 private:
  static bool RegisterSessionClass() {
    static bool registered = false;
    if (registered) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &SessionWindow::WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(10, 11, 14));
    wc.lpszClassName = kSessionWindowClassName;
    if (!RegisterClassExW(&wc)) {
      if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
      }
    }
    registered = true;
    return true;
  }

  static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam,
                                  LPARAM lparam) noexcept {
    if (message == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
      auto* self = static_cast<SessionWindow*>(cs->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
      if (self) self->hwnd_ = hwnd;
      return TRUE;
    }
    auto* self = reinterpret_cast<SessionWindow*>(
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
        if (!IsIconic(hwnd)) {
          return 1;
        }
        break;
      }

      case WM_NCHITTEST: {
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
        if (!fullscreen_ && wparam != SIZE_MINIMIZED) {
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
          EmitCloseRequested();
          return 0;
        }
        break;
      }

      case WM_DESTROY: {
        DetachShellDrag();
        if (controller_) {
          auto* controller = controller_;
          controller_ = nullptr;
          child_hwnd_ = nullptr;
          FlutterDesktopViewControllerDestroy(controller);
        }
        hwnd_ = nullptr;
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

  void EmitCloseRequested() {
    if (channel_ && !programmatic_close_) {
      channel_->InvokeMethod("onSessionWindowCloseRequested", nullptr);
    }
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
    if (channel_ && !programmatic_close_) {
      flutter::EncodableMap args;
      args[flutter::EncodableValue("focused")] = flutter::EncodableValue(focused);
      channel_->InvokeMethod(
          "onSessionWindowFocusChanged",
          std::make_unique<flutter::EncodableValue>(std::move(args)));
    }
  }

  flutter::MethodChannel<flutter::EncodableValue>* channel_ = nullptr;
  HWND hwnd_ = nullptr;
  HWND child_hwnd_ = nullptr;
  FlutterDesktopViewControllerRef controller_ = nullptr;
  std::optional<int64_t> view_id_;
  bool programmatic_close_ = false;
  bool fullscreen_ = false;
  bool small_window_mode_ = false;
  bool last_maximized_ = false;
  bool pre_fullscreen_was_zoomed_ = false;
  LONG_PTR pre_fullscreen_style_ = 0;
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
};

FarlinkNativePlugin::FarlinkNativePlugin(flutter::FlutterEngine* engine,
                                         void* view) : view_(view) {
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
}

FarlinkNativePlugin::~FarlinkNativePlugin() {
  CloseSessionWindow();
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

std::optional<int64_t> FarlinkNativePlugin::OpenSessionWindow(
    int64_t engine_id, const std::string& title, double width, double height) {
  if (!session_window_) {
    pointer_->Reset();
    session_window_ = std::make_unique<SessionWindow>(channel_.get());
  }
  if (!session_window_->Open(engine_id, MainRootWindow(), title, width, height)) {
    session_window_.reset();
    return std::nullopt;
  }
  return session_window_->view_id();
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
                                                  bool save_restore_frame) {
  if (video_width <= 0 || video_height <= 0) return;
  HWND hwnd = ActiveTargetWindow();
  if (!hwnd || IsZoomed(hwnd) || IsIconic(hwnd)) return;
  if (session_window_ &&
      (session_window_->fullscreen() || session_window_->small_window_mode())) {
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
  const double max_video_w = std::max(min_video_w, std::floor(work_w * 0.90) - frame_x * 2);
  const double max_video_h =
      std::max(min_video_h, std::floor(work_h * 0.90) - chrome_px - frame_y);
  const double aspect =
      static_cast<double>(video_width) / static_cast<double>(video_height);

  double target_video_w = static_cast<double>(video_width);
  if (aspect >= 1.0) {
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
  if (call.method_name() == "setPointerLock" || call.method_name() == "setRemoteCursor") {
    const HWND root = ActiveTargetWindow();
    const HWND view = session_window_ && session_window_->child_hwnd()
                          ? session_window_->child_hwnd()
                          : static_cast<HWND>(view_);
    if (call.method_name() == "setPointerLock") {
      bool enabled = false;
      if (map) ReadBool(*map, "enabled", &enabled);
      result->Success(flutter::EncodableValue(pointer_->SetLock(enabled, root, view)));
    } else {
      if (map) pointer_->SetRemoteCursor(*map, root, view);
      result->Success();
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
  if (call.method_name() == "openSessionWindow") {
    int64_t engine_id = 0;
    std::string title = "Farlink";
    double width = 1120.0;
    double height = 700.0;
    if (!map || !ReadInt64(*map, "engineId", &engine_id)) {
      result->Success();
      return;
    }
    ReadString(*map, "title", &title);
    ReadDouble(*map, "width", &width);
    ReadDouble(*map, "height", &height);
    const auto view_id = OpenSessionWindow(engine_id, title, width, height);
    if (view_id.has_value()) {
      result->Success(flutter::EncodableValue(*view_id));
    } else {
      result->Success();
    }
    return;
  }
  if (call.method_name() == "closeSessionWindow") {
    CloseSessionWindow();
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
    RECT target{static_cast<LONG>(x), static_cast<LONG>(y),
                static_cast<LONG>(x + width), static_cast<LONG>(y + height)};
    MONITORINFO mi{sizeof(mi)};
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
  if (call.method_name() == "fitWindowToRemoteAspect") {
    int64_t vw = 0;
    int64_t vh = 0;
    double chrome_h = 0.0;
    bool save_restore = true;
    if (map) {
      ReadInt64(*map, "videoWidth", &vw);
      ReadInt64(*map, "videoHeight", &vh);
      ReadDouble(*map, "topChromeHeight", &chrome_h);
      ReadBool(*map, "saveRestoreFrame", &save_restore);
    }
    FitWindowToRemoteAspect(static_cast<int>(vw), static_cast<int>(vh),
                            chrome_h, save_restore);
    result->Success();
    return;
  }
  if (call.method_name() == "restorePreSessionWindowFrame") {
    RestorePreSessionWindowFrame();
    result->Success();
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
  registration->texture = std::make_shared<flutter::TextureVariant>(
      std::in_place_type<flutter::PixelBufferTexture>,
      [state = registration->state](size_t /* width */, size_t /* height */) {
        return state->CopyPixelBuffer();
      });
  registration->texture_id = texture_registrar_->RegisterTexture(
      registration->texture.get());
  if (registration->texture_id < 0) return -1;

  registration->state->SetTextureId(registration->texture_id);
  registration->token = VideoRegistrationRegistry::Instance().Insert(registration->state);
  registrations_.emplace(remote_id, registration);
  setter(core, OnVideoFrame, reinterpret_cast<void*>(registration->token));
  return registration->texture_id;
}

void FarlinkNativePlugin::UnregisterVideoTexture(const std::string& remote_id,
                                                 bool detach_core) {
  const auto found = registrations_.find(remote_id);
  if (found == registrations_.end()) return;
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

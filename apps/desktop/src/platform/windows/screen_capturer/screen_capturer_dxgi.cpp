#include "screen_capturer_dxgi.h"
#include "windows_display_key.h"

#include <display_stream_id.h>
#include <dxgi1_5.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <new>
#include <string>
#include <vector>

#include "captured_cursor_state.h"
#include "capture_metrics.h"
#include "cursor_frame_compositor.h"
#include "display_label.h"
#include "dxgi_cursor_state.h"
#include "dxgi_nv12_frames.h"
#include "libyuv.h"
#include "rd_log.h"
#include "scrgb_normalizer.h"
#include "service_host.h"
#include "windows_thread_dpi.h"
#include "../virtual_display/usbmmidd_virtual_display.h"

namespace crossdesk {

namespace {
// Keep static streams available to joining viewers and inside MiniRTC's
// 100 ms active-stream window. Actual presents and cursor changes bypass this.
constexpr auto kStaticRefreshInterval = std::chrono::milliseconds(65);
constexpr auto kFirstPresentTimeout = std::chrono::milliseconds(150);
constexpr auto kTopologyCheckInterval = std::chrono::milliseconds(500);

// Desktop copies and conversions go ahead of the frames a game on the same
// GPU queues. The class belongs to the process and is raised once. A service
// that was not running yet is asked again with a later duplication.
void RaiseCaptureGpuPriority(ID3D11Device* device, const DXGI_ADAPTER_DESC& adapter) {
  Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
  if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(dxgi.GetAddressOf()))))
    dxgi->SetGPUThreadPriority(7);
  static std::atomic<bool> raised{false};
  static std::atomic<ULONGLONG> retry_tick{0};
  const ULONGLONG now = GetTickCount64();
  if (raised.load() || now < retry_tick.load()) return;
  retry_tick.store(now + 30000);
  if (RaiseGpuSchedulingClass(adapter.AdapterLuid, adapter.VendorId)) raised.store(true);
}

// Request a real desktop present through the compositor, keeping HDR and
// cursor handling on the normal DXGI path. Do not wait for WM_PAINT handlers.
void RequestDesktopPresent(RECT area, int monitor) {
  const HWND desktop = GetDesktopWindow();
  MapWindowPoints(nullptr, desktop, reinterpret_cast<POINT*>(&area), 2);
  if (!RedrawWindow(desktop, &area, nullptr,
                    RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN)) {
    LOG_WARN("DXGI: first desktop repaint request failed for monitor {}", monitor);
  }
}

std::wstring GetOutputDeviceId(const std::wstring& device_name) {
  DISPLAY_DEVICEW device{sizeof(device)};
  if (!EnumDisplayDevicesW(device_name.c_str(), 0, &device,
                           EDD_GET_DEVICE_INTERFACE_NAME)) {
    return {};
  }
  return device.DeviceID;
}
}  // namespace

struct ScreenCapturerDxgi::FrameCursor {
  CURSORINFO info{sizeof(CURSORINFO)};
  bool draw = false;
  bool already_embedded = false;

  FrameCursor() = default;
  FrameCursor(const DisplayInfo& display, bool show_cursor) {
    // In separate mode the sampler reads live pointer-plane state directly.
    // Copying that inference into cached frame metadata would keep suppressing
    // the local cursor after DXGI reports it visible again.
    if (!show_cursor || !GetCursorInfo(&info) || !(info.flags & CURSOR_SHOWING)) return;
    const bool separate = SharedDxgiCursorState().ShouldDrawCursor(
        true, display.handle, /*requested_embedded=*/true);
    const RECT bounds{display.left, display.top, display.right, display.bottom};
    draw = separate &&
           (PtInRect(&bounds, info.ptScreenPos) ||
            CursorIntersectsCapture(info, display.left, display.top, display.width,
                                    display.height));
    already_embedded = !separate &&
        MonitorFromPoint(info.ptScreenPos, MONITOR_DEFAULTTONULL) == display.handle;
  }

  bool SameImageAs(const FrameCursor& other) const {
    return already_embedded == other.already_embedded && draw == other.draw &&
           (!draw || (info.hCursor == other.info.hCursor &&
                      info.ptScreenPos.x == other.info.ptScreenPos.x &&
                      info.ptScreenPos.y == other.info.ptScreenPos.y));
  }
};

ScreenCapturerDxgi::ScreenCapturerDxgi() {}
ScreenCapturerDxgi::~ScreenCapturerDxgi() {
  Destroy();
}

int ScreenCapturerDxgi::Init(const int fps, cb_desktop_data cb) {
  try {
    cpu_frames_ = CapturedNv12FramePool::Create();
  } catch (const std::bad_alloc&) {
    return -1;
  }
  fps_ = fps;
  callback_ = cb;
  if (!callback_) {
    LOG_ERROR("DXGI: callback is null");
    return -1;
  }

  display_slots_.Reset();
  display_info_list_.clear();
  topology_refresh_requested_.store(false);
  EnumerateDisplays();
  if (display_info_list_.empty()) {
    LOG_ERROR("DXGI: no displays found");
    return -3;
  }

  monitor_index_ = 0;
  return 0;
}

int ScreenCapturerDxgi::Destroy() {
  Stop();
  ReleaseDuplication();
  outputs_.clear();
  display_info_list_.clear();
  display_slots_.Reset();
  scrgb_normalizer_.reset();
  d3d_context_.Reset();
  d3d_device_.Reset();
  cpu_frames_.reset();
  return 0;
}

int ScreenCapturerDxgi::Start(bool show_cursor) {
  if (running_) return 0;
  show_cursor_ = show_cursor;

  if (!CreateDuplicationForMonitor(monitor_index_)) {
    LOG_ERROR("DXGI: create duplication failed for monitor {}",
              monitor_index_.load());
    return -1;
  }

  color_probe_.Start([](const wchar_t* name) { return QueryDisplayColorState(name); });
  paused_ = false;
  running_ = true;
  thread_ = std::thread([this]() { CaptureLoop(); });
  return 0;
}

int ScreenCapturerDxgi::Stop() {
  if (!running_) return 0;
  running_ = false;
  if (thread_.joinable()) thread_.join();
  color_probe_.Stop();  // No capture gate held during shutdown.
  auto lock = capture_gate_.LockForControl();
  ReleaseDuplication();
  return 0;
}

int ScreenCapturerDxgi::Pause(int) {
  paused_ = true;
  return 0;
}

int ScreenCapturerDxgi::Resume(int) {
  paused_ = false;
  return 0;
}

int ScreenCapturerDxgi::SwitchToKeyed(int slot, const std::string& key) {
  auto lock = capture_gate_.LockForControl();
  if (slot < 0 || slot >= static_cast<int>(display_info_list_.size()) ||
      !WindowsCaptureKeyMatches(display_info_list_[slot], key)) return -1;
  return SwitchToLocked(slot);
}

int ScreenCapturerDxgi::SwitchTo(int monitor_index) {
  auto lock = capture_gate_.LockForControl();
  return SwitchToLocked(monitor_index);
}

int ScreenCapturerDxgi::SwitchToLocked(int monitor_index) {
  if (monitor_index < 0 || monitor_index >= (int)display_info_list_.size()) {
    LOG_ERROR("DXGI: invalid monitor index {}", monitor_index);
    return -1;
  }
  if (monitor_index == monitor_index_ && (!running_ || duplication_)) return 0;
  // Select before Start without allocating a second D3D device/duplication.
  if (!running_) {
    monitor_index_ = monitor_index;
    return 0;
  }
  const int previous = monitor_index_.exchange(monitor_index);
  ReleaseDuplication();
  if (!CreateDuplicationForMonitor(monitor_index)) {
    LOG_ERROR("DXGI: create duplication failed for monitor {}", monitor_index);
    // Keep the backend on the output it was capturing so the wrapper's index
    // and ours do not diverge after a rejected switch.
    monitor_index_ = previous;
    if (!CreateDuplicationForMonitor(previous)) {
      LOG_WARN("DXGI: could not restore duplication for monitor {}", previous);
    }
    return -2;
  }
  LOG_INFO("DXGI: switched to monitor {}:{}", monitor_index_.load(),
           display_info_list_[monitor_index_].name);
  return 0;
}

int ScreenCapturerDxgi::ResetToInitialMonitor() {
  return SwitchTo(0);
}

// Stable topology needs neither a fresh adapter snapshot nor device-name
// lookups on the capture thread. A mode change can preserve the factory.
bool ScreenCapturerDxgi::TopologyCurrent() const {
  if (!topology_factory_ || !topology_factory_->IsCurrent()) return false;
  ScopedWindowsPhysicalCoordinates physical_coordinates;
  int attached = 0;
  for (const auto& display : display_info_list_) {
    if (!display.handle) continue;
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfo(static_cast<HMONITOR>(display.handle), &info) ||
        display.left != info.rcMonitor.left || display.top != info.rcMonitor.top ||
        display.right != info.rcMonitor.right || display.bottom != info.rcMonitor.bottom ||
        display.is_primary != ((info.dwFlags & MONITORINFOF_PRIMARY) != 0)) return false;
    ++attached;
  }
  return attached == GetSystemMetrics(SM_CMONITORS);
}

bool ScreenCapturerDxgi::EnumerateDisplays() {
  ScopedWindowsPhysicalCoordinates physical_coordinates;
  // Factories cache adapter topology. Refresh the factory as well as outputs.
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  const HRESULT factory_result =
      CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
  if (FAILED(factory_result)) {
    LOG_ERROR("DXGI: CreateDXGIFactory1 failed, hr={}", (int)factory_result);
    return false;
  }
  struct Output {
    DisplayInfo display;
    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    std::string identity;
  };
  std::vector<Output> current;
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  for (UINT a = 0;
       factory->EnumAdapters(a, adapter.ReleaseAndGetAddressOf()) !=
       DXGI_ERROR_NOT_FOUND; ++a) {
    if (!adapter) break;
    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    for (UINT o = 0; adapter->EnumOutputs(o, output.ReleaseAndGetAddressOf()) !=
                       DXGI_ERROR_NOT_FOUND; ++o) {
      if (!output) break;
      DXGI_OUTPUT_DESC desc{};
      if (FAILED(output->GetDesc(&desc)) || !desc.AttachedToDesktop) continue;
      MONITORINFOEX mi{};
      mi.cbSize = sizeof(mi);
      if (!GetMonitorInfo(desc.Monitor, &mi)) continue;
      const auto device_id = GetOutputDeviceId(desc.DeviceName);
      current.push_back({
          DisplayInfo(desc.Monitor, GetDisplayLabel(desc.DeviceName),
                       (mi.dwFlags & MONITORINFOF_PRIMARY) != 0,
                       mi.rcMonitor.left, mi.rcMonitor.top,
                       mi.rcMonitor.right, mi.rcMonitor.bottom),
          output, WideToUtf8(device_id.empty() ? desc.DeviceName : device_id)});
    }
  }
  std::stable_partition(current.begin(), current.end(),
                         [](const auto& item) { return item.display.is_primary; });
  std::vector<std::string> identities;
  for (const auto& item : current) identities.push_back(item.identity);
  const auto slots = display_slots_.Update(identities);
  std::vector<DisplayInfo> displays;
  std::vector<Microsoft::WRL::ComPtr<IDXGIOutput>> outputs;
  bool changed = slots.size() != display_info_list_.size();
  for (size_t slot = 0; slot < slots.size(); ++slot) {
    if (slots[slot] < 0) {
      auto missing = display_info_list_[slot];
      missing.handle = nullptr;
      missing.left = missing.top = missing.right = missing.bottom = 0;
      missing.width = missing.height = 0;
      missing.is_primary = false;
      displays.push_back(std::move(missing));
      outputs.emplace_back();
    } else {
      const auto& item = current[slots[slot]];
      displays.push_back(item.display);
      outputs.push_back(item.output);
    }
    if (slot >= display_info_list_.size()) continue;
    const auto& before = display_info_list_[slot];
    const auto& after = displays.back();
    changed = changed || before.handle != after.handle ||
              before.left != after.left || before.top != after.top ||
              before.right != after.right || before.bottom != after.bottom ||
              before.is_primary != after.is_primary || before.name != after.name;
  }
  display_info_list_ = std::move(displays);
  outputs_ = std::move(outputs);
  topology_factory_ = std::move(factory);
  if (changed) {
    for (size_t slot = 0; slot < display_info_list_.size(); ++slot) {
      const auto& display = display_info_list_[slot];
      LOG_INFO("DXGI: session display slot={} name='{}' available={} "
               "bounds=({},{};{},{}), selected={}",
               slot, display.name, outputs_[slot] != nullptr,
               display.left, display.top, display.right, display.bottom,
               static_cast<int>(slot) == monitor_index_.load());
    }
  }
  return changed;
}

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__) || USE_CUDA)
namespace {
bool SupportsD3D11VideoProcessorNv12(ID3D11Device* device, UINT width,
                                     UINT height) {
  if (!device) return false;
  Microsoft::WRL::ComPtr<ID3D11VideoDevice> video;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&video)))) return false;
  D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{};
  content.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
  content.InputWidth = width > 0 ? width : 1920;
  content.InputHeight = height > 0 ? height : 1080;
  content.OutputWidth = content.InputWidth;
  content.OutputHeight = content.InputHeight;
  content.InputFrameRate = content.OutputFrameRate = {60, 1};
  content.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
  UINT input_flags = 0, output_flags = 0;
  return SUCCEEDED(
             video->CreateVideoProcessorEnumerator(&content, &enumerator)) &&
         SUCCEEDED(enumerator->CheckVideoProcessorFormat(
             DXGI_FORMAT_B8G8R8A8_UNORM, &input_flags)) &&
         (input_flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) != 0 &&
         SUCCEEDED(enumerator->CheckVideoProcessorFormat(DXGI_FORMAT_NV12,
                                                         &output_flags)) &&
         (output_flags & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) != 0;
}
}  // namespace
#endif

bool ScreenCapturerDxgi::CreateDuplicationForMonitor(int monitor_index) {
  SharedDxgiCursorState().Reset();
  if (monitor_index < 0 || monitor_index >= (int)outputs_.size() ||
      !outputs_[monitor_index]) return false;

  // Outputs may move between GPU adapters when the display topology changes.
  // Desktop Duplication requires the D3D device to be created from the same
  // adapter as the selected IDXGIOutput.
  Microsoft::WRL::ComPtr<IDXGIAdapter> output_adapter;
  HRESULT hr = outputs_[monitor_index]->GetParent(
      IID_PPV_ARGS(output_adapter.GetAddressOf()));
  if (FAILED(hr) || !output_adapter) {
    LOG_ERROR("DXGI: get adapter for output {} failed, hr={}", monitor_index,
              (int)hr);
    return false;
  }

  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
  flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
  D3D_FEATURE_LEVEL feature_levels[] = {
      D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0};
  D3D_FEATURE_LEVEL out_level{};
  Microsoft::WRL::ComPtr<ID3D11Device> output_device;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> output_context;
  hr = D3D11CreateDevice(
      output_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags,
      feature_levels, ARRAYSIZE(feature_levels), D3D11_SDK_VERSION,
      output_device.GetAddressOf(), &out_level, output_context.GetAddressOf());
  if (FAILED(hr)) {
    LOG_ERROR("DXGI: create D3D device for output adapter {} failed, hr={}",
              monitor_index, (int)hr);
    return false;
  }
  d3d_context_ = std::move(output_context);
  d3d_device_ = std::move(output_device);
  // The normalizer is bound to the capture device, which is recreated with
  // the duplication.
  scrgb_normalizer_.reset();
  color_state_ = DisplayColorState{};
  next_color_query_tick_ = 0;

  Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
  hr = outputs_[monitor_index]->QueryInterface(
      IID_PPV_ARGS(output1.GetAddressOf()));
  if (FAILED(hr)) {
    LOG_ERROR("DXGI: Query IDXGIOutput1 failed, hr={}", (int)hr);
    return false;
  }

  duplication_.Reset();
  bool fp16_requested = false;
  if (!fp16_duplication_disabled_) {
    // DuplicateOutput1 can return the FP16 scRGB desktop that HDR and
    // Advanced Color compose. The legacy call converts it to clipped BGRA8
    // first, which is the washed-out HDR output this path avoids.
    Microsoft::WRL::ComPtr<IDXGIOutput5> output5;
    if (SUCCEEDED(outputs_[monitor_index]->QueryInterface(
            IID_PPV_ARGS(output5.GetAddressOf())))) {
      const DXGI_FORMAT formats[] = {DXGI_FORMAT_R16G16B16A16_FLOAT,
                                     DXGI_FORMAT_B8G8R8A8_UNORM};
      hr = output5->DuplicateOutput1(
          d3d_device_.Get(), 0, ARRAYSIZE(formats), formats,
          duplication_.GetAddressOf());
      if (SUCCEEDED(hr)) {
        fp16_requested = true;
      } else {
        LOG_WARN(
            "DXGI: DuplicateOutput1 failed (hr={}); using 8-bit "
            "DuplicateOutput",
            (int)hr);
        duplication_.Reset();
      }
    }
  }
  if (!duplication_) {
    hr =
        output1->DuplicateOutput(d3d_device_.Get(), duplication_.GetAddressOf());
    if (FAILED(hr)) {
      LOG_ERROR("DXGI: DuplicateOutput failed, hr={}", (int)hr);
      return false;
    }
  }

  staging_.Reset();
  DXGI_OUTDUPL_DESC desc{};
  duplication_->GetDesc(&desc);
  rotation_ = desc.Rotation;
  const bool fp16_desktop =
      desc.ModeDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
  // Keep the initial decision synchronous. Cache only the GDI source name
  // for periodic refreshes, never a backend object.
  color_device_ = {};
  DXGI_OUTPUT_DESC color_desc{};
  if (SUCCEEDED(outputs_[monitor_index]->GetDesc(&color_desc))) {
    std::copy_n(color_desc.DeviceName, color_device_.size(), color_device_.begin());
    color_state_ = QueryDisplayColorState(color_device_.data());
  }
  hdr_source_.store(fp16_desktop && color_state_.hdr10);
  next_color_query_tick_ = GetTickCount64() + 1000;
  if (color_state_.hdr10 && !fp16_desktop) {
    LOG_WARN(
        "DXGI: HDR output captured as 8-bit BGRA; the FP16 desktop is "
        "unavailable and highlights will clip");
  }
  // Enable GPU BGRA->NV12 conversion (and GPU scaling / 1.5 Bpp NV12 readback)
  // on every hardware D3D11 adapter whose VideoProcessor supports BGRA->NV12
  // (NVIDIA, AMD, Intel; skip Microsoft WARP software adapter 0x1414).
  // DxgiNv12Frames::Init and DxgiNv12Frame::Init still verify keyed-mutex
  // shared handles at runtime and fall back cleanly to CPU composition if
  // unsupported by the driver.
#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__) || USE_CUDA)
  // FP16 presents are tone-mapped to the same BGRA8 input on this device.
  // A 4:2:0 session can keep that texture on the GPU even on HDR desktops.
  if (rotation_ == DXGI_MODE_ROTATION_IDENTITY ||
      rotation_ == DXGI_MODE_ROTATION_UNSPECIFIED) {
    DXGI_ADAPTER_DESC adapter{};
    if (SUCCEEDED(output_adapter->GetDesc(&adapter)) &&
        adapter.VendorId != 0x1414 &&
        SupportsD3D11VideoProcessorNv12(d3d_device_.Get(), desc.ModeDesc.Width,
                                        desc.ModeDesc.Height)) {
      gpu_frames_ = std::make_unique<DxgiNv12Frames>(d3d_device_.Get());
    }
  }
#endif
  DXGI_ADAPTER_DESC adapter_desc{};
  output_adapter->GetDesc(&adapter_desc);
  RaiseCaptureGpuPriority(d3d_device_.Get(), adapter_desc);
  DXGI_OUTPUT_DESC output_desc{};
  software_cursor_output_ =
      SUCCEEDED(outputs_[monitor_index]->GetDesc(&output_desc)) &&
      IsUsbmmiddDisplayDevice(output_desc.DeviceName);
  SharedDxgiCursorState().BeginOutput(
      display_info_list_[monitor_index].handle, software_cursor_output_);
  last_logged_cursor_embedding_ = -1;
  LOG_INFO(
      "DXGI: duplication ready, monitor={}, rotation={}, adapter='{}', "
      "requested_fp16={}, desktop_format={}, hdr10={}, "
      "sdr_white_level={}",
      monitor_index, static_cast<int>(rotation_),
      WideToUtf8(adapter_desc.Description), fp16_requested,
      static_cast<int>(desc.ModeDesc.Format), color_state_.hdr10,
      color_state_.sdr_white_level);
  return true;
}

void ScreenCapturerDxgi::ReleaseDuplication() {
  // A stopped candidate may be destroyed after its replacement has started.
  // Only the live duplication owns the shared pointer-plane state.
  if (duplication_) SharedDxgiCursorState().Reset();
  ++duplication_generation_;
  gpu_frames_.reset();
  staging_.Reset();
  ReleaseAcquiredFrame();
  duplication_.Reset();
}

HRESULT ScreenCapturerDxgi::ReleaseAcquiredFrame() {
  if (!frame_acquired_) return S_OK;
  frame_acquired_ = false;
  const HRESULT result = duplication_->ReleaseFrame();
  if (FAILED(result))
    LOG_WARN("DXGI: ReleaseFrame failed, hr=0x{:08X}",
             static_cast<uint32_t>(result));
  return result;
}

bool ScreenCapturerDxgi::StageTexture(ID3D11Texture2D* texture) {
  // Pointer-only replays may stage the retained clean desktop, not the
  // acquired texture of a new present.
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  return StageTexture(texture, desc);
}

bool ScreenCapturerDxgi::StageTexture(
    ID3D11Texture2D* texture, const D3D11_TEXTURE2D_DESC& source_desc) {
  // Both the planar and NV12 CPU converters consume four bytes per pixel.
  // Never issue a raw FP16 readback, including for pointer-only replays.
  if (source_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
      source_desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM) return false;
  if (!staging_ || staging_desc_.Width != source_desc.Width ||
      staging_desc_.Height != source_desc.Height ||
      staging_desc_.Format != source_desc.Format ||
      staging_desc_.MipLevels != source_desc.MipLevels ||
      staging_desc_.ArraySize != source_desc.ArraySize ||
      staging_desc_.SampleDesc.Count != source_desc.SampleDesc.Count ||
      staging_desc_.SampleDesc.Quality != source_desc.SampleDesc.Quality) {
    staging_.Reset();
    auto desc = source_desc;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(d3d_device_->CreateTexture2D(&desc, nullptr, &staging_))) return false;
    staging_desc_ = desc;
  }
  d3d_context_->CopyResource(staging_.Get(), texture);
  return true;
}

void ScreenCapturerDxgi::RefreshDisplayColorState(int monitor_index) {
  const ULONGLONG now = GetTickCount64();
  if (monitor_index < 0 ||
      monitor_index >= static_cast<int>(outputs_.size()) ||
      !outputs_[monitor_index]) return;

  DisplayColorState state{};
  if (color_probe_.active() && color_device_[0]) {
    const auto result = color_probe_.Poll(color_device_, duplication_generation_,
                                          now, next_color_query_tick_);
    if (!result) return;
    state = *result;
  } else {
    // Preserve the old recovery path if no worker or GDI name is available.
    if (now < next_color_query_tick_) return;
    next_color_query_tick_ = now + 1000;
    state = QueryDisplayColorState(outputs_[monitor_index].Get());
  }
  if (!state.queried) return;
  if (state.hdr10 != color_state_.hdr10 ||
      state.sdr_white_level != color_state_.sdr_white_level ||
      state.color_space != color_state_.color_space) {
    LOG_INFO(
        "DXGI: output color changed, monitor={}, hdr10={}, color_space={}, "
        "sdr_white_level={}",
        monitor_index, state.hdr10, static_cast<int>(state.color_space),
        state.sdr_white_level);
  }
  color_state_ = state;
}

ID3D11Texture2D* ScreenCapturerDxgi::NormalizeScRgbFrame(
    int monitor_index, ID3D11Texture2D* source, bool request_pq, int short_edge) {
  if (!source || !d3d_device_) return nullptr;
  if (!scrgb_normalizer_) {
    scrgb_normalizer_ = std::make_unique<ScRgbNormalizer>(d3d_device_.Get());
  }
  // Only a confirmed HDR10 output enables the white-level scale and the
  // HDR-only highlight shoulder. An output that IDXGIOutput6 cannot describe
  // keeps the plain sRGB transfer rather than guessing at HDR.
  const bool hdr10 = color_state_.queried && color_state_.hdr10;
  const auto plan =
      PlanSdrNormalization(true, hdr10, color_state_.sdr_white_level);
  hdr_source_.store(hdr10);
  return scrgb_normalizer_->Convert(source, plan, hdr10 && request_pq, short_edge,
                                    desktop_hdr_mapping_.load());
}

OwnedCapturedNv12Frame ScreenCapturerDxgi::ConvertFrame(
    int frame_monitor, const FrameCursor& cursor, bool* cursor_embedded,
    CursorFrameCompositor& compositor, bool true_color,
    const MiniRtcNativeVideoFrame*& planar, bool* still_drawing) {
  planar = nullptr;
  *cursor_embedded = false;
  if (!staging_) return {};
  D3D11_MAPPED_SUBRESOURCE mapped{};
  const HRESULT hr = d3d_context_->Map(staging_.Get(), 0, D3D11_MAP_READ,
      still_drawing ? D3D11_MAP_FLAG_DO_NOT_WAIT : 0, &mapped);
  if (still_drawing) *still_drawing = hr == DXGI_ERROR_WAS_STILL_DRAWING;
  if (FAILED(hr)) {
    return {};
  }

  auto pixels = static_cast<const uint8_t*>(mapped.pData);
  int stride = static_cast<int>(mapped.RowPitch);
  int logical_width = static_cast<int>(staging_desc_.Width);
  int logical_height = static_cast<int>(staging_desc_.Height);
  libyuv::RotationMode rotation = libyuv::kRotate0;
  switch (rotation_) {
    case DXGI_MODE_ROTATION_ROTATE90:
      rotation = libyuv::kRotate90;
      break;
    case DXGI_MODE_ROTATION_ROTATE180:
      rotation = libyuv::kRotate180;
      break;
    case DXGI_MODE_ROTATION_ROTATE270:
      rotation = libyuv::kRotate270;
      break;
    default:
      break;
  }
  if (rotation != libyuv::kRotate0) {
    const bool swap_axes = rotation != libyuv::kRotate180;
    const int rotated_width = swap_axes ? logical_height : logical_width;
    rotated_frame_.resize(static_cast<size_t>(logical_width) * logical_height *
                          4);
    if (libyuv::ARGBRotate(pixels, stride, rotated_frame_.data(),
                           rotated_width * 4, logical_width, logical_height,
                           rotation) != 0) {
      d3d_context_->Unmap(staging_.Get(), 0);
      return {};
    }
    pixels = rotated_frame_.data();
    stride = rotated_width * 4;
    if (swap_axes) std::swap(logical_width, logical_height);
  }
  int even_width = logical_width & ~1;
  int even_height = logical_height & ~1;
  if (even_width <= 0 || even_height <= 0) {
    d3d_context_->Unmap(staging_.Get(), 0);
    return {};
  }

  *cursor_embedded = cursor.already_embedded;
  if (staging_desc_.Format == DXGI_FORMAT_R10G10B10A2_UNORM) {
    // The GDI cursor compositor accepts BGRA8 only. Keep the separate
    // pointer rather than mixing sRGB bytes into packed PQ code values.
    planar = planar_frames_.UnpackPq(pixels, stride, even_width, even_height);
    d3d_context_->Unmap(staging_.Get(), 0);
    return {};
  }
  if (cursor.draw) {
    const auto& display = display_info_list_[frame_monitor];
    if (const auto* composited =
            compositor.Draw(pixels, stride, even_width, even_height,
                            cursor.info, display.left, display.top)) {
      pixels = composited;
      stride = even_width * 4;
      *cursor_embedded = true;
    }
  }

  if (true_color) {
    planar = planar_frames_.Convert(pixels, stride, even_width, even_height);
    d3d_context_->Unmap(staging_.Get(), 0);
    return {};
  }
  auto frame = cpu_frames_->ConvertFromArgb(pixels, stride, even_width,
                                             even_height);
  d3d_context_->Unmap(staging_.Get(), 0);
  return frame;
}

void ScreenCapturerDxgi::CaptureLoop() {
  // A game uses every core. The thread that copies and converts each desktop
  // frame must not wait for a time slice behind it.
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
  ScopedWindowsPhysicalCoordinates physical_coordinates;
  CursorFrameCompositor cursor_compositor;
  DxgiCaptureMetrics metrics;
  const int timeout_ms = (std::max)(1, 1000 / (std::max)(1, fps_));
  bool cached_frame_valid = false;
  bool cached_cursor_embedded = false;
  FrameCursor cached_cursor;
  // Static replays borrow the last immutable frame. A new conversion acquires
  // independent storage even if MiniRTC still retains an earlier descriptor.
  OwnedCapturedNv12Frame cached_cpu;
  // The pool owns this slot until the next conversion on this thread.
  const MiniRtcNativeVideoFrame* cached_planar = nullptr;
  Microsoft::WRL::ComPtr<DxgiNv12Frame> cached_gpu;
  bool cached_gpu_has_cursor = false;
  // True while staging_ holds the latest desktop present, which happens after
  // a CPU conversion. A GPU-only present leaves only source_ current.
  bool staging_current = false;
  // A long Map can itself cause the first coalesced present. Keep probing
  // nonblocking for a short burst after pressure, not just that one frame.
  // At most one outstanding copy survives a loop iteration.
  std::chrono::steady_clock::time_point overlap_until{};
  bool pending = false;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> spare;
  D3D11_TEXTURE2D_DESC spare_desc{};
  const auto swap_stages = [&] {
    staging_.Swap(spare);
    std::swap(staging_desc_, spare_desc);
  };
  const auto deliver = [&](int monitor, bool embedded) {
    const auto stream_id = MakeDisplayStreamId(monitor);
    CapturedCursorFrameScope cursor_scope(embedded);
    if (cached_gpu) {
      const auto* frame = cached_gpu->Descriptor();
      callback_(nullptr, frame->width * frame->height * 3 / 2, frame->width,
                frame->height, stream_id.c_str(), frame);
    } else if (cached_planar) {
      callback_(nullptr, static_cast<int>(minirtc::I444Size(*cached_planar)),
                cached_planar->width, cached_planar->height, stream_id.c_str(), cached_planar);
    } else if (cached_cpu) {
      const auto* frame = cached_cpu->Descriptor();
      callback_(nullptr, static_cast<int>(cached_cpu->Size()), frame->width,
                frame->height, stream_id.c_str(), frame);
    }
  };
  std::chrono::steady_clock::time_point last_delivery{};
  int cached_monitor = -1;
  uint64_t cached_generation = 0;
  const auto started = std::chrono::steady_clock::now();
  auto next_topology_check = started + kTopologyCheckInterval;
  auto request_present_at = started + kFirstPresentTimeout;
  unsigned acquire_failures = 0;
  bool last_pq_request = false;
  int last_short_edge = 0;
  auto cursor_revision = SharedDxgiCursorState().CursorVisibilityRevision();
  // Elevate capture thread priority and register with MMCSS ("Games") so DWM
  // desktop acquisition is scheduled ahead of background work under heavy GPU/CPU load.
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
  using AvSetMmThreadCharacteristicsWFn = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
  using AvRevertMmThreadCharacteristicsFn = BOOL(WINAPI*)(HANDLE);
  HMODULE avrt_mod = LoadLibraryW(L"avrt.dll");
  HANDLE mmcss_handle = nullptr;
  AvRevertMmThreadCharacteristicsFn av_revert = nullptr;
  if (avrt_mod) {
    auto av_set = reinterpret_cast<AvSetMmThreadCharacteristicsWFn>(
        GetProcAddress(avrt_mod, "AvSetMmThreadCharacteristicsW"));
    av_revert = reinterpret_cast<AvRevertMmThreadCharacteristicsFn>(
        GetProcAddress(avrt_mod, "AvRevertMmThreadCharacteristics"));
    if (av_set) {
      DWORD task_idx = 0;
      mmcss_handle = av_set(L"Games", &task_idx);
    }
  }
  struct MmcssGuard {
    HANDLE handle;
    AvRevertMmThreadCharacteristicsFn revert;
    HMODULE mod;
    ~MmcssGuard() {
      if (handle && revert) revert(handle);
      if (mod) FreeLibrary(mod);
    }
  } mmcss_guard{mmcss_handle, av_revert, avrt_mod};
  while (running_) {
    if (paused_) {
      if (cached_frame_valid)
        request_present_at = std::chrono::steady_clock::now() + kFirstPresentTimeout;
      cached_gpu.Reset();
      cached_cpu.reset();
      cached_gpu_has_cursor = false;
      staging_current = false;
      cached_frame_valid = false;
      pending = false;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      continue;
    }

    // Duplication/staging textures belong to one monitor. Do not release or
    // replace them in SwitchTo while AcquireNextFrame/Map is using them.
    auto capture_lock = capture_gate_.LockForCapture();
    if (paused_ || !running_) continue;
    const auto now = std::chrono::steady_clock::now();
    metrics.Tick(now);
    if (cached_generation != duplication_generation_) {
      // A switched or lost output may never deliver another present.
      cached_generation = duplication_generation_;
      pending = false;
      overlap_until = {};
      spare.Reset();
      request_present_at = now + kFirstPresentTimeout;
      cached_gpu.Reset();
      cached_cpu.reset();
      cached_gpu_has_cursor = false;
      staging_current = false;
      cached_frame_valid = false;
    }
    const auto revision = SharedDxgiCursorState().CursorVisibilityRevision();
    // An IDD can bake the pointer into the last desktop texture. Retire that
    // cached texture when the user helper hides/restores the system cursor;
    // pointer-only updates must not keep replaying its old image.
    const bool refresh = topology_refresh_requested_.exchange(false) ||
                         revision != cursor_revision;
    cursor_revision = revision;
    if (refresh || now >= next_topology_check) {
      next_topology_check = now + kTopologyCheckInterval;
      const bool changed = (refresh || !duplication_ || !TopologyCurrent()) && EnumerateDisplays();
      if (changed || refresh || !duplication_) {
        cached_frame_valid = false;
        staging_current = false;
        ReleaseDuplication();
        CreateDuplicationForMonitor(monitor_index_.load());
        capture_lock.unlock();
        if (callback_)
          callback_(nullptr, ScreenCapturer::kDisplayTopologyChanged,
                    0, 0, "", nullptr);
        continue;
      }
    }
    if (!duplication_) {
      cached_frame_valid = false;
      staging_current = false;
      capture_lock.unlock();
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      continue;
    }

    const int frame_monitor = monitor_index_.load();
    // Apply a completed refresh between frames, before the next acquisition.
    if (scrgb_normalizer_ && !pending) RefreshDisplayColorState(frame_monitor);
    const bool draw_cursor = show_cursor_.load(std::memory_order_relaxed);
    const auto read_cursor = [&] {
      return FrameCursor(display_info_list_[frame_monitor], draw_cursor);
    };
    // Cursor compositing and rotation consume native desktop coordinates.
    const bool upright = rotation_ == DXGI_MODE_ROTATION_IDENTITY ||
                         rotation_ == DXGI_MODE_ROTATION_UNSPECIFIED;
    const int short_edge = !draw_cursor && upright ? capture_short_edge_.load() : 0;
    const bool true_color = true_color_.load();
    const bool request_pq = true_color && hdr_enabled_.load();
    const bool pipelined = true_color && upright && !draw_cursor;
    if (request_pq != last_pq_request || short_edge != last_short_edge ||
        (pending && !pipelined)) {
      pending = false;
      spare.Reset();
      last_pq_request = request_pq;
      last_short_edge = short_edge;
      cached_frame_valid = staging_current = false;
      request_present_at = std::chrono::steady_clock::now();
    }
    const auto readback = [&](const FrameCursor& cursor, bool* embedded, bool* busy = nullptr) {
      const auto start = DxgiCaptureMetrics::Clock::now();
      cached_cpu = ConvertFrame(frame_monitor, cursor, embedded, cursor_compositor,
                                true_color, cached_planar, busy);
      if (busy && *busy) return;
      const auto finish = DxgiCaptureMetrics::Clock::now();
      const auto us = DxgiCaptureMetrics::Micros(finish - start);
      if (pipelined && us >= 4000) overlap_until = finish + std::chrono::milliseconds(500);
      ++metrics.readbacks;
      metrics.readback_us += us;
      metrics.max_readback_us = (std::max)(metrics.max_readback_us, us);
      metrics.width = staging_desc_.Width;
      metrics.height = staging_desc_.Height;
    };
    if (pending) {
      bool busy = false;
      readback({}, &cached_cursor_embedded, &busy);
      if (!busy) {
        pending = false;
        staging_current = cached_frame_valid = cached_planar != nullptr;
        if (cached_frame_valid) {
          cached_monitor = frame_monitor;
          cached_cursor = {};
          last_delivery = std::chrono::steady_clock::now();
          capture_lock.unlock();
          deliver(frame_monitor, false);
        }
        continue;
      }
    }
    const auto deliver_cached = [&](bool pointer_shape_changed) {
      if (pending) return;
      if (!cached_frame_valid) {
        // Timeouts and pointer-only updates carry no desktop image. Ask for
        // one repaint per start, output change or resume on a static desktop.
        if (std::chrono::steady_clock::now() >= request_present_at) {
          request_present_at = (std::chrono::steady_clock::time_point::max)();
          const auto& display = display_info_list_[frame_monitor];
          const RECT area{display.left, display.top, display.right, display.bottom};
          capture_lock.unlock();
          RequestDesktopPresent(area, frame_monitor);
        }
        return;
      }
      if (cached_monitor != frame_monitor || !callback_) return;
      const auto cursor = read_cursor();
      const bool format_changed = true_color != (cached_planar != nullptr);
      const bool redraw = format_changed || !cursor.SameImageAs(cached_cursor) ||
                          (cursor.draw && pointer_shape_changed);
      const auto delivery_time = std::chrono::steady_clock::now();
      if (!redraw && delivery_time - last_delivery < kStaticRefreshInterval)
        return;
      // A failed GDI cursor draw is retried on the next refresh.
      const bool needs_conversion =
          redraw || (cursor.draw && !cached_cursor_embedded);
      const auto convert_cpu = [&]() {
        // A GPU-only present leaves source_ current but staging_ stale.
        if (!staging_current) {
          if (!gpu_frames_ || !gpu_frames_->CleanDesktop() ||
              !StageTexture(gpu_frames_->CleanDesktop())) {
            return false;
          }
          staging_current = true;
        }
        cached_gpu.Reset();
        cached_gpu_has_cursor = false;
        cached_cpu.reset();
        readback(cursor, &cached_cursor_embedded);
        return cached_cpu || cached_planar;
      };
      if (needs_conversion) {
        bool have_frame = false;
        if (cursor.draw) {
          // Pointer-only updates reuse the clean desktop already on the
          // device. No new acquire and no full-screen readback is involved.
          if (gpu_frames_ && !true_color && !staging_current) {
            // This redraw supersedes the cached frame. Release our reference
            // before asking the pool for a slot; encoder-owned slots remain
            // protected and the CPU fallback uses the clean desktop.
            cached_gpu.Reset();
            const auto& display = display_info_list_[cached_monitor];
            bool drawn = false;
            auto gpu = gpu_frames_->RecaptureWithCursor(
                cursor.info, display.left, display.top, &drawn);
            if (gpu) {
              cached_gpu = gpu;
              cached_cpu.reset();
              cached_gpu_has_cursor = drawn;
              cached_cursor_embedded = cursor.already_embedded || drawn;
              have_frame = true;
            }
          }
          if (!have_frame) {
            if (!convert_cpu()) {
              cached_frame_valid = false;
              return;
            }
            have_frame = true;
          }
        } else {
          if (cached_gpu && !cached_gpu_has_cursor && !true_color) {
            // The cached frame already matches the hidden/embedded pointer.
            cached_cursor_embedded = cursor.already_embedded;
            have_frame = true;
          } else if (gpu_frames_ && !true_color && !staging_current) {
            // Removing a drawn cursor also supersedes the cached image.
            cached_gpu.Reset();
            auto gpu = gpu_frames_->Recapture();
            if (gpu) {
              cached_gpu = gpu;
              cached_cpu.reset();
              cached_gpu_has_cursor = false;
              cached_cursor_embedded = cursor.already_embedded;
              have_frame = true;
            }
          }
          if (!have_frame) {
            if (!convert_cpu()) {
              cached_frame_valid = false;
              return;
            }
            have_frame = true;
          }
        }
        if (!have_frame) return;
      }
      cached_cursor = cursor;
      last_delivery = delivery_time;
      capture_lock.unlock();
      deliver(cached_monitor, cached_cursor_embedded);
    };
    DXGI_OUTDUPL_FRAME_INFO frame_info{};
    Microsoft::WRL::ComPtr<IDXGIResource> desktop_resource;
    const auto acquire_start = DxgiCaptureMetrics::Clock::now();
    HRESULT hr = duplication_->AcquireNextFrame(
        pending ? 1 : (cached_frame_valid ? timeout_ms : (std::min)(timeout_ms, 16)),
        &frame_info, desktop_resource.GetAddressOf());
    {
      const auto us = DxgiCaptureMetrics::Micros(DxgiCaptureMetrics::Clock::now() - acquire_start);
      metrics.acquire_us += us;
      metrics.max_acquire_us = (std::max)(metrics.max_acquire_us, us);
      if (hr == DXGI_ERROR_WAIT_TIMEOUT) ++metrics.timeouts;
      if (SUCCEEDED(hr) && frame_info.LastPresentTime.QuadPart != 0) {
        ++metrics.presents;
        if (frame_info.AccumulatedFrames > 1) metrics.coalesced += frame_info.AccumulatedFrames - 1;
      }
    }
    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
      // DXGI explicitly reports an unchanged desktop. Re-emit only a frame
      // successfully acquired for this monitor to keep delivering static frames.
      deliver_cached(false);
      continue;
    }
    // Never replay a cached image after an acquisition/conversion failure or
    // a backend rebuild. Display recovery retains the session privacy state.
    if (FAILED(hr)) {
      cached_frame_valid = false;
      staging_current = false;
      LOG_ERROR("DXGI: AcquireNextFrame failed, hr={}", (int)hr);
      ReleaseDuplication();
      // A single ACCESS_LOST (mode switch, fullscreen toggle, UAC return) is
      // rebuilt on the next iteration. Only repeated failures fall back to
      // the 500 ms topology cadence so a broken output does not spin while
      // recreating D3D devices.
      if (++acquire_failures == 1) {
        next_topology_check = std::chrono::steady_clock::now();
      }
      continue;
    }
    frame_acquired_ = true;
    acquire_failures = 0;

    if (frame_info.LastMouseUpdateTime.QuadPart != 0) {
      const bool visible = frame_info.PointerPosition.Visible != FALSE;
      void* monitor = display_info_list_[frame_monitor].handle;
      if (!visible) {
        CURSORINFO info{sizeof(CURSORINFO)};
        if (!GetCursorInfo(&info) || !(info.flags & CURSOR_SHOWING) ||
            MonitorFromPoint(info.ptScreenPos, MONITOR_DEFAULTTONULL) != monitor)
          monitor = nullptr;
      }
      SharedDxgiCursorState().Update(frame_info.LastMouseUpdateTime.QuadPart,
                                     visible, monitor);
    }

    // A successful acquire can contain only a cursor update. It is not a new
    // desktop image; in particular, do not seed a newly rebuilt capture with
    // its surface. Keep the last confirmed desktop until a present arrives.
    if (frame_info.LastPresentTime.QuadPart == 0) {
      if (FAILED(ReleaseAcquiredFrame())) {
        cached_frame_valid = false;
        staging_current = false;
        ReleaseDuplication();
        next_topology_check = std::chrono::steady_clock::now();
      } else {
        deliver_cached(frame_info.PointerShapeBufferSize != 0);
      }
      continue;
    }
    cached_frame_valid = false;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> acquired_tex;
    if (desktop_resource) {
      hr = desktop_resource->QueryInterface(
          IID_PPV_ARGS(acquired_tex.GetAddressOf()));
      if (FAILED(hr)) {
        ReleaseAcquiredFrame();
        continue;
      }
    } else {
      ReleaseAcquiredFrame();
      continue;
    }

    // The acquisition and the normalizer each own their texture throughout
    // conversion. HDR stays at ten bits and never enters a BGRA converter.
    auto* desktop_bgra = acquired_tex.Get();
    D3D11_TEXTURE2D_DESC desktop_bgra_desc{};
    acquired_tex->GetDesc(&desktop_bgra_desc);
    if (desktop_bgra_desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
      auto* normalized = NormalizeScRgbFrame(frame_monitor, acquired_tex.Get(), request_pq,
                                             short_edge);
      if (!normalized) {
        if (!logged_fp16_failure_) {
          LOG_WARN(
              "DXGI: HDR scRGB normalization failed; re-duplicating with "
              "8-bit BGRA");
          logged_fp16_failure_ = true;
        }
        // The legacy conversion clips HDR, but it is the OS-supported
        // fallback and keeps the session alive with valid 8-bit frames.
        fp16_duplication_disabled_ = true;
        cached_frame_valid = false;
        staging_current = false;
        ReleaseAcquiredFrame();
        ReleaseDuplication();
        next_topology_check = std::chrono::steady_clock::now();
        continue;
      }
      desktop_bgra = normalized;
      // The normalizer's BGRA target has a different description from the
      // acquired FP16 texture. Share the actual target description instead.
      desktop_bgra->GetDesc(&desktop_bgra_desc);
    } else if (desktop_bgra_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
      if (!logged_unexpected_format_) {
        LOG_WARN(
            "DXGI: unsupported desktop format {}; re-duplicating with "
            "8-bit BGRA",
            static_cast<int>(desktop_bgra_desc.Format));
        logged_unexpected_format_ = true;
      }
      cached_frame_valid = false;
      staging_current = false;
      ReleaseAcquiredFrame();
      ReleaseDuplication();
      next_topology_check = std::chrono::steady_clock::now();
      continue;
    }

    const auto cursor = read_cursor();
    cached_planar = nullptr;
    cached_cpu.reset();
    cached_gpu.Reset();
    cached_gpu_has_cursor = false;
    bool cursor_embedded = cursor.already_embedded;
    bool converted = false;
    if (gpu_frames_ && !true_color) {
      if (cursor.draw) {
        const auto& display = display_info_list_[frame_monitor];
        bool drawn = false;
        cached_gpu = gpu_frames_->ConvertWithCursor(
            desktop_bgra, desktop_bgra_desc, cursor.info, display.left,
            display.top, &drawn);
        if (cached_gpu) {
          cached_gpu_has_cursor = drawn;
          cursor_embedded = cursor.already_embedded || drawn;
          converted = true;
          staging_current = false;
        }
      } else {
        cached_gpu = gpu_frames_->Convert(desktop_bgra, desktop_bgra_desc, short_edge);
        if (cached_gpu) {
          cursor_embedded = cursor.already_embedded;
          converted = true;
          staging_current = false;
        }
      }
    }
    if (cached_gpu) {
      metrics.width = cached_gpu->Descriptor()->width;
      metrics.height = cached_gpu->Descriptor()->height;
    }
    bool needs_cpu_convert = false;
    if (!converted) {
      if (pending) swap_stages();
      if (StageTexture(desktop_bgra, desktop_bgra_desc)) {
        // Flush the GPU copy and release the DXGI acquired frame BEFORE doing
        // CPU Map()+YUV444 conversion so DWM and 3D games never stall waiting
        // on our readback under high GPU load (04-04).
        d3d_context_->Flush();
        needs_cpu_convert = true;
      }
    }
    // Release the DXGI frame immediately after GPU-side work is queued.
    if (FAILED(ReleaseAcquiredFrame())) {
      staging_current = false;
      cached_frame_valid = false;
      ReleaseDuplication();
      next_topology_check = std::chrono::steady_clock::now();
      continue;
    }
    if (pipelined && frame_info.AccumulatedFrames > 1)
      overlap_until = now + std::chrono::milliseconds(500);
    if (needs_cpu_convert && pipelined && (pending || now < overlap_until)) {
      // If a new present arrived first, its copy is already on the GPU.
      // Drain the previous one before accepting any more work. Both are
      // upright, separate-cursor frames from this duplication generation.
      if (pending) {
        swap_stages();
        ++metrics.overlapped;
        readback({}, &cursor_embedded);
        swap_stages();
        if (cached_planar) {
          capture_lock.unlock();
          deliver(frame_monitor, false);
        }
      }
      pending = true;
      staging_current = false;
      continue;
    }
    pending = false;
    if (needs_cpu_convert) {
      readback(cursor, &cursor_embedded);
      converted = cached_cpu || cached_planar;
      staging_current = converted;
    }
    if (!converted) cached_frame_valid = false;

    if (converted && frame_monitor == monitor_index_.load() && callback_) {
      if (last_logged_cursor_embedding_ < 0 ||
          (software_cursor_output_ &&
           last_logged_cursor_embedding_ != static_cast<int>(cursor_embedded))) {
        LOG_DEBUG("DXGI cursor: monitor={} usbmmidd={} mouse_update={} "
                 "separate_pointer_visible={} pointer_shape_bytes={} "
                 "compose_cursor={} embedded={}",
                 frame_monitor, software_cursor_output_,
                 frame_info.LastMouseUpdateTime.QuadPart,
                 frame_info.PointerPosition.Visible != FALSE,
                 frame_info.PointerShapeBufferSize,
                 show_cursor_.load(std::memory_order_relaxed), cursor_embedded);
        last_logged_cursor_embedding_ = static_cast<int>(cursor_embedded);
      }
    }
    capture_lock.unlock();

    if (converted && frame_monitor == monitor_index_.load() && callback_) {
      cached_cursor = cursor;
      last_delivery = std::chrono::steady_clock::now();
      deliver(frame_monitor, cursor_embedded);
      cached_cursor_embedded = cursor_embedded;
      cached_monitor = frame_monitor;
      cached_frame_valid = true;
    }
  }
}

}  // namespace crossdesk

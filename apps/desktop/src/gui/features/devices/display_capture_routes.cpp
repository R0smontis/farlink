// SPDX-License-Identifier: GPL-3.0-only
#if defined(_WIN32) || defined(__APPLE__)

#include "features/devices/session_device_manager.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <shared_mutex>
#include <utility>

#include <display_stream_id.h>
#include <video_frame_rate.h>

#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "screen_capturer.h"

#ifdef _WIN32
#include "platform/windows/screen_capturer/screen_capturer_dxgi.h"
#include "platform/windows/screen_capturer/screen_capturer_gdi.h"
#include "platform/windows/screen_capturer/screen_capturer_win.h"
#include "platform/windows/screen_capturer/windows_display_key.h"
#include "platform/windows/windows_thread_dpi.h"
#else
#include "platform/macos/screen_capturer/display_resolution_mac.h"
#include "platform/macos/screen_capturer/screen_capturer_sck.h"
#endif

namespace crossdesk {
namespace {
using Clock = std::chrono::steady_clock;

bool DisplayKey(const DisplayInfo& display, std::string& key) {
  if (!display.handle || display.width <= 0 || display.height <= 0) return false;
#ifdef _WIN32
  ScopedWindowsPhysicalCoordinates physical;
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  return GetMonitorInfoW(static_cast<HMONITOR>(display.handle), &info) &&
         info.rcMonitor.left == display.left && info.rcMonitor.top == display.top &&
         info.rcMonitor.right == display.right && info.rcMonitor.bottom == display.bottom &&
         WindowsResolutionDeviceKey(info.szDevice, key);
#else
  CGDirectDisplayID id = 0;
  return ResolveMacResolutionDisplay(display, id, key);
#endif
}

bool SameOutput(const DisplayInfo& a, const DisplayInfo& b) {
  return a.handle && a.handle == b.handle && a.width == b.width && a.height == b.height &&
         a.left == b.left && a.top == b.top;
}
}  // namespace

// Owned and stopped on the device thread. A late backend callback retains
// only its own gate, never the replacement capturer or its logical slot.
struct SessionDeviceManager::AdditionalDisplay {
  struct Gate {
    std::atomic<bool> live{true};
    std::atomic<bool> first{true};
    std::atomic<int> backend_slot{-1};
  };
  DisplayInfo display;
  std::string key;
  std::shared_ptr<Gate> gate = std::make_shared<Gate>();
  std::unique_ptr<ScreenCapturer> source;
  bool cursor = false;
  bool native_switch_failed = false;

  AdditionalDisplay(const DisplayInfo& info, std::string identity)
      : display(info), key(std::move(identity)) {}
  ~AdditionalDisplay() {
    gate->live.store(false);
    if (source) source->Stop();
  }
};

#ifdef __APPLE__
bool SessionDeviceManager::CaptureCursorEmbeddedOn(int slot) {
  std::lock_guard selection(display_selection_mutex_);
  if (slot < 0 || slot == owner_.selected_display_.load()) return CaptureCursorEmbedded();
  const auto it = additional_displays_.find(slot);
  return it != additional_displays_.end() && it->second->source &&
         it->second->source->CaptureCursorEmbedded();
}
#endif

int SessionDeviceManager::SwitchDisplay(const std::string& controller,
                                        int slot, const std::string* expected) {
  std::lock_guard selection(display_selection_mutex_);
  if (!screen_capturer_ || slot < 0 ||
      static_cast<size_t>(slot) >= registered_display_stream_count_) return -1;
  const auto displays = display_info_list();
  if (static_cast<size_t>(slot) >= displays.size()) return -1;

  uint64_t ticket = 0;
  bool shared = false;
  {
    std::shared_lock lock(owner_.connection_status_mutex_);
    const auto& rows = owner_.incoming_sessions_.rows();
    const auto it = rows.find(controller);
    if (it == rows.end()) return -1;
    ticket = it->second.ticket;
    shared = std::any_of(rows.begin(), rows.end(), [&](const auto& row) {
      return row.first != controller && row.second.video;
    });
  }
  if (!shared && additional_displays_.empty()) {
    // Preserve native single-viewer switching, including secure desktop,
    // privacy, HDR and headless recovery.
    const int rc = expected ? screen_capturer_->SwitchToKeyed(slot, *expected)
                            : screen_capturer_->SwitchTo(slot);
    if (rc != 0) return rc;
    owner_.selected_display_ = slot;
    SyncDisplayInfo();
  } else {
    // A second controller changes only its own subscription. Do not repoint
    // the primary duplication or a sibling's running ScreenCaptureKit stream.
    std::string key;
    if (!DisplayKey(displays[slot], key) || (expected && *expected != key)) return -1;
#ifdef _WIN32
    auto* windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_);
    if (windows && !windows->AllowsAdditionalOutput(slot, displays[slot].handle)) return -1;
#endif
  }
  {
    std::unique_lock lock(owner_.connection_status_mutex_);
    const auto current = display_info_list();
    if (static_cast<size_t>(slot) >= current.size() ||
        current[slot].session_binding != displays[slot].session_binding ||
        (!current[slot].session_binding && current[slot].handle != displays[slot].handle) ||
        !current[slot].handle || current[slot].width <= 0 || current[slot].height <= 0)
      return -1;
    // SwitchToKeyed may itself rebuild the native monitor handle. A matching
    // nonzero binding belongs to the same verified lease, never a replacement.
    if (!owner_.incoming_sessions_.SelectDisplay(
            controller, ticket, slot, current[slot].handle, current[slot].session_binding)) return -1;
  }
  display_routes_dirty_.store(true);
  capture_chroma_dirty_.store(true);
  return 0;
}

void SessionDeviceManager::ApplyCaptureFormat(ScreenCapturer* capture,
                                              const CaptureFormat& format) {
#ifdef _WIN32
  if (auto* windows = dynamic_cast<ScreenCapturerWin*>(capture))
    windows->SetCaptureShortEdge(format.short_edge);
  if (auto* dxgi = dynamic_cast<ScreenCapturerDxgi*>(capture))
    dxgi->SetCaptureShortEdge(format.short_edge);
  capture->SetDesktopHdrMapping(format.desktop_mapping);
#else
  if (auto* mac = dynamic_cast<ScreenCapturerSck*>(capture))
    mac->SetCaptureShortEdge(format.short_edge);
#endif
  capture->SetTrueColorEnabled(format.true_color);
  capture->SetHdrEnabled(format.hdr);
}

void SessionDeviceManager::RefreshCaptureChroma(
    const std::vector<std::string>& controllers) {
  next_capture_chroma_probe_ = Clock::now() + std::chrono::seconds(1);
  // A phone on a different display must not change the desktop's native
  // resolution, chroma or HDR mapping.
  std::shared_lock sessions(owner_.connection_status_mutex_);
  const auto by_display = owner_.incoming_sessions_.VideoRoutes(controllers);
  sessions.unlock();
  const auto primary = by_display.find(owner_.selected_display_.load());
  if (primary != by_display.end())
    ApplyCaptureFormat(screen_capturer_, CaptureFormatFor(primary->second));
  for (const auto& [slot, output] : additional_displays_) {
    const auto it = by_display.find(slot);
    if (it != by_display.end())
      ApplyCaptureFormat(output->source.get(), CaptureFormatFor(it->second));
  }
}

void SessionDeviceManager::StopAdditionalDisplays() {
  std::lock_guard selection(display_selection_mutex_);
  additional_displays_.clear();
  display_routes_dirty_.store(true);
}

void SessionDeviceManager::UpdateAdditionalDisplays(
    const std::vector<std::string>& controllers) {
  const auto now = Clock::now();
  if (!display_routes_dirty_.exchange(false) && now < next_output_check_) return;
  next_output_check_ = now + std::chrono::milliseconds(500);
  std::lock_guard selection(display_selection_mutex_);
  const int primary = owner_.selected_display_.load();
  std::shared_lock sessions(owner_.connection_status_mutex_);
  auto wanted = owner_.incoming_sessions_.VideoRoutes(controllers);
  sessions.unlock();
  const bool single_viewer = wanted.size() == 1 && wanted.begin()->second.size() == 1;
  wanted.erase(primary);
  if (wanted.empty() && additional_displays_.empty()) return;
  const auto displays = display_info_list();
  const bool cursor = ShouldCaptureCursor();
  std::erase_if(additional_displays_, [&](const auto& entry) {
    const auto& [slot, output] = entry;
    if (!wanted.contains(slot) || static_cast<size_t>(slot) >= displays.size() ||
        output->display.session_binding != displays[slot].session_binding ||
        !output->gate->live.load() || !SameOutput(output->display, displays[slot]))
      return true;
    std::string key;
    if (!DisplayKey(displays[slot], key) || key != output->key) return true;
    if (cursor != output->cursor && !output->source->SetCursorCapture(cursor))
      output->cursor = cursor;
    return false;
  });

  for (const auto& [slot, peers] : wanted) {
    const auto active = additional_displays_.find(slot);
    if (active != additional_displays_.end() &&
        (!single_viewer || active->second->native_switch_failed)) continue;
    if (static_cast<size_t>(slot) >= displays.size() || IsHostScreenLocked()) continue;
    const auto& display = displays[slot];
    std::string key;
    if (!DisplayKey(display, key)) continue;
#ifdef _WIN32
    auto* windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_);
    if (!windows || !windows->AllowsAdditionalOutput(slot, display.handle)) continue;
#endif
    const auto format = CaptureFormatFor(peers);
    if (single_viewer) {
      // The last viewer may be on an auxiliary output. Release its duplicate
      // before moving the native backend there (DXGI permits one per output
      // per process). Never change the viewer's selected slot in this handoff.
      additional_displays_.erase(slot);
      if (screen_capturer_->SwitchToKeyed(slot, key) == 0) {
        owner_.selected_display_ = slot;
        ApplyCaptureFormat(screen_capturer_, format);
        force_keyframe_on_next_frame_.store(true, std::memory_order_release);
        SyncDisplayInfo();
        continue;
      }
      // Some indirect displays need the GDI fallback below. Do not tear
      // down a working fallback on each periodic topology check.
    }
    const auto start = [&](std::unique_ptr<ScreenCapturer> capture) {
      auto output = std::make_shared<AdditionalDisplay>(display, key);
      output->source = std::move(capture);
      output->cursor = cursor;
      output->native_switch_failed = single_viewer;
      auto& source = *output->source;
      auto callback = [this, gate = output->gate, slot, monitor = display.handle,
                       stream = MakeDisplayStreamId(slot)](
          unsigned char* data, int size, int width, int height, const char* label,
          const MiniRtcNativeVideoFrame* native) {
        if (!gate->live.load()) return;
        if (size == ScreenCapturer::kBackendReset ||
            size == ScreenCapturer::kDisplayTopologyChanged) {
          gate->live.store(false);
          display_routes_dirty_.store(true);
          return;
        }
        const auto index = DisplayStreamIndex(label ? label : "");
        if (!index || static_cast<int>(*index) != gate->backend_slot.load() ||
            (!native && !data) || size <= 0 || width <= 0 || height <= 0 ||
            IsHostScreenLocked()) return;
#ifdef _WIN32
        auto* windows = static_cast<ScreenCapturerWin*>(screen_capturer_);
        if (!windows->AllowsAdditionalOutput(slot, monitor)) return;
#else
        const auto id = static_cast<CGDirectDisplayID>(reinterpret_cast<uintptr_t>(monitor));
        if (!CGDisplayIsActive(id) || CGDisplayIsInMirrorSet(id)) return;
#endif
        MiniRtcVideoFrame frame{};
        frame.data = reinterpret_cast<const char*>(data);
        frame.size = size;
        frame.width = width;
        frame.height = height;
        frame.native_frame = native;
        ForwardDisplayFrame(stream, frame, gate->first.exchange(false), Clock::now());
      };
      if (source.Init(kMaxVideoFrameRate, std::move(callback)) != 0) return false;
      const auto outputs = source.GetDisplayInfoList();
      for (size_t i = 0; i < outputs.size(); ++i) {
        if (!SameOutput(display, outputs[i])) continue;
        const int index = static_cast<int>(i);
        if (source.SwitchToKeyed(index, key) != 0) return false;
        output->gate->backend_slot.store(index);
        ApplyCaptureFormat(&source, format);
        if (source.Start(cursor) != 0) return false;
        additional_displays_.emplace(slot, std::move(output));
        LOG_INFO("Started independent capture for display {}", slot);
        return true;
      }
      return false;
    };
#ifdef _WIN32
    auto dxgi = std::make_unique<ScreenCapturerDxgi>();
    dxgi->UseIndependentPointerPlane();
    if (start(std::move(dxgi))) continue;
    // Some indirect display drivers do not expose a duplication interface.
    if (start(std::make_unique<ScreenCapturerGdi>())) continue;
#else
    auto sck = std::make_unique<ScreenCapturerSck>();
    sck->SetVirtualDisplayEnabled(false);
    if (start(std::move(sck))) continue;
#endif
    LOG_WARN("Cannot capture additional display {}, retrying after topology refresh", slot);
  }
}

}  // namespace crossdesk
#endif

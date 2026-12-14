#include "screen_capturer_gdi.h"
#include "windows_display_key.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <new>
#include <string>
#include <vector>

#include <display_stream_id.h>
#include "captured_cursor_state.h"
#include "cursor_draw.h"
#include "display_label.h"
#include "rd_log.h"

namespace crossdesk {
namespace {

// Capture-thread-only scratch storage. ConvertFromArgb produces its own NV12
// frame, so the DIB never escapes the capture loop or an active monitor.
class GdiCaptureSurface {
 public:
  GdiCaptureSurface() = default;
  ~GdiCaptureSurface() { Reset(); }
  GdiCaptureSurface(const GdiCaptureSurface&) = delete;
  GdiCaptureSurface& operator=(const GdiCaptureSurface&) = delete;

  bool Ensure(HDC source, int monitor, int width, int height, DWORD& error) {
    if (dc_ && source_ == source && monitor_ == monitor && width_ == width &&
        height_ == height) {
      return true;
    }
    Reset();

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    dc_ = CreateCompatibleDC(source);
    if (dc_) dib_ = CreateDIBSection(dc_, &bmi, DIB_RGB_COLORS,
                                     &bits_, nullptr, 0);
    if (dib_ && bits_) previous_ = SelectObject(dc_, dib_);
    if (!previous_ || previous_ == HGDI_ERROR) {
      error = GetLastError();
      previous_ = nullptr;
      Reset();
      return false;
    }

    source_ = source;
    monitor_ = monitor;
    width_ = width;
    height_ = height;
    return true;
  }

  void Reset() {
    if (previous_) SelectObject(dc_, previous_);
    // Delete the DC before the DIB so even a failed restore cannot leave the
    // bitmap selected into a live DC.
    if (dc_) DeleteDC(dc_);
    if (dib_) DeleteObject(dib_);
    source_ = dc_ = nullptr;
    dib_ = nullptr;
    previous_ = nullptr;
    bits_ = nullptr;
  }

  HDC dc() const { return dc_; }
  const uint8_t* bits() const { return static_cast<const uint8_t*>(bits_); }

 private:
  HDC dc_ = nullptr;
  HDC source_ = nullptr;
  HBITMAP dib_ = nullptr;
  HGDIOBJ previous_ = nullptr;
  void* bits_ = nullptr;
  int monitor_ = -1;
  int width_ = 0;
  int height_ = 0;
};

}  // namespace

ScreenCapturerGdi::ScreenCapturerGdi() {}
ScreenCapturerGdi::~ScreenCapturerGdi() {
  Stop();
  Destroy();
}

BOOL CALLBACK ScreenCapturerGdi::EnumMonitorProc(HMONITOR hMonitor, HDC, LPRECT,
                                                 LPARAM data) {
  auto displays = reinterpret_cast<std::vector<DisplayInfo>*>(data);
  MONITORINFOEX mi{};
  mi.cbSize = sizeof(MONITORINFOEX);
  if (GetMonitorInfo(hMonitor, &mi)) {
    std::string name = GetDisplayLabel(mi.szDevice);
    bool is_primary = (mi.dwFlags & MONITORINFOF_PRIMARY) ? true : false;
    DisplayInfo info((void*)hMonitor, name, is_primary, mi.rcMonitor.left,
                     mi.rcMonitor.top, mi.rcMonitor.right, mi.rcMonitor.bottom);
    if (is_primary)
      displays->insert(displays->begin(), info);
    else
      displays->push_back(info);
  }
  return TRUE;
}

void ScreenCapturerGdi::EnumerateDisplays() {
  display_info_list_.clear();
  EnumDisplayMonitors(nullptr, nullptr, EnumMonitorProc,
                      (LPARAM)&display_info_list_);
}

int ScreenCapturerGdi::Init(const int fps, cb_desktop_data cb) {
  try {
    cpu_frames_ = CapturedNv12FramePool::Create();
  } catch (const std::bad_alloc&) {
    return -1;
  }
  fps_ = fps;
  callback_ = cb;
  if (!callback_) {
    LOG_ERROR("GDI: callback is null");
    return -1;
  }
  EnumerateDisplays();
  if (display_info_list_.empty()) {
    LOG_ERROR("GDI: no displays found");
    return -2;
  }
  monitor_index_ = 0;
  initial_monitor_index_ = monitor_index_;
  return 0;
}

int ScreenCapturerGdi::Destroy() {
  Stop();
  cpu_frames_.reset();
  return 0;
}

int ScreenCapturerGdi::Start(bool show_cursor) {
  if (running_) return 0;
  show_cursor_ = show_cursor;
  paused_ = false;
  running_ = true;
  thread_ = std::thread([this]() { CaptureLoop(); });
  return 0;
}

int ScreenCapturerGdi::Stop() {
  if (!running_) return 0;
  running_ = false;
  if (thread_.joinable()) thread_.join();
  return 0;
}

int ScreenCapturerGdi::Pause(int monitor_index) {
  paused_ = true;
  return 0;
}

int ScreenCapturerGdi::Resume(int monitor_index) {
  paused_ = false;
  return 0;
}

int ScreenCapturerGdi::SwitchToKeyed(int slot, const std::string& key) {
  if (slot < 0 || slot >= static_cast<int>(display_info_list_.size()) ||
      !WindowsCaptureKeyMatches(display_info_list_[slot], key)) return -1;
  return SwitchTo(slot);
}

int ScreenCapturerGdi::SwitchTo(int monitor_index) {
  if (monitor_index < 0 || monitor_index >= (int)display_info_list_.size()) {
    LOG_ERROR("GDI: invalid monitor index {}", monitor_index);
    return -1;
  }
  monitor_index_ = monitor_index;
  LOG_INFO("GDI: switched to monitor {}:{}", monitor_index_.load(),
           display_info_list_[monitor_index_].name);
  return 0;
}

int ScreenCapturerGdi::ResetToInitialMonitor() {
  if (display_info_list_.empty()) return -1;
  int target = initial_monitor_index_;
  if (target < 0 || target >= (int)display_info_list_.size()) return -1;
  monitor_index_ = target;
  LOG_INFO("GDI: reset to initial monitor {}:{}", monitor_index_.load(),
           display_info_list_[monitor_index_].name);
  return 0;
}

void ScreenCapturerGdi::CaptureLoop() {
  int interval_ms = fps_ > 0 ? (1000 / fps_) : 16;
  HDC screen_dc = GetDC(nullptr);
  GdiCaptureSurface surface;
  const auto release_desktop_dc = [&] {
    surface.Reset();
    if (screen_dc) ReleaseDC(nullptr, screen_dc);
    screen_dc = nullptr;
  };
  bool dc_error_logged = false;
  bool capture_error_logged = false;
  while (running_) {
    if (paused_) {
      surface.Reset();
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      continue;
    }
    if (!screen_dc) {
      // The screen DC can be unavailable during a desktop switch; retry so
      // capture resumes once the desktop is reachable again.
      if (!dc_error_logged) {
        LOG_WARN("GDI: GetDC(nullptr) failed, error={}; retrying",
                 GetLastError());
        dc_error_logged = true;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
      screen_dc = GetDC(nullptr);
      continue;
    }
    dc_error_logged = false;

    int idx = monitor_index_.load();
    if (idx < 0 || idx >= static_cast<int>(display_info_list_.size())) {
      surface.Reset();
      LOG_ERROR("GDI: CaptureLoop invalid monitor_index {} (list size {})",
                idx, display_info_list_.size());
      std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
      continue;
    }
    const auto& di = display_info_list_[idx];
    int left = di.left;
    int top = di.top;
    int width = di.width & ~1;
    int height = di.height & ~1;
    if (width <= 0 || width > (std::numeric_limits<int>::max)() / 4 ||
        height <= 0) {
      surface.Reset();
      std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
      continue;
    }

    DWORD allocation_error = 0;
    if (!surface.Ensure(screen_dc, idx, width, height, allocation_error)) {
      LOG_WARN("GDI: frame buffer allocation failed ({}x{}), error={}", width,
               height, allocation_error);
      std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
      continue;
    }

    if (!BitBlt(surface.dc(), 0, 0, width, height, screen_dc, left, top,
                SRCCOPY | CAPTUREBLT)) {
      if (!capture_error_logged) {
        LOG_WARN("GDI: BitBlt failed, error={}; reacquiring desktop DC", GetLastError());
        capture_error_logged = true;
      }
      release_desktop_dc();
      std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
      continue;
    }

    bool cursor_embedded = false;
    if (show_cursor_) {
      CURSORINFO ci{};
      ci.cbSize = sizeof(CURSORINFO);
      if (GetCursorInfo(&ci)) {
        cursor_embedded =
            DrawCursorInCapture(surface.dc(), ci, left, top, width, height);
      }
    }
    // BitBlt covers the full DIB, but queued GDI work can still fail. Never
    // convert stale pixels from a reused DIB when the batch failed.
    if (!GdiFlush()) {
      if (!capture_error_logged) {
        LOG_WARN("GDI: drawing batch failed; reacquiring desktop DC");
        capture_error_logged = true;
      }
      release_desktop_dc();
      std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
      continue;
    }
    capture_error_logged = false;

    if (callback_) {
      CapturedCursorFrameScope cursor_scope(cursor_embedded);
      const std::string stream_id = MakeDisplayStreamId(idx);
      if (true_color_.load()) {
        if (const auto* frame = planar_frames_.Convert(surface.bits(), width * 4, width, height))
          callback_(nullptr, static_cast<int>(minirtc::I444Size(*frame)), width, height,
                    stream_id.c_str(), frame);
      } else if (auto frame = cpu_frames_->ConvertFromArgb(surface.bits(), width * 4, width, height)) {
        callback_(nullptr, static_cast<int>(frame->Size()), width, height,
                  stream_id.c_str(), frame->Descriptor());
      }
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms));
  }
  release_desktop_dc();
}

}  // namespace crossdesk

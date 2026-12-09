// Manual, interactive Windows fixture. Only frame metadata and handle counts
// leave the production capture callback; frame pixel storage is never read here.

#include <Windows.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "captured_cursor_state.h"
#include "display_resolution_win.h"
#include "display_stream_id.h"
#include "screen_capturer_gdi.h"

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr int kCycles = 10;
constexpr int kCaptureFps = 60;

using crossdesk::DisplayResolution;

bool ValidNativeFrame(unsigned char* data, int size, int width, int height,
                      const MiniRtcNativeVideoFrame* native) {
  if (data || !native || width <= 0 || height <= 0 || ((width | height) & 1) ||
      size < 0) return false;
  const uint64_t pixels = static_cast<uint64_t>(width) * height;
  if (static_cast<uint64_t>(size) != pixels + pixels / 2 ||
      native->struct_size < sizeof(*native) ||
      native->type != MiniRtcNativeVideoFrameCpuNv12 ||
      native->width != static_cast<uint32_t>(width) ||
      native->height != static_cast<uint32_t>(height) || !native->owner ||
      !native->retain || !native->release || !native->copy_to_nv12 ||
      crossdesk::current_frame_has_cursor) return false;
  const auto& planes = native->payload.cpu_nv12;
  return planes.y_plane && planes.uv_plane &&
         planes.y_stride >= native->width && planes.uv_stride >= native->width;
}

DisplayResolution CaptureExtent(DisplayResolution size) {
  return {size.width & ~1, size.height & ~1};
}

class ResizeFrames {
 public:
  struct Counts {
    unsigned old_size = 0, new_size = 0, other = 0, invalid = 0;
    Clock::time_point first_old{}, last_old{}, first_new{}, last_new{};

    std::pair<const char*, int> Outcome() const {
      if (other || invalid || (old_size && new_size)) return {"mixed_or_invalid", 2};
      if (old_size >= 2 && last_old - first_old >= 1s) return {"old_size_sustained", 1};
      if (new_size >= 2 && last_new - first_new >= 1s) return {"new_size_sustained", 0};
      return {old_size || new_size ? "insufficient_coverage" : "no_frames", 2};
    }
  };

  void Arm(DisplayResolution before, DisplayResolution after,
           Clock::time_point start) {
    std::lock_guard lock(mutex_);
    before_ = CaptureExtent(before);
    after_ = CaptureExtent(after);
    start_ = start;
    counts_ = {};
  }

  void Observe(unsigned char* data, int size, int width, int height,
               const char* wire_id, const MiniRtcNativeVideoFrame* native) {
    const auto seen = Clock::now();
    if (!wire_id || std::string_view(wire_id) != "Display1") return;
    std::lock_guard lock(mutex_);
    if (!start_ || seen < *start_ || seen >= *start_ + 2s) return;
    if (!ValidNativeFrame(data, size, width, height, native)) {
      ++counts_.invalid;
    } else if (DisplayResolution{width, height} == before_) {
      if (counts_.old_size++ == 0) counts_.first_old = seen;
      counts_.last_old = seen;
    } else if (DisplayResolution{width, height} == after_) {
      if (counts_.new_size++ == 0) counts_.first_new = seen;
      counts_.last_new = seen;
    } else {
      ++counts_.other;
    }
  }

  Counts Snapshot() {
    std::lock_guard lock(mutex_);
    return counts_;
  }

 private:
  std::mutex mutex_;
  std::optional<Clock::time_point> start_;
  DisplayResolution before_, after_;
  Counts counts_;
};

class FirstFrameProbe {
 public:
  struct Result {
    int64_t elapsed_us;
    bool valid;
  };

  void Arm(std::string wire_id, int width, int height) {
    std::lock_guard lock(mutex_);
    wire_id_ = std::move(wire_id);
    width_ = width & ~1;
    height_ = height & ~1;
    result_.reset();
    started_ = Clock::now();
  }

  void Observe(unsigned char* data, int size, int width, int height,
               const char* wire_id, const MiniRtcNativeVideoFrame* native) {
    const auto seen = Clock::now();
    std::lock_guard lock(mutex_);
    if (result_ || wire_id_.empty() || seen < started_ || !wire_id ||
        wire_id_ != wire_id) {
      return;
    }

    const bool valid = width == width_ && height == height_ &&
                       ValidNativeFrame(data, size, width, height, native);
    result_ = Result{std::chrono::duration_cast<std::chrono::microseconds>(
                         seen - started_).count(),
                     valid};
    cv_.notify_one();
  }

  std::optional<Result> Wait() {
    std::unique_lock lock(mutex_);
    cv_.wait_until(lock, started_ + 5s, [this] { return result_.has_value(); });
    const auto result = result_;
    wire_id_.clear();  // Later frames are outside this observation window.
    return result;
  }

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  std::string wire_id_;
  int width_ = 0;
  int height_ = 0;
  Clock::time_point started_{};
  std::optional<Result> result_;
};

std::optional<DWORD> GdiObjects() {
  SetLastError(ERROR_SUCCESS);
  const DWORD objects = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
  if (objects == 0 && GetLastError() != ERROR_SUCCESS) return std::nullopt;
  return objects;
}

bool ReportFrame(FirstFrameProbe& probe, const char* phase, int cycle, int slot) {
  const auto result = probe.Wait();
  std::cout << "frame," << phase << ',' << cycle << ',' << slot << ',';
  if (!result) {
    std::cout << "timeout,-1\n";
    return false;
  }
  std::cout << (result->valid ? "ok," : "invalid,") << result->elapsed_us << '\n';
  return result->valid;
}


std::optional<DisplayResolution> ReadSameDisplayMode(
    const std::wstring& device, const std::string& expected_key) {
  std::string key;
  if (!crossdesk::WindowsResolutionDeviceKey(device, key) || key != expected_key)
    return std::nullopt;
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  if (!EnumDisplaySettingsW(device.c_str(), ENUM_CURRENT_SETTINGS, &current) ||
      !crossdesk::WindowsResolutionDeviceKey(device, key) || key != expected_key)
    return std::nullopt;  // Do not trust a read that straddled panel replacement.
  const DisplayResolution mode{static_cast<int>(current.dmPelsWidth),
                               static_cast<int>(current.dmPelsHeight)};
  if (!crossdesk::ValidDisplayResolution(mode)) return std::nullopt;
  return mode;
}

int WatchModeChange(crossdesk::ScreenCapturerGdi& capture, FirstFrameProbe& probe,
                    ResizeFrames& frames, const crossdesk::DisplayInfo& display) {
  const auto inconclusive = [](const char* reason) {
    std::cout << "mode_watch,inconclusive," << reason << '\n';
    return 2;
  };
  std::wstring device;
  std::string key;
  if (!crossdesk::ResolveWindowsResolutionDisplay(display, device, key))
    return inconclusive("initial_identity_unavailable");
  const auto before = ReadSameDisplayMode(device, key);
  if (!before) return inconclusive("initial_native_mode_unavailable");
  if (!(CaptureExtent(*before) == CaptureExtent({display.width, display.height})))
    return inconclusive("initial_mode_and_capture_extent_differ");

  probe.Arm("Display1", display.width, display.height);
  if (capture.Start(false) != 0 || !ReportFrame(probe, "watch", 0, 0))
    return inconclusive("initial_capture_not_ready");

  std::cout << "Watching Display1 at " << before->width << 'x' << before->height
            << "; change only this display's resolution manually within 45 s."
            << std::endl;

  const auto deadline = Clock::now() + 45s;
  std::optional<DisplayResolution> candidate;
  Clock::time_point candidate_since{};
  bool stable = false;
  while (Clock::now() < deadline) {
    const auto mode = ReadSameDisplayMode(device, key);
    if (!mode) return inconclusive("display_identity_or_mode_unavailable");
    const auto now = Clock::now();
    if (*mode == *before) {
      candidate.reset();
    } else if (!candidate || !(*mode == *candidate)) {
      candidate = mode;
      candidate_since = now;
    } else if (now - candidate_since >= 300ms) {
      stable = true;
      break;
    }
    std::this_thread::sleep_for(100ms);
  }
  if (!stable) return inconclusive("no_stable_resize");
  if (CaptureExtent(*candidate) == CaptureExtent(*before))
    return inconclusive("resize_has_same_even_capture_extent");

  const auto start = Clock::now();
  frames.Arm(*before, *candidate, start);
  const auto end = start + 2s;
  while (Clock::now() < end) {
    std::this_thread::sleep_for(100ms);
    const auto mode = ReadSameDisplayMode(device, key);
    if (!mode) return inconclusive("display_identity_or_mode_unavailable");
    if (!(*mode == *candidate)) return inconclusive("mode_changed_again");
  }
  const auto measured = frames.Snapshot();
  const auto [outcome, code] = measured.Outcome();
  std::cout << "mode_watch," << outcome << ',' << before->width << 'x'
            << before->height << ',' << candidate->width << 'x' << candidate->height
            << ',' << measured.old_size << ',' << measured.new_size << ','
            << measured.other << ',' << measured.invalid << '\n';
  return code;
}

}  // namespace

int main(int argc, char** argv) {
  const bool switch_outputs = argc == 3 && std::string_view(argv[2]) == "--switch";
  const bool watch_resize = argc == 3 && std::string_view(argv[2]) == "--watch-mode-change";
  if ((argc != 2 && !switch_outputs && !watch_resize) ||
      std::string_view(argv[1]) != "--run") {
    std::cerr << "Run only on an authorized interactive desktop: "
                 "windows_gdi_capture_lifecycle_probe --run "
                 "[--switch | --watch-mode-change]\n";
    return 2;
  }

  FirstFrameProbe probe;
  ResizeFrames resize_frames;
  crossdesk::ScreenCapturerGdi capture;
  if (capture.Init(kCaptureFps, [&](auto* data, int size, int w, int h,
                                    const auto* stream, const auto* native) {
        probe.Observe(data, size, w, h, stream, native);
        if (watch_resize) resize_frames.Observe(data, size, w, h, stream, native);
      }) != 0) {
    std::cerr << "Cannot initialize GDI desktop capture.\n";
    return 1;
  }
  const auto displays = capture.GetDisplayInfoList();
  if (displays.empty()) return 1;
  if (switch_outputs && displays.size() < 2) {
    std::cerr << "--switch needs two already attached displays.\n";
    return 2;
  }

  if (watch_resize) {
    const int result = WatchModeChange(capture, probe, resize_frames, displays[0]);
    // Stop joins the callback; never leave the observer or capture running.
    if (capture.Stop() != 0) return 1;
    capture.Destroy();
    return result;
  }

  std::optional<DWORD> stopped_baseline;
  bool passed = true;
  const auto arm = [&](int slot) {
    const auto& display = displays[slot];
    probe.Arm(crossdesk::MakeDisplayStreamId(slot), display.width, display.height);
  };
  for (int cycle = 0; cycle < kCycles && passed; ++cycle) {
    if (capture.SwitchTo(0) != 0) return 1;
    arm(0);
    passed = capture.Start(false) == 0 && ReportFrame(probe, "start", cycle, 0);
    if (passed && switch_outputs) {
      passed = capture.Pause(0) == 0;
      if (passed) {
        // Allow work already in flight to drain; Pause itself is asynchronous.
        std::this_thread::sleep_for(200ms);
        passed = capture.SwitchTo(1) == 0;
      }
      if (passed) {
        // A late frame from slot 0 cannot satisfy this observation.
        arm(1);
        passed = capture.Resume(1) == 0 && ReportFrame(probe, "resume", cycle, 1);
      }
    }

    std::this_thread::sleep_for(200ms);
    const auto active = GdiObjects();
    if (capture.Stop() != 0) return 1;  // joins the capture thread
    const auto stopped = GdiObjects();
    if (!active || !stopped) {
      std::cerr << "Could not read process GDI handle counts.\n";
      return 1;
    }
    std::cout << "gdi_objects," << cycle << ',' << *active << ',' << *stopped << '\n';
    if (!stopped_baseline) stopped_baseline = stopped;
    if (*stopped > *stopped_baseline) {
      std::cerr << "Stopped handle count exceeded the first stopped cycle.\n";
      passed = false;
    }
  }
  capture.Destroy();
  return passed ? 0 : 1;
}

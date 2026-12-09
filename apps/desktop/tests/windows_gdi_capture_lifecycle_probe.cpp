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
#include "display_stream_id.h"
#include "screen_capturer_gdi.h"

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr int kCycles = 10;
constexpr int kCaptureFps = 60;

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

    const auto expected_size = int64_t{width_} * height_ * 3 / 2;
    bool valid = !data && native && width == width_ && height == height_ &&
                 width_ > 0 && height_ > 0 && size == expected_size &&
                 native->struct_size >= sizeof(*native) &&
                 native->type == MiniRtcNativeVideoFrameCpuNv12 &&
                 native->width == static_cast<uint32_t>(width_) &&
                 native->height == static_cast<uint32_t>(height_) &&
                 native->owner && native->retain && native->release &&
                 native->copy_to_nv12 && !crossdesk::current_frame_has_cursor;
    if (valid) {
      const auto& planes = native->payload.cpu_nv12;
      valid = planes.y_plane && planes.uv_plane &&
              planes.y_stride >= native->width && planes.uv_stride >= native->width;
    }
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

}  // namespace

int main(int argc, char** argv) {
  const bool switch_outputs = argc == 3 && std::string_view(argv[2]) == "--switch";
  if ((argc != 2 && !switch_outputs) || std::string_view(argv[1]) != "--run") {
    std::cerr << "Run only on an authorized interactive desktop: "
                 "windows_gdi_capture_lifecycle_probe --run [--switch]\n";
    return 2;
  }

  FirstFrameProbe probe;
  crossdesk::ScreenCapturerGdi capture;
  if (capture.Init(kCaptureFps, [&](auto* data, int size, int w, int h,
                                    const auto* stream, const auto* native) {
        probe.Observe(data, size, w, h, stream, native);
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

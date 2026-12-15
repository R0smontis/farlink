// c++ -std=c++17 -pthread -I apps/desktop/src/platform/windows/screen_capturer \
//   apps/desktop/tests/windows_dxgi_capture_gate_test.cpp -o /tmp/dxgi-gate

#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <thread>

#include "dxgi_capture_gate.h"

namespace {

bool FirstFrameOnStartup(bool success) {
  crossdesk::CaptureStartupGate gate;
  if (gate.CanDeliver(false)) return false;
  int selected = -1;
  std::promise<void> arrived;
  auto arrival = arrived.get_future();
  auto frame = std::async(std::launch::async, [&] {
    arrived.set_value();
    return gate.CanDeliver(true) ? selected : -1;
  });
  arrival.wait();
  // The first callback must neither publish nor discard its borrowed frame
  // until the backend's startup result and display mapping are available.
  const bool held = frame.wait_for(std::chrono::milliseconds(10)) ==
                    std::future_status::timeout;
  selected = 3;
  gate.Complete(success);
  return held && frame.get() == (success ? 3 : -1) &&
         gate.CanDeliver(false) == success;
}

bool OnlyFreshTopologyFramesCount() {
  crossdesk::CaptureFrameGeneration frames;
  const auto extended = frames.Begin();
  frames.Publish(extended);
  if (!frames.Ready()) return false;
  const auto virtual_only = frames.Begin();
  frames.Publish(extended);  // Late callback at the very same raster size.
  if (frames.Ready()) return false;
  frames.Publish(virtual_only);
  frames.Publish(extended);
  if (!frames.Ready()) return false;
  const auto physical = frames.Begin();
  frames.Publish(virtual_only);
  if (frames.Ready()) return false;
  frames.Publish(physical);
  return frames.Ready();
}

bool SwitchBeforeNextFrame() {
  crossdesk::DxgiCaptureGate gate;
  int completed = 0;
  auto frame = gate.LockForCapture();
  auto control = [&] {
    auto lock = gate.LockForControl();
    ++completed;
  };
  std::thread select_monitor(control);
  std::thread read_topology(control);
  // Model a hot capture loop with no work between releasing one frame and
  // acquiring the next. Both control calls must finish in that gap.
  while (gate.WaitingControls() != 2) std::this_thread::yield();
  frame.unlock();
  auto next = gate.LockForCapture();
  const bool handed_off = completed == 2;
  next.unlock();
  select_monitor.join();
  read_topology.join();
  return handed_off;
}

}  // namespace

int main() {
  auto result = std::async(std::launch::async, [] {
    return FirstFrameOnStartup(true) && FirstFrameOnStartup(false) &&
           OnlyFreshTopologyFramesCount() && SwitchBeforeNextFrame();
  });
  if (result.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
    std::cerr << "DXGI control/capture handoff deadlocked\n";
    std::quick_exit(EXIT_FAILURE);
  }
  if (!result.get()) {
    std::cerr << "DXGI first-frame delivery or control handoff failed\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}

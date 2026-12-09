/*
Platform-neutral fake-clock checks for the ScreenCaptureKit startup metric.
g++ -std=c++17 -Wall -Wextra -Werror -pedantic \
  -I apps/desktop/src/platform/macos/screen_capturer \
  apps/desktop/tests/mac_capture_startup_timing_test.cpp -o /tmp/sck-starts && /tmp/sck-starts
*/

#include <chrono>
#include <cstdlib>
#include <iostream>

#include "mac_capture_startup_timing.h"

namespace {

using Timing = crossdesk::MacCaptureStartupTiming;
using Sample = crossdesk::MacCaptureStartupSample;
using Result = Sample::Result;

Timing::Time At(int64_t us) {
  return Timing::Time{} + std::chrono::microseconds(us);
}

void Expect(bool condition, const char* message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

}  // namespace

int main() {
  Timing timer;
  Expect(!timer.Complete(1, At(10)), "live config alone is not a start");
  Expect(!timer.FirstFrame(At(15)), "frames without a start are ignored");

  timer.Begin(2, At(100));
  Expect(!timer.Complete(1, At(140)), "old generation cannot confirm start");
  Expect(!timer.Complete(2, At(150)), "success without a frame is not ready");
  Expect(!timer.Complete(2, At(160)), "duplicate confirmation ignored");
  auto sample = timer.FirstFrame(At(170));
  Expect(sample && sample->generation == 2 && sample->result == Result::kReady &&
             sample->completion_us == 50 && sample->first_frame_us == 70 &&
             sample->elapsed_us == 70,
         "confirmation before frame preserves exact latencies");
  Expect(!timer.FirstFrame(At(180)) &&
             !timer.Finish(Result::kStopped, At(200)),
         "ready attempt is emitted only once");

  timer.Begin(301, At(200));
  Expect(!timer.FirstFrame(At(200)), "zero elapsed frame is valid; wait for response");
  Expect(!timer.FirstFrame(At(205)), "only track the first accepted frame");
  Expect(!timer.Complete(302, At(210)), "reconfiguration cannot confirm an earlier start");
  sample = timer.Complete(301, At(240));
  Expect(sample && sample->result == Result::kReady &&
             sample->completion_us == 40 && sample->first_frame_us == 0 &&
             sample->elapsed_us == 40,
         "frame-before-confirmation is not conflated with a missing frame");

  timer.Begin(400, At(1000));
  Expect(!timer.Complete(400, At(1200)), "a silent start remains pending");
  sample = timer.Finish(Result::kRecovery, At(3000));
  Expect(sample && sample->generation == 400 && sample->result == Result::kRecovery &&
             sample->completion_us == 200 && !sample->first_frame_us &&
             sample->elapsed_us == 2000,
         "failed starts retain partial evidence");

  timer.Begin(500, At(4000));
  Expect(!timer.FirstFrame(At(4500)), "cannot be ready before confirmation");
  sample = timer.Finish(Result::kStopped, At(5000));
  Expect(sample && sample->result == Result::kStopped &&
             !sample->completion_us && sample->first_frame_us == 500 &&
             sample->elapsed_us == 1000,
         "stopping cancels the attempt with its observed frame");
  timer.Begin(502, At(6000));
  Expect(!timer.Complete(500, At(6100)), "old callback is invalid after stop");
  sample = timer.Finish(Result::kRecovery, At(6500));
  Expect(sample && sample->generation == 502 && !sample->completion_us &&
             !sample->first_frame_us && sample->elapsed_us == 500,
         "replacement does not inherit prior measurements");
  std::cout << "ScreenCaptureKit startup timing checks passed\n";
}

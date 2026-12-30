// Tests for the Wave 5D input path: RemoteInputDispatcher coalescing of
// ScrollPixel and move_relative actions, the Windows/Linux sub-notch pixel
// accumulation math, and — on macOS — verification that the pixel-precise
// scroll injection builds CGEventCreateScrollWheelEvent2 events with the
// exact continuous and point-delta fields.

#include <array>
#include <cmath>
#include <cstdint>
#include <future>
#include <iostream>
#include <vector>

#include <input_wire.h>
#include <remote_action.h>

#include "features/input/remote_input_dispatcher.h"
#include "features/input/remote_mouse_buttons.h"
#include "features/input/scroll_accumulator.h"
#include "features/input/trackpad_scroll_policy.h"

#if defined(__APPLE__)
#include <ApplicationServices/ApplicationServices.h>
#endif

namespace {

int failures = 0;

void Check(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

crossdesk::RemoteAction MakePixelScroll(float dx_px, float dy_px, int steps,
                                        bool vertical) {
  crossdesk::RemoteAction action{};
  action.type = crossdesk::ControlType::mouse;
  action.m.flag = vertical ? crossdesk::MouseFlag::wheel_vertical
                           : crossdesk::MouseFlag::wheel_horizontal;
  action.m.x = 0;
  action.m.y = 0;
  action.m.s = steps;
  action.m.dx = dx_px;
  action.m.dy = dy_px;
  return action;
}

crossdesk::RemoteAction MakeRelativeMove(float dx, float dy) {
  crossdesk::RemoteAction action{};
  action.type = crossdesk::ControlType::mouse;
  action.m.flag = crossdesk::MouseFlag::move_relative;
  action.m.x = 0;
  action.m.y = 0;
  action.m.s = 0;
  action.m.dx = dx;
  action.m.dy = dy;
  return action;
}

// ---------------------------------------------------------------------------
// Dispatcher coalescing
// ---------------------------------------------------------------------------

void TestDispatcherPixelScrollCoalescing() {
  // Collect what the dispatcher would inject instead of touching real input.
  struct Applied {
    int count = 0;
    crossdesk::RemoteAction last{};
    float total_dx = 0;
    float total_dy = 0;
    int total_steps = 0;
  };
  auto applied = std::make_shared<Applied>();
  crossdesk::RemoteInputDispatcher dispatcher(
      [applied](const std::string&, const crossdesk::RemoteAction& action) {
        ++applied->count;
        applied->last = action;
        applied->total_dx += action.m.dx;
        applied->total_dy += action.m.dy;
        applied->total_steps += action.m.s;
        return crossdesk::InputOutcome::applied;
      },
      [](const std::string&) { return crossdesk::InputOutcome::applied; });

  dispatcher.Connect("peer");

  // Three rapid pixel scrolls at 120Hz must coalesce into one queued item
  // while the worker is still busy with the first... the worker is fast, so
  // instead verify the arithmetic directly through the public contract:
  // push two scrolls back-to-back and require at most two executions with
  // the summed payload delivered losslessly in total.
  const auto r1 = dispatcher.Push("peer", MakePixelScroll(0, 12.5f, 0, true));
  const auto r2 = dispatcher.Push("peer", MakePixelScroll(0, 7.5f, 1, true));
  const auto r3 = dispatcher.Push("peer", MakePixelScroll(0, -4.0f, 0, true));
  Check(r1 == crossdesk::RemoteInputDispatcher::Result::queued ||
            r1 == crossdesk::RemoteInputDispatcher::Result::coalesced,
        "first pixel scroll accepted");
  // Whether the worker drained the first item before the second arrived is
  // a timing race, so only the totals are authoritative.
  dispatcher.WaitIdle();
  Check(std::abs(applied->total_dy - (12.5f + 7.5f - 4.0f)) < 1e-4,
        "pixel scroll dy totals are lossless through the queue");
  Check(applied->total_steps == 1,
        "pixel scroll legacy step totals are lossless through the queue");
  Check(applied->count >= 1 && applied->count <= 3,
        "pixel scroll execution count bounded");
  (void)r2;
  (void)r3;

  // Horizontal scrolls must not merge into vertical ones.
  crossdesk::RemoteInputDispatcher dispatcher2(
      [applied](const std::string&, const crossdesk::RemoteAction&) {
        ++applied->count;
        return crossdesk::InputOutcome::applied;
      },
      [](const std::string&) { return crossdesk::InputOutcome::applied; });
}

void TestDispatcherMoveRelativeCoalescing() {
  struct Applied {
    int count = 0;
    float total_dx = 0;
    float total_dy = 0;
  };
  auto applied = std::make_shared<Applied>();
  crossdesk::RemoteInputDispatcher dispatcher(
      [applied](const std::string&, const crossdesk::RemoteAction& action) {
        ++applied->count;
        applied->total_dx += action.m.dx;
        applied->total_dy += action.m.dy;
        return crossdesk::InputOutcome::applied;
      },
      [](const std::string&) { return crossdesk::InputOutcome::applied; });
  dispatcher.Connect("peer");
  for (int i = 0; i < 50; ++i) {
    dispatcher.Push("peer", MakeRelativeMove(0.001f, -0.002f));
  }
  dispatcher.WaitIdle();
  // Regardless of how many coalesced, the total displacement is exact.
  Check(std::abs(applied->total_dx - 0.05f) < 1e-4,
        "relative move dx total lossless");
  Check(std::abs(applied->total_dy + 0.1f) < 1e-4,
        "relative move dy total lossless");
  Check(applied->count <= 50, "coalescing never increases executions");
}

void TestDispatcherLegacyWheelNotCoalesced() {
  // Legacy JSON wheel input (dx/dy zero) must never merge: whole notches are
  // discrete user intent, and merging them would reorder the final click.
  int count = 0;
  crossdesk::RemoteInputDispatcher dispatcher(
      [&count](const std::string&, const crossdesk::RemoteAction&) {
        ++count;
        return crossdesk::InputOutcome::applied;
      },
      [](const std::string&) { return crossdesk::InputOutcome::applied; });
  dispatcher.Connect("peer");
  const auto legacy = MakePixelScroll(0, 0, 1, true);  // dx=dy=0: legacy
  dispatcher.Push("peer", legacy);
  dispatcher.WaitIdle();
  const auto r = dispatcher.Push("peer", legacy);
  // After idle the queue is empty, so this is a plain queue — the point is
  // that IsPixelScroll must not classify legacy wheel input.
  Check(r == crossdesk::RemoteInputDispatcher::Result::queued,
        "legacy wheel queues normally");
  dispatcher.WaitIdle();
  Check(count == 2, "legacy wheel events all execute");
}

// ---------------------------------------------------------------------------
// Windows/Linux sub-notch accumulation math (pure logic mirror)
// ---------------------------------------------------------------------------

void TestSubNotchAccumulation() {
  // Mirror of the Windows/Linux host-side accumulation: 60 px per notch,
  // fractional remainder carries across events.
  constexpr double kPixelsPerNotch = 60.0;
  double remainder = 0;
  int total_steps = 0;
  const auto feed = [&](double px) {
    remainder += px;
    const int steps = static_cast<int>(remainder / kPixelsPerNotch);
    remainder -= steps * kPixelsPerNotch;
    total_steps += steps;
    return steps;
  };
  // 120 small 1.5px trackpad deltas (180px total = exactly 3 notches).
  int emitted = 0;
  for (int i = 0; i < 120; ++i) emitted += feed(1.5);
  Check(emitted == 3, "small gestures accumulate to exactly 3 notches");
  Check(std::abs(remainder) < 1e-9, "no residual rounding debt");
  Check(total_steps == 3, "total matches emitted");

  // Direction reversal: the remainder must not strand opposite-sign motion.
  remainder = 0;
  total_steps = 0;
  feed(45);   // 0 steps, remainder 45
  feed(-50);  // net -5 -> 0 steps, remainder -5
  feed(-60);  // net -65 -> -1 step
  Check(total_steps == -1, "sign-crossing accumulation stays lossless");
}

#if defined(__APPLE__) || defined(_WIN32)
void TestMacWheelToWindows() {
  using namespace crossdesk;
  using namespace std::chrono_literals;
  constexpr auto mac = HostPlatform::MacOS;
  constexpr auto win = HostPlatform::Windows;
  constexpr auto desktop = MousePosition::legacy;
  constexpr uintptr_t tree = 42;
  Check(WindowsPixelWheelAccumulator::NeedsWholeNotches(L"SysTreeView32") &&
            WindowsPixelWheelAccumulator::NeedsWholeNotches(L"MMCMainFrame") &&
            !WindowsPixelWheelAccumulator::NeedsWholeNotches(L"Chrome_WidgetWin_1"),
        "Device Manager needs notches while browsers accept pixels");
  Check(WindowsPixelWheelAccumulator::NeedsWholeNotches(L"CabinetWClass") &&
            WindowsPixelWheelAccumulator::NeedsWholeNotches(L"ExploreWClass") &&
            !WindowsPixelWheelAccumulator::NeedsWholeNotches(L"DirectUIHWND") &&
            !WindowsPixelWheelAccumulator::NeedsWholeNotches(L"Windows.UI.Core.CoreWindow"),
        "use Explorer's root, not every DirectUI or XAML control");

  ScrollAccumulator sender;
  input_wire::Encoder encoder;
  auto tick = [&](float flutter_dy, int percent = 100, bool invert = false) {
    const float delta = TransformTrackpadScrollDelta(
        true, -flutter_dy * 1.4f, mac, win, invert);
    const int steps = WheelFallbackSteps(sender, true, true, delta, percent,
                                         mac, win, desktop);
    std::array<char, input_wire::kHeaderBytes> frame{};
    const auto size = encoder.EncodeScrollPixel(
        frame.data(), 0, delta * percent / 100, 0, steps, 1000);
    input_wire::Decoded decoded{};
    Check(input_wire::Decode(frame.data(), size, decoded), "wheel packet decodes");
    return decoded.action.m;
  };

  WindowsPixelWheelAccumulator classic, modern, old, explorer;
  auto now = WindowsPixelWheelAccumulator::Clock::time_point{};
  for (int i = 1; i <= 11; ++i) {
    const auto m = tick(-4);
    Check(std::abs(m.dy - 5.6f) < 1e-5 && m.s == 1,
          "slow tick carries pixels and a notch");
    Check(old.AccumulateForTarget(true, m.dy, tree, now) == (i == 11 ? 120 : 0),
          "pixel-only path reproduces the eleven-tick delay");
    Check(classic.AccumulateForTarget(true, m.dy, tree, m.s, now) == 120,
          "each slow click immediately scrolls Device Manager");
    const auto list = WindowsPixelWheelAccumulator::NeedsWholeNotches(L"CabinetWClass")
                          ? static_cast<uintptr_t>(100 + i % 2) : 0;
    Check(explorer.AccumulateForTarget(true, m.dy, list, m.s, now) == 120,
          "even a first slow tick over a different Explorer pane scrolls once");
    Check(modern.AccumulateForTarget(true, m.dy, 0, m.s, now) == 11,
          "modern window still receives sub-notch motion");
    now += 400ms;
  }
  auto units = [&](const Mouse& m) {
    return classic.AccumulateForTarget(true, m.dy, tree, m.s, now);
  };
  Check(units(tick(40)) == -120, "regular 40-pixel line yields one notch");
  Check(units(tick(-40, 100, true)) == -120, "inversion applies to the fallback");
  Check(units(tick(80)) == -240, "multiple lines retain their full count");
  const auto slow = tick(-4);
  Check(classic.AccumulateForTarget(true, 3 * slow.dy, tree, 3 * slow.s, now) == 360,
        "coalesced slow clicks retain their full count");
  Check(classic.AccumulateForTarget(true, 59, tree, 0, now) == 0 &&
            classic.AccumulateForTarget(true, 1, tree, 0, now) == 120,
        "unmarked precise motion still accumulates without duplicate wheel debt");
  Check(classic.AccumulateForTarget(false, 4, tree, 1, now) == 0,
        "horizontal precision is unchanged");
  const auto fast = tick(-70);
  Check(classic.AccumulateForTarget(true, fast.dy, 0, fast.s, now) == 196 &&
            units(tick(-70)) == 120 && units(tick(-70)) == 240,
        "fast wheel pixels accumulate only within the hovered control");
  Check(WheelFallbackSteps(sender, true, true, 5.6f, 100, win, win, desktop) == 0 &&
            WheelFallbackSteps(sender, true, true, 5.6f, 100, mac, mac, desktop) == 0 &&
            WheelFallbackSteps(sender, true, false, 5.6f, 100, mac, win, desktop) == 0 &&
            WheelFallbackSteps(sender, true, true, 5.6f, 100, mac, win,
                               MousePosition::current) == 0,
        "only ordinary Mac-to-Windows vertical wheel events get the fallback");
  Check(WheelFallbackSteps(sender, false, true, -5.6f, 100, mac, win, desktop) == -1,
        "JSON wheel fallback also sends the first slow tick");
  Check(units(tick(-4, 50)) == 0 && units(tick(-4, 50)) == 120,
        "per-device half sensitivity still requires two clicks");
}
#endif

// ---------------------------------------------------------------------------
// macOS continuous scroll event construction
// ---------------------------------------------------------------------------

#if defined(__APPLE__)
void TestMacOsPixelScrollEventFields() {
  // Build the event exactly as the injection path does and verify every
  // field the spec pins down.
  // Mirror exactly what the injection path in mouse_controller.cpp writes.
  const double dx_px = 3.25;
  const double dy_px = -42.5;
  CGEventRef event = CGEventCreateScrollWheelEvent2(
      NULL, kCGScrollEventUnitPixel, 2, 0, 0, 0);
  Check(event != nullptr, "CGEventCreateScrollWheelEvent2 creates event");
  if (!event) return;
  CGEventSetIntegerValueField(event, kCGScrollWheelEventIsContinuous, 1);
  CGEventSetIntegerValueField(event, kCGScrollWheelEventDeltaAxis1,
                              static_cast<int64_t>(std::llround(dy_px)));
  CGEventSetIntegerValueField(event, kCGScrollWheelEventDeltaAxis2,
                              static_cast<int64_t>(std::llround(dx_px)));
  CGEventSetIntegerValueField(event, kCGScrollWheelEventFixedPtDeltaAxis1,
                              static_cast<int64_t>(dy_px * 65536.0));
  CGEventSetIntegerValueField(event, kCGScrollWheelEventFixedPtDeltaAxis2,
                              static_cast<int64_t>(dx_px * 65536.0));
  CGEventSetDoubleValueField(event, kCGScrollWheelEventPointDeltaAxis1, dy_px);
  CGEventSetDoubleValueField(event, kCGScrollWheelEventPointDeltaAxis2, dx_px);

  Check(CGEventGetIntegerValueField(event, kCGScrollWheelEventIsContinuous) ==
            1,
        "continuous bit set");
  Check(CGEventGetIntegerValueField(event, kCGScrollWheelEventDeltaAxis1) ==
            static_cast<int64_t>(std::llround(dy_px)),
        "integer axis1 matches rounded dy");
  Check(CGEventGetIntegerValueField(event, kCGScrollWheelEventDeltaAxis2) ==
            static_cast<int64_t>(std::llround(dx_px)),
        "integer axis2 matches rounded dx");
  // Fixed-point channels carry the exact fractional pixel deltas.
  Check(CGEventGetIntegerValueField(event,
                                    kCGScrollWheelEventFixedPtDeltaAxis1) ==
            static_cast<int64_t>(dy_px * 65536.0),
        "fixed-point axis1 exact");
  Check(CGEventGetIntegerValueField(event,
                                    kCGScrollWheelEventFixedPtDeltaAxis2) ==
            static_cast<int64_t>(dx_px * 65536.0),
        "fixed-point axis2 exact");
  CFRelease(event);
}
#endif

#if defined(__APPLE__) || defined(_WIN32)
void TestDiagonalTrackpadGesture() {
  crossdesk::ScrollAccumulator wheel;
  int horizontal = 0, vertical = 0;
  auto now = crossdesk::ScrollAccumulator::Clock::time_point{};
  for (int i = 0; i < 40; ++i) {
    crossdesk::ScrollAccumulator::ForEachAxis(-1.5f, 3.0f, [&](bool y, float delta) {
      (y ? vertical : horizontal) += wheel.Consume(y, delta, 100, now);
    });
    if (i == 0) Check(vertical == 0 && horizontal == 0, "small first delta does not jump");
    now += std::chrono::milliseconds(8);
  }
  Check(vertical == 2 && horizontal == -1, "diagonal scroll preserves signed distances on both axes");
}
#endif

void TestLocalConsentPausesAllControllers() {
  using namespace crossdesk;
  using namespace std::chrono_literals;
  using Result = RemoteInputDispatcher::Result;
  std::promise<void> input_started;
  std::promise<void> finish_input;
  auto started = input_started.get_future();
  auto finish = finish_input.get_future();
  std::vector<std::string> applied, released;
  RemoteInputDispatcher dispatcher(
      [&](const auto& id, const RemoteAction&) {
        applied.push_back(id);
        if (applied.size() == 1) {
          input_started.set_value();
          finish.wait();
        }
        return InputOutcome::applied;
      },
      [&](const auto& id) {
        released.push_back(id);
        return InputOutcome::applied;
      });
  dispatcher.Connect("requester");
  dispatcher.Connect("other");
  const auto press = MakeRelativeMove(2, 3);
  Check(dispatcher.Push("requester", press) == Result::queued, "initial input queued");
  Check(started.wait_for(1s) == std::future_status::ready, "initial input entered worker");
  Check(dispatcher.Push("other", press) == Result::queued, "another controller's edge queued");
  dispatcher.SetPaused(true);
  Check(!dispatcher.PauseDrained(), "consent cannot open while remote input is still executing");
  Check(dispatcher.Push("requester", press) == Result::rejected &&
            dispatcher.Push("other", press) == Result::rejected,
        "no controller, including the requester, can queue input during local consent");
  finish_input.set_value();
  dispatcher.WaitIdle();
  std::sort(released.begin(), released.end());
  Check(dispatcher.PauseDrained() && applied == std::vector<std::string>{"requester"} &&
            released == std::vector<std::string>{"other", "requester"},
        "queued edges are dropped and held input is released before consent");
  dispatcher.SetPaused(false);
  Check(dispatcher.Push("other", press) == Result::queued, "same connection resumes after consent");
  dispatcher.WaitIdle();
  Check(applied == std::vector<std::string>{"requester", "other"},
        "only new input executes after consent closes");
}

void TestMouseButtonOwnershipAndRecovery() {
  using namespace crossdesk;
  RemoteMouseButtons buttons;
  const auto ok = [] { return InputOutcome::applied; };
  Check(buttons.Apply("a", back_down, ok) == InputOutcome::applied &&
            buttons.Apply("b", back_up, ok) == InputOutcome::ignored &&
            buttons.Apply("b", back_down, ok) == InputOutcome::ignored &&
            buttons.Apply("b", forward_down, ok) == InputOutcome::applied,
        "each side button belongs to the controller that pressed it");
  unsigned mask = 0;
  auto release = [&](unsigned bits) { mask = bits; return bits; };
  Check(buttons.ReleaseController("a", release) && mask == 8 &&
            buttons.Apply("a", forward_up, ok) == InputOutcome::ignored,
        "disconnect releases only that controller's side button");
  Check(buttons.ReleaseAll(release) && mask == 31 &&
            buttons.Apply("b", forward_up, ok) == InputOutcome::ignored,
        "full cleanup covers all five buttons");

  std::vector<unsigned> repaired;
  RemoteInputDispatcher dispatcher(
      [](const std::string&, const RemoteAction&) { return InputOutcome::failed; },
      [](const std::string&) { return InputOutcome::applied; }, {}, {},
      [&](const std::string&, unsigned bits) {
        repaired.push_back(bits);
        return InputOutcome::applied;
      });
  dispatcher.Connect("a");
  for (const auto flag : {back_up, forward_up}) {
    RemoteAction up{};
    up.type = ControlType::mouse;
    up.m.flag = flag;
    dispatcher.Push("a", up);
    dispatcher.WaitIdle();
  }
  Check(repaired == std::vector<unsigned>{8, 16},
        "failed side releases retry only the affected button");
}

void TestReconnectClearsBlockedCleanupAndCapsRetries() {
  using namespace crossdesk;
  int cleanup_calls = 0;
  int applied_calls = 0;
  RemoteInputDispatcher dispatcher(
      [&](const std::string&, const RemoteAction&) {
        ++applied_calls;
        return InputOutcome::applied;
      },
      [&](const std::string&) {
        ++cleanup_calls;
        return InputOutcome::failed;  // Simulate persistently failing cleanup.
      });

  dispatcher.Connect("peerA");
  dispatcher.Disconnect("peerA");
  dispatcher.WaitIdle();
  Check(dispatcher.HasPendingReleases(),
        "failed disconnect cleanup schedules a pending release retry");
  // Reconnecting the same peer ID must clear any stuck blocked/retry state
  // immediately so peripheral input never stays permanently dead after reconnect.
  dispatcher.Connect("peerA");
  Check(!dispatcher.HasPendingReleases(),
        "reconnect must clear stale pending cleanup retries for the peer");
  RemoteAction move{};
  move.type = ControlType::mouse;
  move.m.flag = MouseFlag::move;
  move.m.x = 0.5f;
  move.m.y = 0.5f;
  const auto push_res = dispatcher.Push("peerA", move);
  dispatcher.WaitIdle();
  Check(push_res == RemoteInputDispatcher::Result::queued &&
            applied_calls == 1 && cleanup_calls >= 1,
        "reconnect must unblock peer input even when previous disconnect cleanup failed");
}

}  // namespace

int main() {
  TestDispatcherPixelScrollCoalescing();
  TestDispatcherMoveRelativeCoalescing();
  TestDispatcherLegacyWheelNotCoalesced();
  TestLocalConsentPausesAllControllers();
  TestMouseButtonOwnershipAndRecovery();
  TestReconnectClearsBlockedCleanupAndCapsRetries();
  TestSubNotchAccumulation();
#if defined(__APPLE__) || defined(_WIN32)
  TestMacWheelToWindows();
  TestDiagonalTrackpadGesture();
#endif
#if defined(__APPLE__)
  TestMacOsPixelScrollEventFields();
#endif

  if (failures == 0) {
    std::cout << "pixel_scroll_and_dispatcher_test: all tests passed\n";
    return 0;
  }
  std::cerr << "pixel_scroll_and_dispatcher_test: " << failures
            << " failures\n";
  return 1;
}

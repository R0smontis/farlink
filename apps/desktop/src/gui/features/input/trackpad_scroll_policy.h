/*
 * Copyright (c) 2026 Farlink Contributors.
 */

#ifndef CROSSDESK_GUI_FEATURES_INPUT_TRACKPAD_SCROLL_POLICY_H_
#define CROSSDESK_GUI_FEATURES_INPUT_TRACKPAD_SCROLL_POLICY_H_

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <remote_action.h>

#include "scroll_accumulator.h"

namespace crossdesk {

// Applies cross-platform axis conventions and per-device scroll inversion to a
// logical scroll delta before sensitivity scaling / encoding.
//
// Win32 MOUSEEVENTF_HWHEEL defines positive deltas as scrolling the viewport
// RIGHT (moving content LEFT), opposite to macOS NSScrollWheel deltaX where
// positive moves content RIGHT (scrolling viewport LEFT).
inline float TransformTrackpadScrollDelta(bool vertical, float delta,
                                          HostPlatform local_platform,
                                          HostPlatform remote_platform,
                                          bool invert_scroll) {
  if (!std::isfinite(delta) || delta == 0.0f) return 0.0f;
  float out = delta;
  if (!vertical && local_platform == HostPlatform::MacOS &&
      remote_platform == HostPlatform::Windows) {
    out = -out;
  }
  if (invert_scroll) {
    out = -out;
  }
  return out;
}

// On macOS, Flutter routes phased trackpad gestures through trackpad_gesture.
// The desktop mouse wheel comes through SendRemoteInput instead. A line is
// 40 logical pixels times the view's 1.4 gain, and slow ticks can be smaller.
// Correct only the whole-notch fallback. Keep the original pixel stream for
// modern applications, including high-resolution wheels.
inline int WheelFallbackSteps(ScrollAccumulator& scroll, bool binary,
                             bool vertical, float delta, int percent,
                             HostPlatform local, HostPlatform remote,
                             MousePosition position) {
  if (!std::isfinite(delta) || delta == 0) return 0;
  if (vertical && local == HostPlatform::MacOS &&
      remote == HostPlatform::Windows && position != MousePosition::current) {
    constexpr float kMacLine = 40.0f * 1.4f;
    const float lines = std::max(1.0f, std::floor(std::abs(delta) / kMacLine));
    const float minimum = lines * ScrollAccumulator::kPixelsPerNotch;
    // Only the receiver knows when the hovered control changes. Leave any
    // extra pixels there, except for JSON peers that only receive steps.
    const float magnitude = binary ? minimum : std::max(std::abs(delta), minimum);
    return scroll.Consume(vertical, std::copysign(magnitude, delta), percent);
  }
  if (!binary) return scroll.Consume(vertical, delta, percent);
  const double steps = static_cast<double>(delta) * percent / 100.0 /
                       ScrollAccumulator::kPixelsPerNotch;
  return static_cast<int>(std::clamp(steps, -32767.0, 32767.0));
}

// Host-side Windows WHEEL_DELTA sub-notch accumulator with stale-debt protection.
// Resets accumulated fractional remainder on direction reversal or after an
// idle pause (250 ms for precise input, 2 s for slow whole-notch scrolling).
class WindowsPixelWheelAccumulator {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr double kWheelUnitsPerPixel = 120.0 / 60.0;
  static constexpr auto kIdleResetThreshold = std::chrono::milliseconds(250);

  void Reset() {
    remainder_x_ = 0.0;
    remainder_y_ = 0.0;
    has_last_x_ = false;
    has_last_y_ = false;
    target_ = 0;
  }

  int Accumulate(bool vertical, double px,
                 Clock::time_point now = Clock::now()) {
    if (!std::isfinite(px) || px == 0.0) return 0;
    double& remainder = vertical ? remainder_y_ : remainder_x_;
    bool& has_last = vertical ? has_last_y_ : has_last_x_;
    Clock::time_point& last_at = vertical ? last_y_at_ : last_x_at_;

    const double delta_units = std::clamp(px * kWheelUnitsPerPixel, -32760.0, 32760.0);
    const auto idle = target_ ? std::chrono::milliseconds(2000) : kIdleResetThreshold;
    if (has_last && (now - last_at > idle ||
                     remainder * delta_units < 0.0)) {
      remainder = 0.0;
    }
    has_last = true;
    last_at = now;

    remainder += delta_units;
    const int units = target_ ? static_cast<int>(remainder / 120) * 120
                              : static_cast<int>(remainder);
    remainder -= units;
    return units;
  }

  // Classic controls often divide each individual message by WHEEL_DELTA.
  // Never carry their partial notches to a different control or a modern app.
  int AccumulateForTarget(bool vertical, double px, uintptr_t notch_target,
                          Clock::time_point now = Clock::now()) {
    return AccumulateForTarget(vertical, px, notch_target, 0, now);
  }

  int AccumulateForTarget(bool vertical, double px, uintptr_t notch_target,
                          int steps, Clock::time_point now = Clock::now()) {
    if (target_ != notch_target) {
      Reset();
      target_ = notch_target;
    }
    // A whole-notch control can use the sender's signed step count when
    // pixels alone undershoot. Never count the same tick again as pixel debt.
    // Older senders truncate px / 60, so their fractional carry is unchanged.
    const double step_px =
        static_cast<double>(steps) * ScrollAccumulator::kPixelsPerNotch;
    if (target_ && vertical && px * step_px > 0 &&
        std::abs(step_px) > std::abs(px)) {
      remainder_y_ = 0;
      px = step_px;
    }
    return Accumulate(vertical, px, now);
  }

  static bool NeedsWholeNotches(std::wstring_view name) {
    return name == L"SysTreeView32" || name == L"SysListView32" ||
           name == L"ListBox" || name == L"ComboLBox" || name == L"MMCMainFrame" ||
           name == L"CabinetWClass" || name == L"ExploreWClass";
  }

 private:
  uintptr_t target_ = 0;
  double remainder_x_ = 0.0;
  double remainder_y_ = 0.0;
  bool has_last_x_ = false;
  bool has_last_y_ = false;
  Clock::time_point last_x_at_{};
  Clock::time_point last_y_at_{};
};

// Accumulates macOS trackpad NSEvent.magnification deltas into discrete zoom
// wheel steps for remote Ctrl+Wheel (Windows) or Cmd+Plus/Minus (macOS) hosts.
// Guarantees clean modifier press/release pairing on end, cancel, or focus loss.
class TrackpadPinchZoomState {
 public:
  static constexpr double kMagnificationPerStep = 0.08;

  struct Output {
    bool press_modifier = false;
    int zoom_steps = 0;  // positive = zoom in, negative = zoom out
    bool release_modifier = false;
  };

  Output Begin() {
    Output out{};
    accumulator_ = 0.0;
    if (!active_) {
      active_ = true;
      out.press_modifier = true;
    }
    return out;
  }

  Output Update(double magnification_delta) {
    Output out{};
    if (!std::isfinite(magnification_delta)) return out;
    if (!active_) {
      active_ = true;
      out.press_modifier = true;
    }
    accumulator_ += magnification_delta;
    const int steps = static_cast<int>(accumulator_ / kMagnificationPerStep);
    if (steps != 0) {
      accumulator_ -= static_cast<double>(steps) * kMagnificationPerStep;
      out.zoom_steps = steps;
    }
    return out;
  }

  Output End() {
    Output out{};
    accumulator_ = 0.0;
    if (active_) {
      active_ = false;
      out.release_modifier = true;
    }
    return out;
  }

  bool Active() const { return active_; }

 private:
  bool active_ = false;
  double accumulator_ = 0.0;
};

}  // namespace crossdesk

#endif  // CROSSDESK_GUI_FEATURES_INPUT_TRACKPAD_SCROLL_POLICY_H_

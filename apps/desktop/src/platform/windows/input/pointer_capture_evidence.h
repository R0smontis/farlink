#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>

namespace crossdesk {

// A game may warp the pointer back before the GUI samples it. Keep the last
// successfully injected destination as independent evidence of that motion.
struct AbsolutePointerMove {
  uint64_t sequence = 0;
  uint64_t time_ms = 0;
  int x = 0, y = 0;
};

class PointerDestinations {
 public:
  void Sent(uint64_t now, int x, int y) {
    std::lock_guard lock(mutex_);
    if (last_.sequence && last_.x == x && last_.y == y) return;
    last_ = {last_.sequence + 1, now, x, y};
  }
  AbsolutePointerMove Latest() {
    std::lock_guard lock(mutex_);
    return last_;
  }
 private:
  std::mutex mutex_;
  AbsolutePointerMove last_;
};

inline PointerDestinations& RemotePointerDestinations() {
  static PointerDestinations moves;
  return moves;
}

class PointerCaptureEvidence {
 public:
  // Only sample a hidden pointer over the foreground client area. A shown
  // cursor (including Alt menus), focus change or touch suppression resets it.
  bool Observe(uintptr_t window, bool clipped, int x, int y, int cx, int cy,
               uint64_t now, const AbsolutePointerMove& move) {
    if (!window || window != window_) {
      *this = {};
      window_ = window;
      consumed_ = move.sequence;
      if (!window) return false;
    }
    if (clipped || captured_) return captured_ = true;
    const auto distance = [cx, cy](int px, int py) {
      return (std::max)(std::abs(px - cx), std::abs(py - cy));
    };
    const bool centered = distance(x, y) <= 12;
    const bool moved = move.sequence != consumed_ && now >= move.time_ms && now - move.time_ms < 150;
    consumed_ = move.sequence;
    // Some engines restore the last menu position, not the client center.
    // Require distinct, recent injections that should have displaced the
    // pointer but repeatedly return to the same point. Never infer a warp
    // just from an idle cursor, local clipping or a single delayed event.
    if (moved) {
      const auto within_tolerance = [](int a, int b) { return std::abs(a - b) <= 3; };
      const bool displaced = std::abs(move.x - x) >= 24 || std::abs(move.y - y) >= 24;
      if (displaced && (!within_tolerance(move.x, target_x_) || !within_tolerance(move.y, target_y_) || !pinned_)) {
        const bool same_anchor = pinned_ && now - pin_time_ <= 250 &&
            within_tolerance(x, pin_x_) && within_tolerance(y, pin_y_);
        pinned_ = same_anchor ? pinned_ + 1 : 1;
        pin_x_ = x;
        pin_y_ = y;
        target_x_ = move.x;
        target_y_ = move.y;
        pin_time_ = now;
        if (pinned_ >= 3) return captured_ = true;
      } else if (!displaced) {
        pinned_ = 0;
      }
    }
    if (centered && (away_ || (moved && distance(move.x, move.y) >= 24))) {
      if (returns_ && now - last_return_ <= 500) return captured_ = true;
      last_return_ = now;
      returns_ = true;
    }
    away_ = distance(x, y) >= 24;
    // Raw-input games need not clip or recenter. Require sustained motion
    // through hiding, not an idle timer or one delayed player wake-up.
    if (moved) {
      if (!last_move_ || now - last_move_ > 180) first_move_ = now;
      last_move_ = now;
      if (now - first_move_ >= 750) captured_ = true;
    }
    return captured_;
  }
 private:
  uintptr_t window_ = 0;
  uint64_t consumed_ = 0, first_move_ = 0, last_move_ = 0, last_return_ = 0;
  int pinned_ = 0, pin_x_ = 0, pin_y_ = 0, target_x_ = 0, target_y_ = 0;
  uint64_t pin_time_ = 0;
  bool captured_ = false, away_ = false, returns_ = false;
};

}  // namespace crossdesk

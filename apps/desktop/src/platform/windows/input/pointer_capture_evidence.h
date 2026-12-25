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
  uintptr_t recentered_window = 0;
  uint64_t recentered_ms = 0;

  bool AtWarp(uintptr_t window, uint64_t now) const {
    return window && recentered_window == window && now >= recentered_ms &&
           now - recentered_ms < 200;
  }
};

class PointerDestinations {
 public:
  void Sent(uint64_t now, int x, int y) {
    std::lock_guard lock(mutex_);
    if (last_.sequence && last_.x == x && last_.y == y) {
      last_.time_ms = now;
      return;
    }
    last_ = {last_.sequence + 1, now, x, y};
  }
  // The game can snap back between two 60 ms cursor samples. Observe that
  // here, before another absolute destination overwrites the evidence.
  // During the short round trip to pointer lock, never replay a distant
  // menu coordinate as a camera displacement.
  bool Recentered(uintptr_t window, int x, int y, int cx, int cy, uint64_t now,
                  bool owns_capture = false) {
    std::lock_guard lock(mutex_);
    if (last_.AtWarp(window, now)) return true;
    // Protect a single transition only. An absolute-only controller must be
    // able to resume after the grace period even if the game keeps capture.
    if (window && window == last_.recentered_window) return false;
    if (!window || std::abs(x - cx) > 2 || std::abs(y - cy) > 2)
      return false;
    const bool displaced = last_.sequence && now >= last_.time_ms &&
        now - last_.time_ms < 150 &&
        (std::abs(last_.x - cx) >= 24 || std::abs(last_.y - cy) >= 24);
    if (!displaced && !owns_capture)
      return false;
    last_.recentered_window = window;
    last_.recentered_ms = now;
    return true;
  }
  void ClearWarp() {
    std::lock_guard lock(mutex_);
    last_.recentered_window = 0;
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
  void Shown(uintptr_t window, int x, int y, uint64_t now) {
    *this = {};
    shown_window_ = window;
    shown_ms_ = now;
    shown_x_ = x;
    shown_y_ = y;
  }

  // Only sample a hidden pointer over the foreground client area. A shown
  // cursor (including Alt menus), focus change or touch suppression resets it.
  bool Observe(uintptr_t window, bool clipped, int x, int y, int cx, int cy,
               uint64_t now, const AbsolutePointerMove& move,
               bool owns_capture = false) {
    const bool visible_to_center = window && window == shown_window_ &&
        now >= shown_ms_ && now - shown_ms_ < 180 &&
        (std::abs(shown_x_ - cx) >= 24 || std::abs(shown_y_ - cy) >= 24);
    if (!window || window != window_ || cx != cx_ || cy != cy_) {
      *this = {};
      window_ = window;
      cx_ = cx;
      cy_ = cy;
      consumed_ = move.sequence;
      if (!window) return false;
    }
    const auto distance = [cx, cy](int px, int py) {
      return (std::max)(std::abs(px - cx), std::abs(py - cy));
    };
    const bool centered = distance(x, y) <= 12;
    if (clipped || move.AtWarp(window, now) || (owns_capture && centered)) {
      free_samples_ = 0;
      return captured_ = true;
    }
    if (captured_) {
      // A software menu may keep the very same window and hidden cursor
      // as mouse-look. Require sustained, distinct off-center positions.
      // A stationary off-center warp target or a brief excursion in WW
      // must retain capture, even while no new absolute inputs arrive.
      if (owns_capture || distance(x, y) < 24) {
        free_samples_ = 0;
      } else if (!free_samples_ || now - last_free_ms_ > 250) {
        free_samples_ = 1;
        free_since_ = last_free_ms_ = now;
        free_x_ = x;
        free_y_ = y;
      } else if (std::abs(x - free_x_) > 3 || std::abs(y - free_y_) > 3) {
        free_x_ = x;
        free_y_ = y;
        last_free_ms_ = now;
        // At 60 ms polling a series of missed recenters can last over a
        // second. Require motion across the interval, never just elapsed time.
        if (++free_samples_ >= 8 && now - free_since_ >= 1200) {
          *this = {};
          return false;
        }
      }
      return true;
    }
    // Focus handoff can hide the only recenter from the sampler. Several
    // changes inside the central 2x2 pixels are still visible in those
    // games. A stationary hidden pointer is never sufficient.
    const bool recent = move.sequence && now >= move.time_ms && now - move.time_ms < 150;
    const bool requested_center = recent && distance(move.x, move.y) <= 2;
    if (!requested_center && (x == cx || x == cx - 1) && (y == cy || y == cy - 1)) {
      if (!central_ || now - central_ms_ > 250) {
        central_changes_ = 0;
      } else if (x != central_x_ || y != central_y_) {
        if (++central_changes_ >= 2) return captured_ = true;
      }
      central_ = true;
      central_ms_ = now;
      central_x_ = x;
      central_y_ = y;
    } else {
      central_ = false;
    }
    // Fullscreen games often alternate between (0,0) and (-1,-1) around
    // the center. A single snap from a visible menu can be the only warp.
    if (distance(x, y) <= 2 && (visible_to_center || away_) &&
        (!recent || distance(move.x, move.y) >= 24))
      return captured_ = true;
    const bool moved = move.sequence != consumed_ && recent;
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
    if (centered && !requested_center && (away_ || (moved && distance(move.x, move.y) >= 24))) {
      if (returns_ && now - last_return_ <= 500) return captured_ = true;
      last_return_ = now;
      returns_ = true;
    }
    away_ = distance(x, y) >= 24;
    // A game-drawn menu can hide its cursor and still follow every absolute
    // destination indefinitely. Time spent moving alone cannot prove a lock.
    return captured_;
  }
 private:
  uintptr_t window_ = 0;
  uintptr_t shown_window_ = 0;
  int shown_x_ = 0, shown_y_ = 0, cx_ = 0, cy_ = 0;
  uint64_t consumed_ = 0, shown_ms_ = 0, last_return_ = 0;
  int pinned_ = 0, pin_x_ = 0, pin_y_ = 0, target_x_ = 0, target_y_ = 0;
  uint64_t pin_time_ = 0;
  uint64_t central_ms_ = 0;
  int central_x_ = 0, central_y_ = 0, central_changes_ = 0;
  int free_x_ = 0, free_y_ = 0, free_samples_ = 0;
  uint64_t free_since_ = 0, last_free_ms_ = 0;
  bool central_ = false;
  bool captured_ = false, away_ = false, returns_ = false;
};

}  // namespace crossdesk

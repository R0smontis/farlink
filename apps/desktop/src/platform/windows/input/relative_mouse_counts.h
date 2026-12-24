#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace crossdesk {

// Relative input is a displacement, independent of the last absolute cursor
// position. Carry sub-pixel motion on both user and service paths, so small
// movements don't disappear when targeting a different desktop.
class RelativeMouseCounts {
 public:
  using Clock = std::chrono::steady_clock;

  std::pair<int, int> Consume(double dx, double dy, int width, int height,
                              Clock::time_point now = Clock::now()) {
    if (width_ != width || height_ != height ||
        now - last_ >= std::chrono::milliseconds(500)) {
      x_ = y_ = 0;
      width_ = width;
      height_ = height;
    }
    last_ = now;
    return {Round(x_, dx * width), Round(y_, dy * height)};
  }

 private:
  static int Round(double& carry, double delta) {
    if (delta == 0) return 0;
    carry = std::clamp(carry + delta, -32767.0, 32767.0);
    const int counts = static_cast<int>(std::lround(carry));
    carry -= counts;
    return counts;
  }

  double x_ = 0, y_ = 0;
  int width_ = 0, height_ = 0;
  Clock::time_point last_{};
};

}  // namespace crossdesk

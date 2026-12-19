#pragma once

#include <chrono>
#include <optional>
#include <utility>

namespace farlink::windows_runner {

// Flutter coalesces texture notifications before vsync. Absorb one short
// burst without turning a slower or occluded view into a FIFO. The caller
// serializes publication and acquisition and re-arms any remaining frame.
template <class Surface>
class RasterMailbox {
 public:
  using Clock = std::chrono::steady_clock;

  void Publish(Surface surface, Clock::time_point now) {
    if (older_) {
      older_.reset();
      phase_ = Phase::overrun;
    }
    if (latest_ && phase_ != Phase::overrun && now - latest_at_ < kMaxAge &&
        surface.CanQueueWith(*latest_)) {
      older_ = std::move(latest_);
      older_at_ = latest_at_;
    }
    latest_ = std::move(surface);
    latest_at_ = now;
  }

  std::optional<Surface> Take(Clock::time_point now) {
    if (older_ && now - older_at_ <= kMaxAge) {
      phase_ = Phase::draining;
      return std::exchange(older_, std::nullopt);
    }
    // After a collision, stay one vsync ahead while frames keep arriving.
    // An empty callback terminates the chain; it never counts as a new frame.
    if (!latest_ || older_ || phase_ == Phase::overrun || now - latest_at_ > kMaxAge) {
      phase_ = Phase::idle;
    }
    older_.reset();
    return std::exchange(latest_, std::nullopt);
  }

  bool NeedsNextPass() const { return phase_ == Phase::draining; }

 private:
  // Enough for one 120/144 Hz interval plus scheduling jitter. Never
  // discard the final frame of a stream, even after a long pause.
  static constexpr auto kMaxAge = std::chrono::milliseconds(10);
  std::optional<Surface> older_, latest_;
  Clock::time_point older_at_{}, latest_at_{};
  enum class Phase { idle, draining, overrun };
  Phase phase_ = Phase::idle;
};

}  // namespace farlink::windows_runner

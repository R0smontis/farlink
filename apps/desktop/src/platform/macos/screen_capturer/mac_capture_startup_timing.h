#ifndef CROSSDESK_MAC_CAPTURE_STARTUP_TIMING_H_
#define CROSSDESK_MAC_CAPTURE_STARTUP_TIMING_H_

#include <chrono>
#include <cstdint>
#include <optional>

namespace crossdesk {

// One terminal record per issued native stream start. The completion queue
// and sample queue are independent; the first frame can legitimately arrive
// before the success callback has been handled.
struct MacCaptureStartupSample {
  enum class Result { kReady, kRecovery, kStopped };

  uint64_t generation;
  Result result;
  std::optional<int64_t> completion_us;
  std::optional<int64_t> first_frame_us;
  int64_t elapsed_us;
};

// Serialized by the capturer's state lock. Callers first check SCStream source
// identity. A live filter/configuration update must not start a new sample.
class MacCaptureStartupTiming {
 public:
  using Clock = std::chrono::steady_clock;
  using Time = Clock::time_point;
  using Sample = MacCaptureStartupSample;

  bool Pending() const { return attempt_.has_value(); }

  void Begin(uint64_t generation, Time now) {
    attempt_ = Attempt{generation, now, std::nullopt, std::nullopt};
  }

  std::optional<Sample> Complete(uint64_t generation, Time now) {
    if (!attempt_ || attempt_->generation != generation ||
        attempt_->completion_us) {
      return std::nullopt;
    }
    attempt_->completion_us = Elapsed(now);
    return Ready(now);
  }

  std::optional<Sample> FirstFrame(Time now) {
    if (!attempt_ || attempt_->first_frame_us) return std::nullopt;
    attempt_->first_frame_us = Elapsed(now);
    return Ready(now);
  }

  std::optional<Sample> Finish(Sample::Result result, Time now) {
    if (!attempt_) return std::nullopt;
    Sample sample{attempt_->generation, result, attempt_->completion_us,
                  attempt_->first_frame_us, Elapsed(now)};
    attempt_.reset();
    return sample;
  }

 private:
  struct Attempt {
    uint64_t generation;
    Time started;
    std::optional<int64_t> completion_us;
    std::optional<int64_t> first_frame_us;
  };

  int64_t Elapsed(Time now) const {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               now - attempt_->started)
        .count();
  }

  std::optional<Sample> Ready(Time now) {
    if (!attempt_->completion_us || !attempt_->first_frame_us)
      return std::nullopt;
    return Finish(Sample::Result::kReady, now);
  }

  std::optional<Attempt> attempt_;
};

}  // namespace crossdesk

#endif  // CROSSDESK_MAC_CAPTURE_STARTUP_TIMING_H_

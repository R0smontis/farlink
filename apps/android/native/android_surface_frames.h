#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <vector>

#include "android_hevc_output.h"

namespace crossdesk::android_host {

// Compressed pictures depend on their predecessors. A "latest frame" mailbox
// (appropriate for RGBA) would corrupt the stream as soon as RTC misses a tick.
class SurfaceFrames {
 public:
  using Clock = std::chrono::steady_clock;
  using Time = Clock::time_point;
  struct Frame {
    std::vector<uint8_t> bytes;
    int width, height, fps;
    bool enhanced, idr;
    int64_t captured_us;
    uint64_t generation;
    Time queued_at;
  };
  static constexpr int kRequestIdr = 1 << 30;
  static constexpr size_t kMaxFrame = 12 * 1024 * 1024;

  // Fixed by SDP before the app is asked for a capture grant.
  void SetHevc(bool enabled) {
    std::lock_guard guard(lock_);
    hevc_ = enabled;
  }

  // One projection worker produces CSD (kind 2), IDRs (1), and deltas (0).
  // A new generation never inherits parameter sets from an old codec.
  int Push(const uint8_t* data, int64_t size, int w, int h, int fps, bool enhanced,
           int64_t captured_us, int kind, uint64_t generation, Time now = Clock::now()) {
    if (!data || size < 4 || size > int64_t(kMaxFrame) || !generation ||
        w < 2 || h < 2 || ((w | h) & 1) || std::max(w, h) > 3840 ||
        std::min(w, h) > 2160 || (fps < 15 || fps > 120) ||
        kind < 0 || kind > 2) return -1;
    auto bytes = minirtc::android::AnnexB(data, size);
    if (bytes.empty()) return -1;
    std::lock_guard guard(lock_);
    if (generation != generation_) {
      generation_ = generation;
      output_ = {};
      hevc_output_ = {};
      ResetChain();
    }
    if (kind == 2) {
      if (hevc_) return hevc_output_.Configure(bytes) ? 0 : -1;
      output_.Configure(bytes);
      return 0;
    }
    bool idr = kind == 1;
    const bool valid = hevc_ ? hevc_output_.Prepare(bytes, idr) : output_.Prepare(bytes, idr);
    if (!valid) {
      if (idr) return -1;
      ResetChain();
      return bitrate_ | kRequestIdr;
    }
    if (bytes.size() > kMaxFrame) return -1;
    if (queue_.size() >= 4 || total_ + bytes.size() > kMaxFrame) {
      ++overflows_;
      ResetChain();
    }
    if (idr) need_idr_ = refresh_ = false;
    if (!need_idr_) {
      total_ += bytes.size();
      queue_.push_back({std::move(bytes), w, h, fps, enhanced, idr, captured_us, generation, now});
    }
    return bitrate_ | (need_idr_ || refresh_ ? kRequestIdr : 0);
  }

  // Never flush a batch into the packet pacer on one RTC turn. The first
  // frame and normally spaced codec callbacks are still admitted immediately.
  std::optional<Frame> TakeDue(Time now = Clock::now()) {
    std::lock_guard guard(lock_);
    if (queue_.empty() || DelayUs(now) > 0) return std::nullopt;
    Frame result = std::move(queue_.front());
    queue_.pop_front();
    total_ -= result.bytes.size();
    last_take_ = now;
    return result;
  }

  int NextDelayUs(Time now = Clock::now()) {
    std::lock_guard guard(lock_);
    return queue_.empty() ? -1 : DelayUs(now);
  }

  void Feedback(uint64_t generation, int bps, bool request_idr, bool submitted) {
    std::lock_guard guard(lock_);
    if (generation != generation_) return;
    if (bps > 0) bitrate_ = std::clamp(bps, 64000, 100000000);
    if (!request_idr) return;
    // A receiver asking for a refresh on a successfully sent picture
    // does not invalidate the local reference chain. Keep sending while
    // MediaCodec services the request. A real rejection must stop deltas.
    if (!submitted) {
      while (!queue_.empty() && !queue_.front().idr) {
        total_ -= queue_.front().bytes.size();
        queue_.pop_front();
      }
      if (queue_.empty()) ResetChain();
      return;
    }
    // A sync picture produced during the send already answers the FIR.
    refresh_ = std::none_of(queue_.begin(), queue_.end(),
                            [](const Frame& f) { return f.idr; });
  }

  int TakeOverflows() {
    std::lock_guard guard(lock_);
    const int count = overflows_;
    overflows_ = 0;
    return count;
  }

  void RequestSync() {
    std::lock_guard guard(lock_);
    ResetChain();
  }

  void Clear() {
    std::lock_guard guard(lock_);
    generation_ = 0;
    ResetChain();
  }

 private:
  int DelayUs(Time now) const {
    if (!last_take_) return 0;
    const auto& next = queue_.front();
    // Only smooth short gaps. Leave a quarter period for scheduler jitter
    // and catch up faster when the RTC thread was busy. Use local monotonic
    // time, never a vendor's possibly rebased presentation timestamp.
    const auto normal = std::chrono::microseconds(std::min(8000, 750000 / next.fps));
    const auto gap = queue_.size() >= 3 ? normal / 4 :
                     queue_.size() == 2 ? normal / 2 : normal;
    // Even after an overrun space the pictures a little. Do not spend a
    // whole frame period draining each one or carry debt into the next burst.
    const auto due = std::max(*last_take_ + normal / 4,
                              std::min(*last_take_ + gap, next.queued_at + normal));
    return due <= now ? 0 :
        static_cast<int>(std::chrono::ceil<std::chrono::microseconds>(due - now).count());
  }

  void ResetChain() {
    need_idr_ = true;
    refresh_ = false;
    last_take_.reset();
    queue_.clear();
    total_ = 0;
  }
  std::mutex lock_;
  std::deque<Frame> queue_;
  std::optional<Time> last_take_;
  minirtc::android::H264Output output_;
  HevcOutput hevc_output_;
  bool hevc_ = false;
  uint64_t generation_ = 0;
  size_t total_ = 0;
  bool need_idr_ = true;
  bool refresh_ = false;
  int bitrate_ = 0;
  int overflows_ = 0;
};
}  // namespace crossdesk::android_host

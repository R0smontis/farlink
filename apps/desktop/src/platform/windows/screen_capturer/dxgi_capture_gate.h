#ifndef CROSSDESK_DXGI_CAPTURE_GATE_H_
#define CROSSDESK_DXGI_CAPTURE_GATE_H_

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace crossdesk {

// A backend can deliver its first borrowed frame as soon as its worker starts.
// Let that worker keep the frame alive until the wrapper publishes its aliases.
class CaptureStartupGate {
 public:
  bool CanDeliver(bool wait_for_start) const {
    auto state = state_.load(std::memory_order_acquire);
    if (state == State::Pending && wait_for_start) {
      std::unique_lock<std::mutex> lock(mutex_);
      ready_.wait(lock, [this] {
        return state_.load(std::memory_order_acquire) != State::Pending;
      });
      state = state_.load(std::memory_order_acquire);
    }
    return state == State::Committed;
  }

  void Complete(bool started) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      state_.store(started ? State::Committed : State::Failed,
                   std::memory_order_release);
    }
    ready_.notify_all();
  }

 private:
  enum class State { Pending, Committed, Failed };
  std::atomic<State> state_{State::Pending};
  mutable std::mutex mutex_;
  mutable std::condition_variable ready_;
};

// A topology change can leave callbacks queued from the previous output,
// even when the two modes have identical dimensions. Each backend gets a
// fresh even token. Only its first delivered frame may set the ready bit.
class CaptureFrameGeneration {
 public:
  uint64_t Begin() {
    // Backend starts are serialized. Concurrent callbacks only set bit 0.
    const auto next = (state_.load(std::memory_order_relaxed) | 1u) + 1u;
    state_.store(next, std::memory_order_release);
    return next;
  }

  void Publish(uint64_t generation) {
    if (state_.load(std::memory_order_relaxed) == generation)
      state_.compare_exchange_strong(generation, generation | 1u,
                                     std::memory_order_release,
                                     std::memory_order_relaxed);
  }

  bool Ready() const { return (state_.load(std::memory_order_acquire) & 1u) != 0; }

 private:
  std::atomic<uint64_t> state_{0};
};

// One capture thread shares the duplication and immediate D3D context with
// control calls. A plain mutex lets a busy capture loop barge indefinitely.
class DxgiCaptureGate {
 public:
  std::unique_lock<std::mutex> LockForCapture() {
    std::unique_lock lock(mutex_);
    controls_drained_.wait(lock, [this] { return WaitingControls() == 0; });
    return lock;
  }

  std::unique_lock<std::mutex> LockForControl() {
    // Announce before contending for the mutex. Drain under that same mutex
    // so the capture thread cannot miss the last waiter's notification.
    ++waiting_controls_;
    std::unique_lock lock(mutex_);
    if (--waiting_controls_ == 0) controls_drained_.notify_one();
    return lock;
  }

  unsigned WaitingControls() const { return waiting_controls_.load(); }

 private:
  std::mutex mutex_;
  std::condition_variable controls_drained_;
  std::atomic<unsigned> waiting_controls_{0};
};

}  // namespace crossdesk

#endif  // CROSSDESK_DXGI_CAPTURE_GATE_H_

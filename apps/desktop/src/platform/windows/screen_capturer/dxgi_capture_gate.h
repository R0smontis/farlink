#ifndef CROSSDESK_DXGI_CAPTURE_GATE_H_
#define CROSSDESK_DXGI_CAPTURE_GATE_H_

#include <atomic>
#include <condition_variable>
#include <mutex>

namespace crossdesk {

// A backend can deliver its first borrowed frame as soon as its worker starts.
// Let that worker keep the frame alive until the wrapper publishes its aliases.
class CaptureStartupGate {
 public:
  bool CanDeliver(bool wait_for_start) const {
    auto state = state_.load(std::memory_order_acquire);
    if (state == State::Pending && wait_for_start) {
      state_.wait(State::Pending, std::memory_order_acquire);
      state = state_.load(std::memory_order_acquire);
    }
    return state == State::Committed;
  }

  void Complete(bool started) {
    state_.store(started ? State::Committed : State::Failed,
                 std::memory_order_release);
    state_.notify_all();
  }

 private:
  enum class State { Pending, Committed, Failed };
  std::atomic<State> state_{State::Pending};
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

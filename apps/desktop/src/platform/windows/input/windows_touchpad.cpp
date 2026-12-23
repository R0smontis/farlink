#include "windows_touchpad.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "../virtual_touchpad/hid_frame.h"
#include "interactive_desktop.h"
#include "service_host.h"
#include "synthetic_touchpad.h"

namespace crossdesk::trackpad {
namespace {
using Clock = std::chrono::steady_clock;
class HostPad {
 public:
  ~HostPad() {
    {
      std::lock_guard guard(lock_);
      stopping_ = true;
      Reset();
      wake_.notify_one();
    }
    if (timer_.joinable()) timer_.join();
  }

  Backend Probe() {
    std::lock_guard guard(lock_);
    if (ticket_) return backend_;
    if (!IsCurrentSessionUserDesktopActive()) return Backend::legacy;
    if (pad_.Open()) return Backend::synthetic;
    return PrecisionTouchpadReady() ? Backend::hid : Backend::legacy;
  }

  bool Input(const std::string& id, uint64_t ticket, const Frame& frame) {
    std::lock_guard guard(lock_);
    if (!ticket) return false;
    if (ticket_ && owner_ != id) return true;
    if (frame.phase == Frame::begin || frame.phase == Frame::multi_tap) {
      Reset();
      if (!IsCurrentSessionUserDesktopActive()) return false;
      backend_ = pad_.Open() ? Backend::synthetic : Backend::hid;
      if (frame.phase == Frame::multi_tap && backend_ == Backend::synthetic) {
        const auto fingers =
            std::count_if(frame.points.begin(), frame.points.end(),
                          [](Point p) { return p.active; });
        // An unsupported global tap should not disable continuous gestures.
        pad_.Tap(static_cast<int>(fingers));
        return true;
      }
      owner_ = id;
      ticket_ = ticket;
      if (!timer_.joinable()) timer_ = std::thread([this] { Watch(); });
    } else if (!ticket_ || ticket_ != ticket) {
      return true;
    }
    if (frame.phase == Frame::end || frame.phase == Frame::cancel)
      return Reset(frame.phase == Frame::cancel);
    if ((frame.phase != Frame::begin && !IsCurrentSessionUserDesktopActive()) ||
        !Write(frame.points, false)) {
      Reset();
      pad_.Close();
      return false;
    }
    previous_ = frame.points;
    if (frame.phase == Frame::multi_tap) return Reset(false);
    deadline_ = Clock::now() + std::chrono::milliseconds(1300);
    wake_.notify_one();
    return true;
  }

  void ReleaseOwner(const std::string& id) {
    std::lock_guard guard(lock_);
    if (ticket_ && owner_ == id) Reset();
  }

 private:
  bool Write(const Points& points, bool cancel) {
    if (backend_ == Backend::synthetic)
      return pad_.Send(previous_, points, cancel);
    const auto ticks = std::chrono::duration_cast<std::chrono::microseconds>(
                           Clock::now().time_since_epoch())
                           .count() /
                       100;
    last_tick_ = (std::max)(last_tick_ + 1, static_cast<int64_t>(ticks));
    return WritePrecisionTouchpad(
        Encode(previous_, points, static_cast<uint16_t>(last_tick_)));
  }
  bool Reset(bool cancel = true) {
    bool ok = true;
    if (ticket_ && std::any_of(previous_.begin(), previous_.end(),
                               [](auto p) { return p.active; }))
      ok = Write({}, cancel);
    if (!ok) pad_.Close();
    previous_ = {};
    ticket_ = 0;
    owner_.clear();
    return ok;
  }
  void Watch() {
    std::unique_lock lock(lock_);
    while (!stopping_) {
      if (!ticket_)
        wake_.wait(lock);
      else if (Clock::now() >= deadline_)
        Reset();
      else {
        const auto deadline = deadline_;
        wake_.wait_until(lock, deadline);
      }
    }
  }
  std::mutex lock_;
  std::condition_variable wake_;
  std::thread timer_;
  bool stopping_ = false;
  Clock::time_point deadline_{};
  Backend backend_ = Backend::legacy;
  SyntheticPad pad_;
  std::string owner_;
  uint64_t ticket_ = 0;
  int64_t last_tick_ = 0;
  Points previous_{};
};
HostPad& Device() {
  static HostPad device;
  return device;
}
}  // namespace
Backend AvailableBackend() { return Device().Probe(); }
bool Apply(const std::string& id, uint64_t ticket, const Frame& frame) {
  return Device().Input(id, ticket, frame);
}
void Release(const std::string& id) { Device().ReleaseOwner(id); }
}  // namespace crossdesk::trackpad

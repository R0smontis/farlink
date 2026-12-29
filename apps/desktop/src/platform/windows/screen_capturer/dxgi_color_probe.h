// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <array>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>

#include "display_color_state.h"

namespace crossdesk {

// A single request may be outstanding. Neither the duplication, an output
// COM pointer nor a D3D context crosses the capture-thread boundary.
class DxgiColorProbe {
 public:
  using Device = std::array<wchar_t, 32>;
  using Query = DisplayColorState (*)(const wchar_t*);

  ~DxgiColorProbe() { Stop(); }
  void Start(Query query) {
    if (worker_.joinable() || !query) return;
    stopping_ = false;
    try {
      worker_ = std::thread([this, query] { Run(query); });
    } catch (const std::system_error&) {
      // The caller retains the original synchronous refresh on thread failure.
    }
  }

  // Called only before capture starts or after the capture thread has joined.
  void Stop() {
    if (!worker_.joinable()) return;
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
    }
    cv_.notify_one();
    worker_.join();
    pending_ = false;
    result_.reset();
  }

  bool active() const { return worker_.joinable(); }

  // Never wait for the query or the mailbox while holding the capture gate.
  std::optional<DisplayColorState> Poll(const Device& device, uint64_t generation,
                                        uint64_t now, uint64_t& next) {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || pending_ || stopping_) return {};
    std::optional<DisplayColorState> ready;
    if (result_ && generation_ == generation && device_ == device)
      ready = result_;
    result_.reset();
    if (now >= next && device[0]) {
      device_ = device;
      generation_ = generation;
      next = now + 1000;
      pending_ = true;
      lock.unlock();
      cv_.notify_one();
    }
    return ready;
  }

 private:
  void Run(Query query) {
    std::unique_lock lock(mutex_);
    for (;;) {
      cv_.wait(lock, [this] { return stopping_ || pending_; });
      if (stopping_) return;
      const Device device = device_;
      lock.unlock();
      DisplayColorState state{};
      try {
        state = query(device.data());
      } catch (...) {
        // Keep the last known state, just as on a failed Win32 query.
      }
      lock.lock();
      if (state.queried) result_ = state;
      pending_ = false;
    }
  }

  std::mutex mutex_;
  std::condition_variable cv_;
  Device device_{};
  uint64_t generation_ = 0;
  bool pending_ = false, stopping_ = false;
  std::optional<DisplayColorState> result_;
  std::thread worker_;
};
}  // namespace crossdesk

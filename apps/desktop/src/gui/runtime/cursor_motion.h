// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#if defined(_WIN32) || defined(__APPLE__)

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "platform/windows/screen_capturer/secure_desktop_frame_pacer.h"
#else
#include <pthread.h>
#include <pthread/qos.h>
#endif

#include <mobile_cursor.h>
#include "runtime/cursor_state_provider.h"

namespace crossdesk {

// UI owns display topology and leases. The sampler only consumes immutable
// geometry and obtains OS coordinates. No texture access, AppKit work, or
// reliable queue waits on the fast path.
class CursorMotion {
 public:
  struct Target {
    std::string id;
    uint64_t ticket;
    int display;
  };
  using Send = std::function<bool(const Target&, const mobile_cursor::Position&)>;

  ~CursorMotion() { Stop(); }

  void Update(std::vector<DisplayInfo> screens, std::vector<Target> targets,
              std::atomic<uint32_t>& sequence, Send send) {
    std::lock_guard guard(mutex_);
    if (targets.empty() && !worker_.joinable()) return;
    snapshot_ = std::make_shared<Snapshot>(
        Snapshot{std::move(screens), std::move(targets), Clock::now()});
    if (!worker_.joinable()) {
      stopping_ = false;
      worker_ = std::thread([this, &sequence, send = std::move(send)] {
        Run(sequence, send);
      });
    }
    ready_.notify_one();
  }

  void Pause() {
    std::lock_guard guard(mutex_);
    snapshot_.reset();
  }

  void Stop() {
    {
      std::lock_guard guard(mutex_);
      stopping_ = true;
      snapshot_.reset();
    }
    ready_.notify_all();
    if (worker_.joinable()) worker_.join();
  }

 private:
  using Clock = std::chrono::steady_clock;
  struct Snapshot {
    std::vector<DisplayInfo> screens;
    std::vector<Target> targets;
    Clock::time_point refreshed;
  };
  struct Last {
    mobile_cursor::Position payload{};
    Clock::time_point due{};
  };

  void Run(std::atomic<uint32_t>& sequence, const Send& send) {
    using namespace std::chrono_literals;
#ifdef _WIN32
    // Reuse the capture worker's high-resolution waitable timer without
    // raising timer resolution for the rest of the system.
    SecureDesktopFramePacer ticker(120);
#else
    pthread_setname_np("Farlink.PanelCursor");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    Clock::time_point deadline{};
#endif
    std::map<uint64_t, Last> previous;
    std::unique_lock lock(mutex_);
    while (!stopping_) {
      if (!snapshot_ || snapshot_->targets.empty() || Clock::now() - snapshot_->refreshed > 250ms) {
        previous.clear();
        ready_.wait(lock);
        continue;
      }
      const auto current = snapshot_;
      lock.unlock();
      const auto now = Clock::now();
      CursorState state{};
      if (!CursorStateProvider::SampleMotion(current->screens, &state)) state = {};
      for (const auto& target : current->targets) {
        auto& last = previous[target.ticket];
        auto payload = mobile_cursor::Encode(state, target.display, 0);
        const bool changed = payload != last.payload;
        if (!changed && now < last.due) continue;
        last.payload = payload;
        // One quick repeat repairs a lost stop/exit. No periodic traffic at
        // the motion rate when the pointer is stationary or on another screen.
        mobile_cursor::Put(payload.data() + 4, ++sequence, 4);
        const bool ok = send(target, payload);
        last.due = now + (!ok ? 60ms : changed ? 16ms : 200ms);
      }
      if (previous.size() > current->targets.size()) {
        std::erase_if(previous, [&](const auto& row) {
          return std::none_of(current->targets.begin(), current->targets.end(),
              [&](const Target& target) { return target.ticket == row.first; });
        });
      }
#ifdef _WIN32
      ticker.Wait(now);
      lock.lock();
#else
      lock.lock();
      // Absolute deadlines absorb normal timer coalescing. Never replay a
      // series of old samples after the process was stalled or inactive.
      constexpr auto period = std::chrono::nanoseconds(1000000000 / 120);
      if (now - deadline >= period) deadline = now;
      deadline += period;
      ready_.wait_until(lock, deadline, [&] { return stopping_; });
#endif
    }
  }

  std::mutex mutex_;
  std::condition_variable ready_;
  std::shared_ptr<const Snapshot> snapshot_;
  bool stopping_ = false;
  std::thread worker_;
};

}  // namespace crossdesk
#endif

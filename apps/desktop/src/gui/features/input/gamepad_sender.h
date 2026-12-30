// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "gamepad_snapshot.h"
#ifdef _WIN32
#include "platform/windows/input/gamepad_process.h"
#else
#include "gamepad_reader.h"
#endif
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace crossdesk::pad {
// Focus handlers publish a destination; they never wait for a poll, a send,
// a hotplug or a thread exit. Even Stop + Start for the same ticket creates
// a new epoch, so a poll started before the popup cannot feed the next view.
template<class Source>
class BasicSender {
  using Send = std::function<bool(const Packet&)>;
  using Clock = std::chrono::steady_clock;
  struct Target {
    uint64_t ticket = 0;
    Send send;
  };
 public:
  ~BasicSender() { Shutdown(); }
  void Start(uint64_t ticket, Send send) {
    if (!ticket) { Stop(); return; }
    // Start, Stop and Shutdown have the same owner (the core UI thread).
    if (!worker_.joinable()) {
      if (!source_.Initialize()) return;
      worker_ = std::thread([this] { Run(); });
    }
    std::lock_guard lock(mutex_);
    if (target_.ticket == ticket) return;
    ++epoch_;
    target_ = {ticket, std::move(send)};
    wake_.notify_one();
  }

  bool Connected() const { return connected_epoch_.load() == epoch_.load(); }

  void Stop() {
    std::lock_guard lock(mutex_);
    if (!target_.ticket) return;
    ++epoch_;
    target_ = {};
    wake_.notify_one();
  }

  // Only core teardown, never a menu or window transition, waits here.
  void Shutdown() {
    if (!worker_.joinable()) return;
    {
      std::lock_guard lock(mutex_);
      ++epoch_;
      target_ = {};
      closing_ = true;
      wake_.notify_one();
    }
    worker_.join();
    source_.Shutdown();
    closing_ = false;
  }

 private:
  void Run() {
    for (;;) {
      std::unique_lock lock(mutex_);
      wake_.wait(lock, [&] { return closing_ || target_.ticket; });
      if (closing_) return;
      const auto target = target_;
      const auto epoch = epoch_.load();
      lock.unlock();

      const auto active = [&] { return epoch_.load() == epoch; };
      const auto emit = [&](uint8_t slot, bool attached, State state) {
        return target.send(Encode({target.ticket, ++sequence_, slot, attached, state}));
      };
      Snapshot previous{};
      std::array<Clock::time_point, kSlots> heartbeat{};
      while (active()) {
        Snapshot sample{};
        if (!source_.Read(sample, active)) sample = {};
        if (!active()) break;
        connected_epoch_ = sample.attached ? epoch : 0;
        const auto now = Clock::now();
        for (uint8_t i = 0; i < kSlots && active(); ++i) {
          const uint32_t bit = 1u << i;
          if (!(sample.attached & bit)) {
            if ((previous.attached & bit) && emit(i, false, {})) previous.attached &= ~bit;
            continue;
          }
          if ((previous.attached & bit) && now < heartbeat[i] &&
              previous.states[i] == sample.states[i]) continue;
          if (emit(i, true, sample.states[i])) {
            previous.attached |= bit;
            previous.states[i] = sample.states[i];
            heartbeat[i] = now + std::chrono::milliseconds(150);
          }
        }
        lock.lock();
        wake_.wait_for(lock, std::chrono::milliseconds(sample.attached ? 8 : 100),
                       [&] { return !active(); });
        lock.unlock();
      }
      // Release only slots that this specific destination received. Do this
      // before closing devices, which can take seconds in a USB driver.
      for (uint8_t i = 0; i < kSlots; ++i)
        if (previous.attached & (1u << i)) emit(i, false, {});
      source_.Suspend();
      if constexpr (requires(Source& source) { source.Idle(); }) {
        lock.lock();
        const bool resume = wake_.wait_for(lock, std::chrono::seconds(30),
                                           [&] { return closing_ || target_.ticket; });
        lock.unlock();
        if (!resume) source_.Idle();
      }
    }
  }

  Source source_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::atomic<uint64_t> epoch_{1}, connected_epoch_{0};
  Target target_;
  bool closing_ = false;
  uint32_t sequence_ = 0;
  std::thread worker_;
};

#ifdef _WIN32
using Sender = BasicSender<GamepadProcess>;
#else
using Sender = BasicSender<Reader>;
#endif
}  // namespace crossdesk::pad

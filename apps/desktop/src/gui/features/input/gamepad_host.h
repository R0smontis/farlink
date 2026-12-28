// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "virtual_gamepad.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace crossdesk::pad {
// A single small queue isolates the peer callback from plug-and-play waits.
// Tickets are unique per host admission. No report survives a revocation.
class Host {
  using Clock = std::chrono::steady_clock;
  struct Slot {
    std::string owner;
    uint64_t ticket = 0;
    Clock::time_point expiry{}, retry{};
    std::deque<State> reports;
    bool unplug = false;
  };
  std::mutex mutex_;
  std::condition_variable wake_;
  std::array<Slot, kSlots> slots_{};
  std::thread worker_;
  bool stopped_ = false;
  static void Clear(Slot& s) {
    s = {};
    s.unplug = true;
  }
  void Run() {
    std::array<std::unique_ptr<Device>, kSlots> devices;
    std::unique_lock lock(mutex_);
    while (!stopped_) {
      bool progress = false;
      auto next = Clock::time_point::max();
      for (unsigned i = 0; i < kSlots && !stopped_; ++i) {
        auto& s = slots_[i];
        const auto now = Clock::now();
        if (s.ticket && now >= s.expiry) Clear(s);
        if (s.unplug) {
          s.unplug = false;
          lock.unlock();
          devices[i].reset();
          lock.lock();
          progress = true;
          continue;
        }
        if (!s.ticket) continue;
        next = std::min(next, s.expiry);
        if (s.reports.empty()) continue;
        if (now < s.retry) {
          next = std::min(next, s.retry);
          continue;
        }
        progress = true;
        const auto ticket = s.ticket;
        if (!devices[i]) {
          lock.unlock();
          devices[i] = CreateDevice(i);
          lock.lock();
          if (stopped_ || ticket != s.ticket || s.unplug || Clock::now() >= s.expiry) continue;
          if (!devices[i]) {
            s.retry = Clock::now() + std::chrono::seconds(2);
            s.reports.clear();
            continue;
          }
          // Do not replay a backlog of button presses after driver setup.
          while (s.reports.size() > 1) s.reports.pop_front();
        }
        const auto state = s.reports.front();
        s.reports.pop_front();
        lock.unlock();
        const bool ok = devices[i]->Write(state);
        if (!ok) devices[i].reset();
        lock.lock();
        if (!ok && ticket == s.ticket) s.retry = Clock::now() + std::chrono::seconds(1);
      }
      if (stopped_ || progress) continue;
      if (next == Clock::time_point::max()) wake_.wait(lock);
      else wake_.wait_until(lock, next);
    }
  }
 public:
  ~Host() { Stop(); }
  void Stop() {
    {
      std::lock_guard lock(mutex_);
      stopped_ = true;
      wake_.notify_one();
    }
    if (worker_.joinable()) worker_.join();
  }
  void Release(const std::string& owner = {}) {
    std::lock_guard lock(mutex_);
    for (auto& s : slots_) if (s.ticket && (owner.empty() || s.owner == owner)) Clear(s);
    wake_.notify_one();
  }
  void Push(const std::string& owner, const Frame& f) {
    std::lock_guard lock(mutex_);
    if (stopped_ || f.slot >= kSlots || !f.ticket) return;
    auto& s = slots_[f.slot];
    if (s.ticket && (s.ticket != f.ticket || s.owner != owner)) return;
    if (!f.attached) {
      if (s.ticket) Clear(s);
    } else {
      if (!worker_.joinable()) worker_ = std::thread([this] { Run(); });
      s.ticket = f.ticket;
      s.owner = owner;
      s.expiry = Clock::now() + std::chrono::milliseconds(650);
      if (s.reports.size() >= 32) s.reports.clear();
      s.reports.push_back(f.state);
    }
    wake_.notify_one();
  }
};
}  // namespace crossdesk::pad

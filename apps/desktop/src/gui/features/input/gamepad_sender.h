// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "gamepad_reader.h"
#include <atomic>
#include <condition_variable>
#include <functional>
#include <thread>
#include <mutex>

namespace crossdesk::pad {
// The normal desktop snapshot timer is 60 ms. Poll independently and send
// complete reports, including release edges and a low-rate liveness signal.
class Sender {
 public:
  ~Sender() { Stop(); }
  void Start(uint64_t ticket, std::function<bool(const Packet&)> send) {
    if (!ticket) { Stop(); return; }
    if (ticket_ == ticket) return;
    Stop();
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) return;
    SDL_SetGamepadEventsEnabled(false);
    SDL_SetJoystickEventsEnabled(false);
    ticket_ = ticket;
    stopping_ = false;
    worker_ = std::thread([this, ticket, send = std::move(send)] {
      Reader reader;
      const auto emit = [&](uint8_t slot, bool attached, State state) {
        return send(Encode({ticket, ++sequence_, slot, attached, state}));
      };
      while (!stopping_) {
        reader.Poll(SDL_GetTicks(), emit);
        connected_ = reader.Any();
        std::unique_lock lock(mutex_);
        wake_.wait_for(lock, std::chrono::milliseconds(connected_ ? 8 : 100),
                       [&] { return stopping_.load(); });
      }
      reader.Poll(0, emit, true);
      connected_ = false;
    });
  }
  bool Connected() const { return connected_; }
  void Stop() {
    if (!worker_.joinable()) return;
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
      wake_.notify_one();
    }
    worker_.join();
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    ticket_ = 0;
  }
 private:
  std::mutex mutex_;
  std::condition_variable wake_;
  std::atomic<bool> stopping_{false}, connected_{false};
  uint64_t ticket_ = 0;
  uint32_t sequence_ = 0;
  std::thread worker_;
};
}  // namespace crossdesk::pad

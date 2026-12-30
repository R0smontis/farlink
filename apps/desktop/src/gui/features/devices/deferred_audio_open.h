// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>

namespace crossdesk {

// Slow device open/retirement runs off the receive loop. Once open, PCM goes
// straight to the existing SDL streams. Enqueue, Forget and completion all
// use the caller's audio delivery lock, so muting a peer also revokes any
// audio it submitted while the driver was starting.
class DeferredAudioOpen {
 public:
  using Frames = std::unordered_map<std::string, std::deque<std::string>>;

  ~DeferredAudioOpen() { Join(); JoinClose(); }
  bool pending() const { return pending_; }

  template <class Open, class Ready>
  bool Start(std::mutex& delivery, Open open, Ready ready) {
    if (pending_) return false;
    // A previous opener has already relinquished the delivery lock.
    Join();
    pending_ = true;
    try {
      worker_ = std::thread([this, &delivery, open, ready] {
        // At most one retiring device: wait for its driver here, never
        // from Start() while the receive thread holds the delivery lock.
        JoinClose();
        const auto device = open();
        std::lock_guard guard(delivery);
        pending_ = false;
        ready(device, std::exchange(frames_, {}));
      });
    } catch (const std::system_error&) {
      pending_ = false;
      return false;
    }
    return true;
  }

  // The device has already been detached under the delivery lock. The
  // closer owns only its handles and must never reenter the session manager.
  template <class Close>
  void Retire(Close close) {
    if (!pending_ && !closer_.joinable()) {
      try {
        closer_ = std::thread(close);
        return;
      } catch (const std::system_error&) {}
    }
    close();
  }

  void Enqueue(const std::string& peer, const char* pcm, size_t bytes) {
    if (!pending_) return;
    auto& queue = frames_[peer];
    if (!queue.empty() && queue.back().size() != bytes) queue.clear();
    // Four 10 ms frames preserve short sounds without replaying a long
    // driver stall. The decoder owns the input only until its callback exits.
    if (queue.size() == 4) queue.pop_front();
    queue.emplace_back(pcm, bytes);
  }

  void Forget(const std::string& peer) { frames_.erase(peer); }

  // Called without the delivery lock after stopping all producers. The
  // worker must finish before SDL_Quit, even if every peer has gone away.
  void Stop(std::mutex& delivery) {
    {
      std::lock_guard guard(delivery);
      frames_.clear();
    }
    Join();
    JoinClose();
  }

 private:
  void JoinClose() {
    if (closer_.joinable()) closer_.join();
  }
  void Join() {
    if (worker_.joinable()) worker_.join();
  }
  bool pending_ = false;
  Frames frames_;
  std::thread worker_;
  std::thread closer_;
};

}  // namespace crossdesk

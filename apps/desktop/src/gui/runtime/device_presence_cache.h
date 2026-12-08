/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DEVICE_PRESENCE_CACHE_H_
#define _DEVICE_PRESENCE_CACHE_H_

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace crossdesk {

class DevicePresenceCache {
public:
  using Clock = std::chrono::steady_clock;
  using SnapshotToken = std::uint64_t;
  struct Metadata {
    bool online = false;
    int64_t last_seen = 0;
    std::string platform;
    std::string version;
  };
  static constexpr auto kMaxAge = std::chrono::seconds(60);
  static constexpr auto kSnapshotRequestTimeout = std::chrono::seconds(5);
  // A signal status transition starts a new presence session. The cache is
  // intentionally empty until a snapshot for that session is committed; a
  // repeated Connected callback is only a heartbeat.
  void SetSignalConnected(bool connected) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (signal_connected_ == connected) return;
    signal_connected_ = connected;
    snapshot_received_ = false;
    snapshot_requested_ = false;
    snapshot_requested_at_ = {};
    active_snapshot_ = 0;
    cache_.clear();
  }

  // Mark the next full response as belonging to the current connection. A
  // failed request must call CancelSnapshotRequest(), leaving all entries
  // unknown rather than retaining an older snapshot. A timed-out request can
  // be replaced so a dropped server reply cannot wedge presence permanently.
  bool PrepareForSnapshot(Clock::time_point now = Clock::now()) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!signal_connected_) return false;
    if (snapshot_requested_ &&
        now - snapshot_requested_at_ < kSnapshotRequestTimeout) {
      return false;
    }
    snapshot_requested_ = true;
    snapshot_requested_at_ = now;
    snapshot_received_ = false;
    active_snapshot_ = 0;
    cache_.clear();
    return true;
  }

  void CancelSnapshotRequest() {
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_requested_ = false;
    snapshot_requested_at_ = {};
    snapshot_received_ = false;
    active_snapshot_ = 0;
    cache_.clear();
  }

  // Manual form retained for focused tests and non-wire users. Production
  // signal responses use BeginResponseSnapshot(), which requires a request
  // prepared for the current signal session.
  SnapshotToken BeginSnapshot() {
    std::lock_guard<std::mutex> lock(mutex_);
    return BeginSnapshotLocked();
  }

  SnapshotToken BeginResponseSnapshot() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!signal_connected_ || !snapshot_requested_) return 0;
    snapshot_requested_ = false;
    return BeginSnapshotLocked();
  }

  bool SetSnapshotOnline(SnapshotToken token, const std::string& device_id,
                         bool online,
                         Clock::time_point now = Clock::now(),
                         int64_t last_seen = 0,
                         std::string platform = {},
                         std::string version = {}) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!signal_connected_ || device_id.empty() || token == 0 ||
        token != active_snapshot_ || snapshot_received_)
      return false;
    cache_[device_id] = {online, now, last_seen, std::move(platform), std::move(version)};
    return true;
  }

  // Manual snapshot writer used by the focused cache test.
  void SetOnline(const std::string& device_id, bool online,
                 Clock::time_point now = Clock::now()) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (signal_connected_ && active_snapshot_ != 0 && !snapshot_received_)
      cache_[device_id] = {online, now};
  }

  bool EndSnapshot(SnapshotToken token) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!signal_connected_ || token == 0 || token != active_snapshot_)
      return false;
    snapshot_received_ = true;
    active_snapshot_ = 0;
    return true;
  }

  void EndSnapshot() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (signal_connected_ && active_snapshot_ != 0) {
      snapshot_received_ = true;
      active_snapshot_ = 0;
    }
  }

  // Deltas are accepted only after the current snapshot has committed. The
  // return value prevents stale updates from completing a one-shot probe.
  bool SetDeltaOnline(const std::string& device_id, bool online,
                      Clock::time_point now = Clock::now(),
                      int64_t last_seen = 0,
                      std::string platform = {},
                      std::string version = {}) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!signal_connected_ || device_id.empty() || !snapshot_received_)
      return false;
    auto& slot = cache_[device_id];
    slot.online = online;
    slot.updated_at = now;
    if (last_seen > 0) slot.last_seen = last_seen;
    if (!platform.empty()) slot.platform = std::move(platform);
    if (!version.empty()) slot.version = std::move(version);
    return true;
  }

  bool HasSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return signal_connected_ && snapshot_received_;
  }

  std::optional<bool> GetOnline(const std::string& device_id,
                                Clock::time_point now = Clock::now()) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = cache_.find(device_id);
    if (!signal_connected_ || !snapshot_received_ || it == cache_.end())
      return std::nullopt;
    // Remove expired entries as well as returning unknown, so an old false
    // value cannot be mistaken for a current offline response by a caller.
    if (now - it->second.updated_at >= kMaxAge) {
      cache_.erase(it);
      return std::nullopt;
    }
    return it->second.online;
  }

  std::optional<Metadata> GetMetadata(const std::string& device_id,
                                      Clock::time_point now = Clock::now()) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = cache_.find(device_id);
    if (!signal_connected_ || !snapshot_received_ || it == cache_.end())
      return std::nullopt;
    if (now - it->second.updated_at >= kMaxAge) {
      cache_.erase(it);
      return std::nullopt;
    }
    return Metadata{it->second.online, it->second.last_seen,
                    it->second.platform, it->second.version};
  }

  bool IsOnline(const std::string& device_id,
                Clock::time_point now = Clock::now()) const {
    return GetOnline(device_id, now).value_or(false);
  }

  void Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    cache_.clear();
    snapshot_received_ = false;
    snapshot_requested_ = false;
    snapshot_requested_at_ = {};
    active_snapshot_ = 0;
  }

private:
  SnapshotToken BeginSnapshotLocked() {
    if (!signal_connected_) return 0;
    snapshot_received_ = false;
    cache_.clear();
    active_snapshot_ = ++next_snapshot_;
    if (active_snapshot_ == 0) active_snapshot_ = ++next_snapshot_;
    return active_snapshot_;
  }

  struct Entry {
    bool online = false;
    Clock::time_point updated_at{};
    int64_t last_seen = 0;
    std::string platform;
    std::string version;
  };
  bool signal_connected_ = false;
  bool snapshot_received_ = false;
  bool snapshot_requested_ = false;
  Clock::time_point snapshot_requested_at_{};
  SnapshotToken next_snapshot_ = 0;
  SnapshotToken active_snapshot_ = 0;
  mutable std::unordered_map<std::string, Entry> cache_;
  mutable std::mutex mutex_;
};

} // namespace crossdesk

#endif

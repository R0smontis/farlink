#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace crossdesk::updates {

inline constexpr int64_t kRecoveryTtlSeconds = 180;
inline constexpr int64_t kMinHostRestartWindowMs = 15000;
inline constexpr int64_t kMaxHostRestartWindowMs = 180000;
inline constexpr int64_t kDefaultHostRestartWindowMs = 120000;
inline constexpr int64_t kDefaultHostRestartRetryAfterMs = 3000;
inline constexpr int64_t kMaxHostReconnectBackoffMs = 10000;

struct RecoverableSession {
  bool is_lan = false;
  std::string remote_id;
  std::string lan_address;
  unsigned lan_port = 0;
  std::string lan_device_id;
  bool remember_password = false;
  bool watch_only = false;
};

struct RecoveryManifest {
  int64_t created_epoch_sec = 0;
  std::string target_version;
  std::vector<RecoverableSession> sessions;
};

// Serializes the active session manifest (never plaintext passwords) to JSON.
std::string SerializeRecoveryManifest(const RecoveryManifest& manifest);

// Parses and validates a manifest against TTL; returns empty when expired or
// malformed.
std::optional<RecoveryManifest> ParseRecoveryManifest(
    std::string_view text, int64_t now_epoch_sec);

// Persists a one-shot manifest using owner-only file permissions.
bool SaveRecoveryManifest(const std::filesystem::path& path,
                          const RecoveryManifest& manifest);

// Reads and immediately deletes the one-shot manifest file. Returns nullopt if
// absent, invalid, or older than kRecoveryTtlSeconds.
std::optional<RecoveryManifest> ConsumeRecoveryManifest(
    const std::filesystem::path& path, int64_t now_epoch_sec);

struct HostRestartNotice {
  std::string reason;
  int64_t retry_after_ms = kDefaultHostRestartRetryAfterMs;
  int64_t window_ms = kDefaultHostRestartWindowMs;
};

// Builds the backward-compatible control-channel JSON message sent by a host
// before shutting down for an update.
std::string BuildHostRestartingMessage(
    int64_t retry_after_ms = kDefaultHostRestartRetryAfterMs,
    int64_t window_ms = kDefaultHostRestartWindowMs);

// Parses a control-channel JSON message; returns nullopt for unrelated frames.
std::optional<HostRestartNotice> ParseHostRestartingMessage(
    std::string_view json_text);

// Deterministic bounded backoff scheduler for controllers reconnecting to a
// host that announced {"type":"host_restarting"}.
class HostReconnectScheduler {
 public:
  using Clock = std::chrono::steady_clock;

  struct Entry {
    RecoverableSession session;
    std::string saved_password;  // Only populated in-memory from already-saved credentials.
    Clock::time_point next_attempt{};
    Clock::time_point deadline{};
    int attempts = 0;
  };

  void Schedule(RecoverableSession session, std::string saved_password,
                const HostRestartNotice& notice, Clock::time_point now);
  void Cancel(const std::string& remote_id);
  void Clear();
  bool Contains(const std::string& remote_id) const;
  size_t Size() const { return entries_.size(); }

  // Returns entries due at `now`, advancing their backoff schedule and pruning
  // any expired entries past deadline.
  std::vector<Entry> PollDue(Clock::time_point now);

 private:
  std::vector<Entry> entries_;
};

}  // namespace crossdesk::updates

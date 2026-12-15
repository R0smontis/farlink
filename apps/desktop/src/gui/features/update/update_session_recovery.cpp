#include "update_session_recovery.h"

#include <algorithm>
#include <system_error>

#include <nlohmann/json.hpp>

#include "private_file.h"

namespace crossdesk::updates {
namespace {

constexpr int kManifestVersion = 1;
constexpr size_t kMaxRecoveredSessions = 16;

int64_t ClampRetryAfter(int64_t value) {
  return std::clamp<int64_t>(value, 500, 30000);
}

int64_t ClampWindow(int64_t value) {
  return std::clamp<int64_t>(value, kMinHostRestartWindowMs,
                             kMaxHostRestartWindowMs);
}

std::chrono::milliseconds NextBackoff(int completed_attempts) {
  static constexpr int64_t kStepsMs[] = {3000, 4000, 6000, 8000,
                                         kMaxHostReconnectBackoffMs};
  const size_t idx = static_cast<size_t>(
      std::clamp<int>(completed_attempts, 0,
                      static_cast<int>(std::size(kStepsMs) - 1)));
  return std::chrono::milliseconds(kStepsMs[idx]);
}

}  // namespace

std::string SerializeRecoveryManifest(const RecoveryManifest& manifest) {
  nlohmann::json sessions = nlohmann::json::array();
  for (const auto& s : manifest.sessions) {
    if (sessions.size() >= kMaxRecoveredSessions) break;
    if (s.remote_id.empty()) continue;
    if (s.is_lan && (s.lan_address.empty() || s.lan_port == 0 || s.lan_port > 65535)) {
      continue;
    }
    sessions.push_back({
        {"mode", s.is_lan ? "lan" : "cloud"},
        {"remote_id", s.remote_id},
        {"lan_address", s.lan_address},
        {"lan_port", s.lan_port},
        {"lan_device_id", s.lan_device_id},
        {"remember_password", s.remember_password},
        {"watch_only", s.watch_only},
    });
  }
  return nlohmann::json{
      {"version", kManifestVersion},
      {"created_epoch_sec", manifest.created_epoch_sec},
      {"target_version", manifest.target_version},
      {"sessions", std::move(sessions)},
  }.dump();
}

std::optional<RecoveryManifest> ParseRecoveryManifest(
    std::string_view text, int64_t now_epoch_sec) {
  const auto doc = nlohmann::json::parse(text, nullptr, false);
  if (!doc.is_object()) return std::nullopt;
  if (doc.value("version", 0) != kManifestVersion) return std::nullopt;
  const auto created_it = doc.find("created_epoch_sec");
  const auto sessions_it = doc.find("sessions");
  if (created_it == doc.end() || !created_it->is_number_integer() ||
      sessions_it == doc.end() || !sessions_it->is_array()) {
    return std::nullopt;
  }
  const int64_t created = created_it->get<int64_t>();
  const int64_t age = now_epoch_sec - created;
  if (created <= 0 || age < -30 || age > kRecoveryTtlSeconds) {
    return std::nullopt;
  }

  RecoveryManifest manifest;
  manifest.created_epoch_sec = created;
  if (auto tv = doc.find("target_version"); tv != doc.end() && tv->is_string()) {
    manifest.target_version = tv->get<std::string>();
  }

  for (const auto& item : *sessions_it) {
    if (manifest.sessions.size() >= kMaxRecoveredSessions) break;
    if (!item.is_object()) continue;
    const auto mode_it = item.find("mode");
    const auto id_it = item.find("remote_id");
    if (mode_it == item.end() || !mode_it->is_string() ||
        id_it == item.end() || !id_it->is_string()) {
      continue;
    }
    const std::string& mode = mode_it->get_ref<const std::string&>();
    const std::string& remote_id = id_it->get_ref<const std::string&>();
    if (remote_id.empty()) continue;
    RecoverableSession session;
    session.is_lan = (mode == "lan");
    if (!session.is_lan && mode != "cloud") continue;
    session.remote_id = remote_id;
    if (auto addr = item.find("lan_address");
        addr != item.end() && addr->is_string()) {
      session.lan_address = addr->get<std::string>();
    }
    if (auto port = item.find("lan_port");
        port != item.end() && port->is_number_unsigned()) {
      const auto p = port->get<uint64_t>();
      if (p <= 65535) session.lan_port = static_cast<unsigned>(p);
    }
    if (auto dev = item.find("lan_device_id");
        dev != item.end() && dev->is_string()) {
      session.lan_device_id = dev->get<std::string>();
    }
    if (auto rem = item.find("remember_password");
        rem != item.end() && rem->is_boolean()) {
      session.remember_password = rem->get<bool>();
    }
    if (auto wo = item.find("watch_only");
        wo != item.end() && wo->is_boolean()) {
      session.watch_only = wo->get<bool>();
    }
    if (session.is_lan && (session.lan_address.empty() || session.lan_port == 0)) {
      continue;
    }
    manifest.sessions.push_back(std::move(session));
  }
  if (manifest.sessions.empty()) return std::nullopt;
  return manifest;
}

bool SaveRecoveryManifest(const std::filesystem::path& path,
                          const RecoveryManifest& manifest) {
  if (manifest.sessions.empty()) return false;
  try {
    if (path.has_parent_path()) {
      private_file::EnsureDirectory(path.parent_path(), false);
    }
    private_file::Write(path, SerializeRecoveryManifest(manifest));
    return true;
  } catch (...) {
    return false;
  }
}

std::optional<RecoveryManifest> ConsumeRecoveryManifest(
    const std::filesystem::path& path, int64_t now_epoch_sec) {
  std::string raw;
  try {
    raw = private_file::Read(path);
  } catch (...) {
    raw.clear();
  }
  std::error_code ec;
  std::filesystem::remove(path, ec);
  if (raw.empty()) return std::nullopt;
  return ParseRecoveryManifest(raw, now_epoch_sec);
}

std::string BuildHostRestartingMessage(int64_t retry_after_ms,
                                       int64_t window_ms) {
  return nlohmann::json{
      {"type", "host_restarting"},
      {"reason", "update"},
      {"retry_after_ms", ClampRetryAfter(retry_after_ms)},
      {"window_ms", ClampWindow(window_ms)},
  }.dump();
}

std::optional<HostRestartNotice> ParseHostRestartingMessage(
    std::string_view json_text) {
  if (json_text.find("\"host_restarting\"") == std::string_view::npos) {
    return std::nullopt;
  }
  const auto doc = nlohmann::json::parse(json_text, nullptr, false);
  if (!doc.is_object()) return std::nullopt;
  if (doc.value("type", nlohmann::json{}) != "host_restarting") {
    return std::nullopt;
  }
  HostRestartNotice notice;
  if (auto reason = doc.find("reason");
      reason != doc.end() && reason->is_string()) {
    notice.reason = reason->get<std::string>();
  }
  if (auto retry = doc.find("retry_after_ms");
      retry != doc.end() && retry->is_number_integer()) {
    notice.retry_after_ms = ClampRetryAfter(retry->get<int64_t>());
  }
  if (auto win = doc.find("window_ms");
      win != doc.end() && win->is_number_integer()) {
    notice.window_ms = ClampWindow(win->get<int64_t>());
  }
  return notice;
}

void HostReconnectScheduler::Schedule(RecoverableSession session,
                                      std::string saved_password,
                                      const HostRestartNotice& notice,
                                      Clock::time_point now) {
  if (session.remote_id.empty()) return;
  Cancel(session.remote_id);
  Entry entry;
  entry.session = std::move(session);
  entry.saved_password = std::move(saved_password);
  entry.next_attempt =
      now + std::chrono::milliseconds(ClampRetryAfter(notice.retry_after_ms));
  entry.deadline =
      now + std::chrono::milliseconds(ClampWindow(notice.window_ms));
  entry.attempts = 0;
  entries_.push_back(std::move(entry));
}

void HostReconnectScheduler::Cancel(const std::string& remote_id) {
  entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [&remote_id](const Entry& e) {
    return e.session.remote_id == remote_id;
  }), entries_.end());
}

void HostReconnectScheduler::Clear() { entries_.clear(); }

bool HostReconnectScheduler::Contains(const std::string& remote_id) const {
  return std::any_of(entries_.begin(), entries_.end(),
                     [&remote_id](const Entry& e) {
                       return e.session.remote_id == remote_id;
                     });
}

std::vector<HostReconnectScheduler::Entry> HostReconnectScheduler::PollDue(
    Clock::time_point now) {
  entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
      [now](const Entry& e) { return now >= e.deadline; }), entries_.end());
  std::vector<Entry> due;
  for (auto& e : entries_) {
    if (now >= e.next_attempt) {
      ++e.attempts;
      due.push_back(e);
      e.next_attempt = now + NextBackoff(e.attempts);
    }
  }
  return due;
}

}  // namespace crossdesk::updates

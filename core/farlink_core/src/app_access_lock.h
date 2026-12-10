// SPDX-License-Identifier: GPL-3.0-only
#ifndef FARLINK_INTERNAL_APP_ACCESS_LOCK_H_
#define FARLINK_INTERNAL_APP_ACCESS_LOCK_H_

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>
#include <openssl/crypto.h>

#include "common/private_file.h"
#include "network/lan/lan_password.h"

namespace crossdesk::core_detail {

// Only a salted verifier is written. This store is independent of saved
// remote-access credentials and the local settings patch API.
class AppAccessLock {
 public:
  using Clock = std::chrono::steady_clock;
  enum class Result { ok = 0, unavailable = -1, invalid = -2, locked = -3,
                      wrong_password = -4, storage_error = -5 };

  void Load(const std::filesystem::path& config, Clock::time_point now) {
    path_ = config / "app-lock" / "state.json";
    try {
      private_file::EnsureDirectory(path_.parent_path());
      settings_ = Read().value_or(Settings{});
    } catch (const std::exception&) {
      store_error_ = true;
    }
    locked_ = store_error_ || (enabled() && (settings_.lock_on_start || settings_.relock));
    last_activity_ = now;
  }

  bool enabled() const { return settings_.verifier.has_value(); }
  bool locked() const { return locked_.load(std::memory_order_acquire); }
  nlohmann::json Snapshot() const {
    return {{"enabled", enabled()}, {"locked", locked()},
            {"idle_minutes", settings_.idle_minutes},
            {"lock_on_start", settings_.lock_on_start},
            {"storage_error", store_error_}};
  }

  bool Expire(Clock::time_point now) {
    if (locked_ || !enabled() ||
        now - last_activity_ < std::chrono::minutes(settings_.idle_minutes))
      return false;
    Lock(now);
    return true;
  }

  void Activity(Clock::time_point now) { last_activity_ = now; }

  Result Lock(Clock::time_point now) {
    if (!enabled()) return Result::unavailable;
    if (locked_) return Result::ok;
    locked_ = true;
    if (settings_.lock_on_start || settings_.relock) return Result::ok;
    auto next = settings_;
    next.relock = true;
    return Save(std::move(next), now);
  }

  Result Unlock(const char* password, Clock::time_point now) {
    if (store_error_) return Result::storage_error;
    if (!enabled() || !locked_) return Result::unavailable;
    if (!Matches(password)) return Result::wrong_password;
    if (settings_.relock) {
      auto next = settings_;
      next.relock = false;
      const auto result = Save(std::move(next), now);
      if (result != Result::ok) return result;
    }
    locked_ = false;
    Activity(now);
    return Result::ok;
  }

  Result Configure(const char* current, const char* next_password,
                   int idle_minutes, bool lock_on_start, Clock::time_point now) {
    if (store_error_) return Result::storage_error;
    if (locked_) return Result::locked;
    if (!ValidTimeout(idle_minutes)) return Result::invalid;
    const Secret next{next_password};
    if ((!enabled() || !next.text.empty()) && !ValidNewPassword(next.text))
      return Result::invalid;
    if (enabled() && !Matches(current)) return Result::wrong_password;

    Settings settings{settings_.verifier, idle_minutes, lock_on_start};
    if (!next.text.empty()) {
      settings.verifier = lan::DevicePassword::Hash(next.text);
      if (!settings.verifier) return Result::unavailable;
    }
    return Save(std::move(settings), now);
  }

  Result Disable(const char* password, Clock::time_point now) {
    if (store_error_) return Result::storage_error;
    if (locked_) return Result::locked;
    if (!enabled()) return Result::unavailable;
    if (!Matches(password)) return Result::wrong_password;
    return Save(Settings{std::nullopt, settings_.idle_minutes, settings_.lock_on_start}, now);
  }

 private:
  struct Settings {
    std::optional<lan::DevicePasswordRecord> verifier;
    int idle_minutes = 15;
    bool lock_on_start = true;
    bool relock = false;
  };

  struct Secret {
    explicit Secret(const char* value) : text(value ? value : "") {}
    ~Secret() { OPENSSL_cleanse(text.data(), text.size()); }
    std::string text;
  };

  static bool ValidNewPassword(const std::string& password) {
    // Flutter supplies UTF-8. Continuation bytes do not count as characters.
    return password.size() <= 256 &&
        std::count_if(password.begin(), password.end(),
                      [](unsigned char byte) { return (byte & 0xc0) != 0x80; }) >= 6;
  }

  static bool ValidTimeout(int idle_minutes) {
    return idle_minutes == 5 || idle_minutes == 15 || idle_minutes == 30;
  }

  bool Matches(const char* password) const {
    const Secret candidate{password};
    return lan::DevicePassword::Verify(*settings_.verifier, candidate.text);
  }

  std::optional<Settings> Read() const {
    std::error_code error;
    const auto file = std::filesystem::symlink_status(path_, error);
    if (file.type() == std::filesystem::file_type::not_found &&
        (!error || error == std::errc::no_such_file_or_directory)) return {};
    if (error || !std::filesystem::is_regular_file(file))
      throw std::runtime_error("Invalid app lock record");

    const auto record = nlohmann::json::parse(private_file::Read(path_));
    const auto& minutes = record.at("idle_minutes");
    Settings settings{std::nullopt, minutes.get<int>(), record.at("lock_on_start").get<bool>(),
                      record.at("relock").get<bool>()};
    if (record.at("version") != 1 || !minutes.is_number_integer() ||
        minutes != settings.idle_minutes || !ValidTimeout(settings.idle_minutes))
      throw std::runtime_error("Invalid app lock settings");
    const auto& verifier = record.at("verifier");
    if (!verifier.is_null()) {
      settings.verifier = lan::DevicePasswordRecord{verifier.at("salt"), verifier.at("hash")};
      if (!lan::DevicePassword::IsCurrent(*settings.verifier))
        throw std::runtime_error("Invalid app lock verifier");
    }
    return settings;
  }

  Result Save(Settings next, Clock::time_point now) {
    try {
      nlohmann::json verifier = nullptr;
      if (next.verifier) verifier = {{"salt", next.verifier->salt}, {"hash", next.verifier->hash}};
      private_file::Write(path_, nlohmann::json{
          {"version", 1}, {"idle_minutes", next.idle_minutes},
          {"lock_on_start", next.lock_on_start}, {"relock", next.relock},
          {"verifier", std::move(verifier)}}.dump());
    } catch (const std::exception&) {
      // An atomic replacement can fail after changing the file. Report the
      // error and use the settings read from disk, or fail closed if unreadable.
      try {
        auto observed = Read();
        if (!observed && enabled()) throw std::runtime_error("Missing app lock record");
        settings_ = observed ? std::move(*observed) : Settings{};
        if (enabled() && settings_.relock) locked_ = true;
      } catch (const std::exception&) {
        store_error_ = true;
        locked_ = true;
      }
      return Result::storage_error;
    }
    settings_ = std::move(next);
    Activity(now);
    return Result::ok;
  }

  std::filesystem::path path_;
  Settings settings_;
  Clock::time_point last_activity_{};
  std::atomic_bool locked_{false};
  bool store_error_ = false;
};

}  // namespace crossdesk::core_detail
#endif  // FARLINK_INTERNAL_APP_ACCESS_LOCK_H_

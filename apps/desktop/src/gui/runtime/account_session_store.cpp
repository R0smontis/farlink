/*
 * Copyright (c) 2026 Farlink Contributors
 */

#include "runtime/account_session_store.h"

#include <system_error>

#include <nlohmann/json.hpp>

#include "private_file.h"

namespace crossdesk {

namespace {
constexpr size_t kMaxSessionFileBytes = 2 * 1024 * 1024;

std::string StripQuickLaunchIcons(const std::string& quick_launch_json) {
  if (quick_launch_json.empty()) return {};
  auto parsed = nlohmann::json::parse(quick_launch_json, nullptr, false);
  if (!parsed.is_array()) return {};
  for (auto& entry : parsed) {
    if (entry.is_object()) entry.erase("icon_b64");
  }
  return parsed.dump();
}

nlohmann::json BuildSessionJson(const AccountSession& session,
                                bool strip_icons) {
  nlohmann::json devices = nlohmann::json::array();
  for (const auto& d : session.devices) {
    if (!strip_icons || d.quick_launch_json.empty()) {
      devices.push_back(AccountDeviceToJson(d));
    } else {
      AccountDevice trimmed = d;
      trimmed.quick_launch_json = StripQuickLaunchIcons(d.quick_launch_json);
      devices.push_back(AccountDeviceToJson(trimmed));
    }
  }
  nlohmann::json groups = nlohmann::json::array();
  for (const auto& g : session.groups) {
    groups.push_back(AccountGroupToJson(g));
  }
  return {
      {"version", 1},
      {"username", session.username},
      {"role", session.role},
      {"totp_enabled", session.totp_enabled},
      {"server_host", session.server_host},
      {"server_port", session.server_port},
      {"access_token", session.access_token},
      {"refresh_token", session.refresh_token},
      {"access_expires_at", session.access_expires_at},
      {"refresh_expires_at", session.refresh_expires_at},
      {"bound_device_id", session.bound_device_id},
      {"control_policy", session.control_policy.ToJson()},
      {"devices", std::move(devices)},
      {"groups", std::move(groups)},
  };
}
}  // namespace

AccountSessionStore::AccountSessionStore(const std::filesystem::path& directory)
    : path_(directory / "account_session.json") {}

std::optional<AccountSession> AccountSessionStore::Load(
    std::string* error_out) const {
  try {
    if (!std::filesystem::exists(path_)) return std::nullopt;
    const std::string raw = private_file::Read(path_);
    if (raw.empty() || raw.size() > kMaxSessionFileBytes) return std::nullopt;
    const auto j = nlohmann::json::parse(raw);
    if (!j.is_object() || JsonInt(j, "version", 0) != 1) return std::nullopt;
    AccountSession s;
    s.username = JsonString(j, "username");
    s.role = JsonString(j, "role");
    if (s.role.empty()) {
      s.role = JsonBool(j, "is_admin", false) ? "admin" : "user";
    }
    s.totp_enabled = JsonBool(j, "totp_enabled", false);
    s.server_host = JsonString(j, "server_host");
    s.server_port = JsonInt(j, "server_port", 0);
    s.access_token = JsonString(j, "access_token");
    s.refresh_token = JsonString(j, "refresh_token");
    s.access_expires_at = JsonInt64(j, "access_expires_at", 0);
    s.refresh_expires_at = JsonInt64(j, "refresh_expires_at", 0);
    s.bound_device_id = JsonString(j, "bound_device_id");
    if (j.contains("control_policy")) s.control_policy = AccountControlPolicy::Parse(j.at("control_policy"));
    if (j.contains("devices") && j["devices"].is_array()) {
      for (const auto& item : j["devices"]) {
        auto d = AccountDeviceFromJson(item);
        if (!d.device_id.empty()) s.devices.push_back(std::move(d));
      }
    }
    if (j.contains("groups") && j["groups"].is_array()) {
      for (const auto& item : j["groups"]) {
        auto g = AccountGroupFromJson(item);
        if (!g.id.empty()) s.groups.push_back(std::move(g));
      }
    }
    if (!s.IsSignedIn()) return std::nullopt;
    return s;
  } catch (const std::exception& e) {
    if (error_out) *error_out = e.what();
    return std::nullopt;
  }
}

bool AccountSessionStore::Save(const AccountSession& session) const {
  try {
    nlohmann::json j = BuildSessionJson(session, /*strip_icons=*/false);
    std::string text = j.dump(2);
    if (text.size() > kMaxSessionFileBytes) {
      text = j.dump();
    }
    if (text.size() > kMaxSessionFileBytes) {
      text = BuildSessionJson(session, /*strip_icons=*/true).dump();
    }
    if (text.size() > kMaxSessionFileBytes) return false;
    private_file::Write(path_, text);
    return true;
  } catch (const std::exception&) {
    return false;
  }
}

bool AccountSessionStore::Clear() const {
  std::error_code ec;
  std::filesystem::remove(path_, ec);
  return !ec;
}

}  // namespace crossdesk

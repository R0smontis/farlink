/*
 * Copyright (c) 2026 Farlink Contributors
 */

#ifndef _ACCOUNT_SYNC_TYPES_H_
#define _ACCOUNT_SYNC_TYPES_H_

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace crossdesk {

struct ServerCapabilities {
  bool presence_v2 = false;
  bool account_sync_v1 = false;
  bool auto_mesh_v1 = false;
  bool account_api = false;
  int presence_version = 1;
};

struct AccountDevice {
  std::string device_id;
  std::string public_key;
  std::string alias;
  std::string host_name;
  std::string platform;
  std::vector<std::string> groups;
  bool auto_trust_enabled = true;
  bool online = false;
  int64_t last_seen = 0;
  int64_t created_at = 0;
  int64_t updated_at = 0;

  std::string DisplayName() const {
    if (!alias.empty()) return alias;
    if (!host_name.empty()) return host_name;
    return device_id;
  }

  bool operator==(const AccountDevice& other) const {
    return device_id == other.device_id && public_key == other.public_key &&
           alias == other.alias && host_name == other.host_name &&
           platform == other.platform && groups == other.groups &&
           auto_trust_enabled == other.auto_trust_enabled &&
           online == other.online && last_seen == other.last_seen &&
           created_at == other.created_at && updated_at == other.updated_at;
  }
};

struct AccountGroup {
  std::string id;
  std::string name;
  int sort_order = 0;
  int64_t created_at = 0;
  int64_t updated_at = 0;

  bool operator==(const AccountGroup& other) const {
    return id == other.id && name == other.name &&
           sort_order == other.sort_order && created_at == other.created_at &&
           updated_at == other.updated_at;
  }
};

struct AccountSession {
  std::string username;
  std::string role;
  bool totp_enabled = false;
  std::string server_host;
  int server_port = 0;
  std::string access_token;
  std::string refresh_token;
  int64_t access_expires_at = 0;
  int64_t refresh_expires_at = 0;
  std::string bound_device_id;
  std::vector<AccountDevice> devices;
  std::vector<AccountGroup> groups;

  bool IsSignedIn() const {
    return !username.empty() && !access_token.empty();
  }
};

struct AccountServerEvent {
  enum class Kind { DeviceJoined, DeviceUpdated, DeviceRevoked };
  Kind kind = Kind::DeviceUpdated;
  AccountDevice device;
  std::string device_id;
  std::string public_key;
  std::string reason;
  int64_t timestamp = 0;
};

struct AccountNotification {
  std::string device_id;
  std::string public_key;
  std::string device_name;
  std::string message;
  bool can_revoke = false;
};

inline std::string LowerAscii(std::string_view input) {
  std::string out(input);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
}

// Canonical Ed25519 transcript matching src/server/internal/auth/ed25519.go:
// ["farlink.account-bind.v1","<lowercase_username>","<device_id>","<public_key>","<timestamp>"]
inline std::string BuildAccountBindTranscript(std::string_view username,
                                              std::string_view device_id,
                                              std::string_view public_key,
                                              int64_t timestamp_sec) {
  const nlohmann::json arr = nlohmann::json::array({
      "farlink.account-bind.v1",
      LowerAscii(username),
      std::string(device_id),
      LowerAscii(public_key),
      std::to_string(timestamp_sec),
  });
  return arr.dump();
}

inline AccountDevice AccountDeviceFromJson(const nlohmann::json& j) {
  AccountDevice d;
  if (!j.is_object()) return d;
  d.device_id = j.value("device_id", "");
  d.public_key = LowerAscii(j.value("public_key", ""));
  d.alias = j.value("alias", "");
  d.host_name = j.value("host_name", "");
  d.platform = j.value("platform", "");
  if (j.contains("groups") && j["groups"].is_array()) {
    for (const auto& g : j["groups"]) {
      if (g.is_string() && !g.get<std::string>().empty()) {
        d.groups.push_back(g.get<std::string>());
      }
    }
  }
  d.auto_trust_enabled = j.value("auto_trust_enabled", true);
  d.online = j.value("online", false);
  d.last_seen = j.value("last_seen", static_cast<int64_t>(0));
  d.created_at = j.value("created_at", static_cast<int64_t>(0));
  d.updated_at = j.value("updated_at", static_cast<int64_t>(0));
  return d;
}

inline nlohmann::json AccountDeviceToJson(const AccountDevice& d) {
  return {
      {"device_id", d.device_id},
      {"public_key", d.public_key},
      {"alias", d.alias},
      {"host_name", d.host_name},
      {"platform", d.platform},
      {"groups", d.groups},
      {"auto_trust_enabled", d.auto_trust_enabled},
      {"online", d.online},
      {"last_seen", d.last_seen},
      {"created_at", d.created_at},
      {"updated_at", d.updated_at},
  };
}

inline AccountGroup AccountGroupFromJson(const nlohmann::json& j) {
  AccountGroup g;
  if (!j.is_object()) return g;
  g.id = j.value("id", "");
  g.name = j.value("name", "");
  g.sort_order = j.value("sort_order", 0);
  g.created_at = j.value("created_at", static_cast<int64_t>(0));
  g.updated_at = j.value("updated_at", static_cast<int64_t>(0));
  return g;
}

inline nlohmann::json AccountGroupToJson(const AccountGroup& g) {
  return {
      {"id", g.id},
      {"name", g.name},
      {"sort_order", g.sort_order},
      {"created_at", g.created_at},
      {"updated_at", g.updated_at},
  };
}

inline std::optional<AccountServerEvent> ParseAccountServerEvent(
    const nlohmann::json& j) {
  if (!j.is_object() || !j.contains("type") || !j["type"].is_string()) {
    return std::nullopt;
  }
  const std::string type = j["type"].get<std::string>();
  AccountServerEvent ev;
  if (type == "account_device_joined") {
    if (!j.contains("device") || !j["device"].is_object()) return std::nullopt;
    ev.kind = AccountServerEvent::Kind::DeviceJoined;
    ev.device = AccountDeviceFromJson(j["device"]);
    ev.device_id = ev.device.device_id;
    ev.public_key = ev.device.public_key;
    ev.timestamp = j.value("joined_at", static_cast<int64_t>(0));
    return ev.device_id.empty() ? std::nullopt : std::optional(ev);
  }
  if (type == "account_device_updated") {
    if (!j.contains("device") || !j["device"].is_object()) return std::nullopt;
    ev.kind = AccountServerEvent::Kind::DeviceUpdated;
    ev.device = AccountDeviceFromJson(j["device"]);
    ev.device_id = ev.device.device_id;
    ev.public_key = ev.device.public_key;
    return ev.device_id.empty() ? std::nullopt : std::optional(ev);
  }
  if (type == "account_device_revoked") {
    ev.kind = AccountServerEvent::Kind::DeviceRevoked;
    ev.device_id = j.value("device_id", "");
    ev.public_key = LowerAscii(j.value("public_key", ""));
    ev.reason = j.value("reason", "revoked");
    if (ev.device_id.empty() && ev.public_key.empty()) return std::nullopt;
    return ev;
  }
  return std::nullopt;
}

inline ServerCapabilities ParseServerCapabilities(const nlohmann::json& login_reply) {
  ServerCapabilities caps;
  if (!login_reply.is_object()) return caps;
  caps.presence_version = login_reply.value("presence_version", 1);
  caps.account_api = login_reply.value("account_api", false);
  if (caps.presence_version >= 2) caps.presence_v2 = true;
  if (login_reply.contains("capabilities") && login_reply["capabilities"].is_array()) {
    for (const auto& entry : login_reply["capabilities"]) {
      if (!entry.is_string()) continue;
      const auto cap = entry.get<std::string>();
      if (cap == "presence_v2") caps.presence_v2 = true;
      else if (cap == "account_sync_v1") caps.account_sync_v1 = true;
      else if (cap == "auto_mesh_v1") caps.auto_mesh_v1 = true;
    }
  }
  return caps;
}

}  // namespace crossdesk

#endif

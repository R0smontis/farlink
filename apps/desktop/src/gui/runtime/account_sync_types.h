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

inline std::string TrimAscii(std::string_view input) {
  size_t start = 0;
  while (start < input.size() &&
         std::isspace(static_cast<unsigned char>(input[start]))) {
    ++start;
  }
  size_t end = input.size();
  while (end > start &&
         std::isspace(static_cast<unsigned char>(input[end - 1]))) {
    --end;
  }
  return std::string(input.substr(start, end - start));
}

inline std::string LowerAscii(std::string_view input) {
  std::string out(input);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
}

inline std::string JsonString(const nlohmann::json& j, const char* key,
                              std::string fallback = {}) {
  if (!j.is_object()) return fallback;
  const auto it = j.find(key);
  if (it == j.end() || !it->is_string()) return fallback;
  return it->get<std::string>();
}

inline std::string JsonStringOrInt64(const nlohmann::json& j, const char* key,
                                     std::string fallback = {}) {
  if (!j.is_object()) return fallback;
  const auto it = j.find(key);
  if (it == j.end()) return fallback;
  if (it->is_string()) return it->get<std::string>();
  if (it->is_number_integer()) return std::to_string(it->get<int64_t>());
  if (it->is_number_unsigned()) return std::to_string(it->get<uint64_t>());
  return fallback;
}

inline bool JsonBool(const nlohmann::json& j, const char* key,
                     bool fallback = false) {
  if (!j.is_object()) return fallback;
  const auto it = j.find(key);
  if (it == j.end() || !it->is_boolean()) return fallback;
  return it->get<bool>();
}

inline int JsonInt(const nlohmann::json& j, const char* key, int fallback = 0) {
  if (!j.is_object()) return fallback;
  const auto it = j.find(key);
  if (it == j.end() || !it->is_number_integer()) return fallback;
  return it->get<int>();
}

inline int64_t JsonInt64(const nlohmann::json& j, const char* key,
                         int64_t fallback = 0) {
  if (!j.is_object()) return fallback;
  const auto it = j.find(key);
  if (it == j.end() || !it->is_number_integer()) return fallback;
  return it->get<int64_t>();
}

// Canonical Ed25519 transcript matching src/server/internal/auth/ed25519.go:
// ["farlink.account-bind.v1","<lowercase_username>","<device_id>","<public_key>","<timestamp>"]
inline std::string BuildAccountBindTranscript(std::string_view username,
                                              std::string_view device_id,
                                              std::string_view public_key,
                                              int64_t timestamp_sec) {
  const nlohmann::json arr = nlohmann::json::array({
      "farlink.account-bind.v1",
      LowerAscii(TrimAscii(username)),
      TrimAscii(device_id),
      LowerAscii(TrimAscii(public_key)),
      std::to_string(timestamp_sec),
  });
  return arr.dump();
}

inline AccountDevice AccountDeviceFromJson(const nlohmann::json& j) {
  AccountDevice d;
  if (!j.is_object()) return d;
  d.device_id = JsonString(j, "device_id");
  d.public_key = LowerAscii(JsonString(j, "public_key"));
  d.alias = JsonString(j, "alias");
  d.host_name = JsonString(j, "host_name");
  d.platform = JsonString(j, "platform");
  if (j.contains("groups") && j["groups"].is_array()) {
    for (const auto& g : j["groups"]) {
      if (g.is_string() && !g.get<std::string>().empty()) {
        d.groups.push_back(g.get<std::string>());
      }
    }
  }
  d.auto_trust_enabled = JsonBool(j, "auto_trust_enabled", true);
  d.online = JsonBool(j, "online", false);
  d.last_seen = JsonInt64(j, "last_seen", 0);
  d.created_at = JsonInt64(j, "created_at", 0);
  d.updated_at = JsonInt64(j, "updated_at", 0);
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
  g.id = JsonStringOrInt64(j, "id");
  g.name = JsonString(j, "name");
  g.sort_order = JsonInt(j, "sort_order", 0);
  g.created_at = JsonInt64(j, "created_at", 0);
  g.updated_at = JsonInt64(j, "updated_at", 0);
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
    ev.timestamp = JsonInt64(j, "joined_at", 0);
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
    ev.device_id = JsonString(j, "device_id");
    ev.public_key = LowerAscii(JsonString(j, "public_key"));
    ev.reason = JsonString(j, "reason", "revoked");
    if (ev.device_id.empty() && ev.public_key.empty()) return std::nullopt;
    return ev;
  }
  return std::nullopt;
}

inline ServerCapabilities ParseServerCapabilities(const nlohmann::json& login_reply) {
  ServerCapabilities caps;
  if (!login_reply.is_object()) return caps;
  caps.presence_version = JsonInt(login_reply, "presence_version", 1);
  caps.account_api = JsonBool(login_reply, "account_api", false);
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

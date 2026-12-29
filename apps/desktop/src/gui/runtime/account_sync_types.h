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
  bool display_invite_v1 = false;
  int presence_version = 1;
  bool control_activity_v1 = false;
};

// A device list may grant trust only while its authenticated revocation feed is current.
class AccountDeviceFeed {
 public:
  bool SetSubscribed(bool value) {
    if (subscribed_ == value) return false;
    subscribed_ = value;
    Invalidate();
    return true;
  }
  void Invalidate() { verified_ = false; ++revision_; }
  void NoteChange() { ++revision_; }  // Keep surviving grants after a targeted withdrawal.
  void ReplaceList(uint64_t request, bool authenticated) {
    verified_ = authenticated && subscribed_ && request == revision_;
    ++revision_;
  }
  bool Verified() const { return verified_; }
  bool Subscribed() const { return subscribed_; }
  uint64_t Revision() const { return revision_; }

 private:
  uint64_t revision_ = 0;
  bool subscribed_ = false;
  bool verified_ = false;
};

struct AccountDevice {
  std::string device_id;
  std::string public_key;
  std::string alias;
  std::string host_name;
  std::string wake_mac;
  bool wake_mac_inferred = false;
  std::string quick_launch_json;
  std::string device_info_json;
  std::string platform;
  std::vector<std::string> groups;
  bool auto_trust_enabled = false;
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
           wake_mac == other.wake_mac && wake_mac_inferred == other.wake_mac_inferred &&
           quick_launch_json == other.quick_launch_json &&
           device_info_json == other.device_info_json &&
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

struct AccountSnapshot {
  bool router_online = false;
  int online_router_count = 0;
};

struct AccountControlPolicy {
  bool allow_multi_control = true;
  int64_t revision = -1;  // Older server, or not synchronized yet.

  static AccountControlPolicy Parse(const nlohmann::json& j) {
    if (!j.is_object()) return {};
    const auto enabled = j.find("allow_multi_control"), version = j.find("revision");
    if (enabled == j.end() || !enabled->is_boolean() ||
        version == j.end() || !version->is_number_integer()) return {};
    const auto number = version->get<int64_t>();
    if (number < 0 || number > (int64_t{1} << 53)) return {};
    return {enabled->get<bool>(), number};
  }

  nlohmann::json ToJson() const {
    if (revision < 0) return nullptr;
    return {{"allow_multi_control", allow_multi_control}, {"revision", revision}};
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
  AccountSnapshot router_state;  // Live presence, never restored from disk.
  AccountControlPolicy control_policy;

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

inline bool HasAccountBinding(const AccountSession& session, std::string_view local_key) {
  return !local_key.empty() && !session.bound_device_id.empty() &&
      std::any_of(session.devices.begin(), session.devices.end(), [&](const AccountDevice& device) {
        return device.device_id == session.bound_device_id && device.public_key == local_key &&
               device.auto_trust_enabled;
      });
}

// Push messages may remove or disable a known grant, never introduce a key.
inline bool WithdrawAccountGrant(std::vector<AccountDevice>& devices, const AccountServerEvent& event) {
  if (event.kind == AccountServerEvent::Kind::DeviceRevoked) {
    const auto removed = std::remove_if(devices.begin(), devices.end(), [&](const AccountDevice& device) {
      return (!event.device_id.empty() && device.device_id == event.device_id) ||
             (!event.public_key.empty() && device.public_key == event.public_key);
    });
    if (removed == devices.end()) return false;
    devices.erase(removed, devices.end());
    return true;
  }
  if (event.kind != AccountServerEvent::Kind::DeviceUpdated) return false;
  bool changed = false;
  for (auto& device : devices) {
    if (device.device_id == event.device_id && device.auto_trust_enabled &&
        (!event.device.auto_trust_enabled || device.public_key != event.public_key)) {
      device.auto_trust_enabled = false;
      changed = true;
    }
  }
  return changed;
}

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

inline std::string AccountHostName(std::string_view name) {
  auto trimmed = TrimAscii(name);
  auto key = LowerAscii(trimmed);
  if (!key.empty() && key.back() == '.') key.pop_back();
  if (key == "localhost" || key == "localhost.localdomain" ||
      key == "android" || key == "unknown") return {};
  return trimmed;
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

inline std::optional<AccountSnapshot> ParseAccountRouterStatus(const nlohmann::json& j) {
  if (!j.is_object()) return std::nullopt;
  const int count = JsonInt(j, "online_router_count", -1);
  if (count >= 0) return AccountSnapshot{count > 0, count};
  if (const auto routers = j.find("routers"); routers != j.end() && routers->is_array()) {
    int online = 0;
    for (const auto& router : *routers) {
      if (JsonBool(router, "online")) ++online;
    }
    return AccountSnapshot{online > 0, online};
  }
  if (const auto online = j.find("router_online"); online != j.end() && online->is_boolean()) {
    return AccountSnapshot{online->get<bool>(), online->get<bool>() ? 1 : 0};
  }
  return std::nullopt;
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
  d.host_name = AccountHostName(JsonString(j, "host_name"));
  d.wake_mac = JsonString(j, "wake_mac");
  d.wake_mac_inferred = JsonBool(j, "wake_mac_inferred");
  d.quick_launch_json = JsonString(j, "quick_launch_json");
  d.device_info_json = JsonString(j, "device_info_json");
  d.platform = JsonString(j, "platform");
  if (j.contains("groups") && j["groups"].is_array()) {
    for (const auto& g : j["groups"]) {
      if (g.is_string() && !g.get<std::string>().empty()) {
        d.groups.push_back(g.get<std::string>());
      }
    }
  }
  d.auto_trust_enabled = JsonBool(j, "auto_trust_enabled");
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
      {"wake_mac", d.wake_mac},
      {"wake_mac_inferred", d.wake_mac_inferred},
      {"quick_launch_json", d.quick_launch_json},
      {"device_info_json", d.device_info_json},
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
      else if (cap == "display_invite_v1") caps.display_invite_v1 = true;
      else if (cap == "control_activity_v1") caps.control_activity_v1 = true;
    }
  }
  return caps;
}

}  // namespace crossdesk

#endif

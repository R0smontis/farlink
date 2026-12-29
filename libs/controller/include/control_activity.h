// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "display_invite.h"
#include <array>
#include <set>
#include <string>
#include <string_view>

namespace crossdesk::control_activity {

using Json = nlohmann::json;
constexpr size_t kMaxRows = 32;
constexpr size_t kMaxMessage = 16384;

inline bool IsHandle(const std::string& value) {
  std::array<unsigned char, 32> bytes{};
  return mobile_controller::display_invite::ReadHex(value, bytes);
}

// Request handles are opaque, host-issued admission IDs, never user IDs.
// Keep this transcript identical to server/internal/signal/control_activity.go.
inline std::string Transcript(const Json& request) {
  const auto& handles = request.at("handles");
  if (!handles.is_array() || handles.empty() || handles.size() > kMaxRows) return {};
  const auto& from = request.at("from").get_ref<const std::string&>();
  const auto& to = request.at("to").get_ref<const std::string&>();
  using mobile_controller::display_invite::ValidId;
  if (!ValidId(from) || !ValidId(to) || from == to ||
      !IsHandle(request.at("from_key").get_ref<const std::string&>()) ||
      !IsHandle(request.at("to_key").get_ref<const std::string&>()) ||
      request.at("from_key") == request.at("to_key") ||
      !IsHandle(request.at("nonce").get_ref<const std::string&>()) ||
      !request.at("time").is_number_integer()) return {};
  auto parts = Json::array({"farlink.control-disconnect.v1", from, to, request.at("from_key"),
                            request.at("to_key"), request.at("nonce"),
                            std::to_string(request.at("time").get<int64_t>())});
  std::set<std::string> seen;
  if (request.contains("takeover")) {
    const auto& pending = request.at("takeover").get_ref<const std::string&>();
    if (!IsHandle(pending)) return {};
    parts[0] = "farlink.control-takeover.v1";
    parts.push_back(pending);
    seen.insert(pending);
  }
  for (const auto& handle : handles) {
    const auto& value = handle.get_ref<const std::string&>();
    if (!IsHandle(value) || !seen.insert(value).second) return {};
    parts.push_back(value);
  }
  return parts.dump();
}

// Only sign this one fixed operation using the actual identity of this client.
// The peer validates account membership and the exact active tickets again.
template <class Identity>
std::string Disconnect(const Json& request, std::string_view local, const Identity& identity) noexcept {
  try {
    if (request.at("from").get_ref<const std::string&>() != local) return {};
    Json msg = {{"type", "control_disconnect"}, {"from", std::string(local)}, {"from_key", identity.PublicKey()},
                {"to", request.at("to")}, {"to_key", request.at("to_key")},
                {"time", mobile_controller::DisplayInviteNow()}, {"nonce", request.at("nonce")},
                {"handles", request.at("handles")}};
    if (request.contains("takeover")) msg["takeover"] = request.at("takeover");
    const auto transcript = Transcript(msg);
    if (transcript.empty()) return {};
    msg["signature"] = identity.Sign(transcript);
    if (msg["signature"].get_ref<const std::string&>().size() != 128) return {};
    return msg.dump();
  } catch (...) { return {}; }
}

}  // namespace crossdesk::control_activity

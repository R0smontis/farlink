// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

namespace crossdesk::mobile_controller {

// An addressed, short-lived intent only. The receiver must independently match
// both endpoints to its current account and use normal session admission.
inline std::string DisplayInviteTranscript(const nlohmann::json& invite) {
  return nlohmann::json::array({"farlink.display-invite.v1", invite.at("from"), invite.at("to"),
      invite.at("from_key"), invite.at("to_key"), invite.at("nonce"),
      std::to_string(invite.at("time").get<int64_t>())}).dump();
}

inline int64_t DisplayInviteNow() {
  return std::chrono::duration_cast<std::chrono::seconds>(
      std::chrono::system_clock::now().time_since_epoch()).count();
}

namespace display_invite {
inline bool ValidId(std::string_view id) {
  return id.size() == 9 && std::all_of(id.begin(), id.end(), [](char c) { return c >= '0' && c <= '9'; });
}

template <size_t N>
inline bool ReadHex(const std::string& text, std::array<unsigned char, N>& out) {
  if (text.size() != 2 * N) return false;
  auto digit = [](char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  };
  for (size_t i = 0; i < N; ++i) {
    const int hi = digit(text[i * 2]);
    const int lo = digit(text[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = static_cast<unsigned char>(hi * 16 + lo);
  }
  return true;
}
}  // namespace display_invite

// Only live identity-channel events are eligible. Never consume a cached or
// freshly synchronized device list as a source of instructions.
inline std::optional<nlohmann::json> VerifiedDisplayInvite(const nlohmann::json& message,
    std::string_view own_public_key, int64_t now = DisplayInviteNow()) noexcept {
  using Json = nlohmann::json;
  try {
    Json info;
    const Json* invite = &message;
    if (message.at("type") == "account_device_updated") {
      // Older servers can only carry this via the sender's own device update.
      const auto& device = message.at("device");
      const auto& text = device.at("device_info_json").get_ref<const std::string&>();
      if (text.size() > 4096 || text.find("display_invite") == std::string::npos) return {};
      info = Json::parse(text, nullptr, false);
      if (!info.is_object() || !info.contains("display_invite")) return {};
      invite = &info.at("display_invite");
      if (invite->at("from") != device.at("device_id") ||
          invite->at("from_key") != device.at("public_key") ||
          device.at("auto_trust_enabled") != true) return {};
    }
    const auto& j = *invite;
    if (j.at("type") != "display_invite" || !j.at("time").is_number_integer()) return {};
    const int64_t issued = j.at("time").get<int64_t>();
    if (issued < now - 30 || issued > now + 5) return {};
    const auto string = [&](const char* key) -> const std::string& {
      return j.at(key).get_ref<const std::string&>();
    };
    if (string("to_key") != own_public_key || string("from_key") == own_public_key ||
        !display_invite::ValidId(string("from")) || !display_invite::ValidId(string("to")) ||
        string("from") == string("to")) return {};
    std::array<unsigned char, 32> key{}, scratch{};
    std::array<unsigned char, 64> signature{};
    if (!display_invite::ReadHex(string("from_key"), key) ||
        !display_invite::ReadHex(string("to_key"), scratch) ||
        !display_invite::ReadHex(string("nonce"), scratch) ||
        !display_invite::ReadHex(string("signature"), signature)) return {};
    const auto text = DisplayInviteTranscript(j);
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> pub(
        EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, key.data(), key.size()), EVP_PKEY_free);
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!pub || !ctx || EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, pub.get()) != 1 ||
        EVP_DigestVerify(ctx.get(), signature.data(), signature.size(),
                         reinterpret_cast<const unsigned char*>(text.data()), text.size()) != 1) return {};
    return Json{{"from", j.at("from")}, {"to", j.at("to")}, {"from_key", j.at("from_key")},
                {"to_key", j.at("to_key")}, {"nonce", j.at("nonce")}, {"time", issued}};
  } catch (...) {
    return {};
  }
}
}  // namespace crossdesk::mobile_controller

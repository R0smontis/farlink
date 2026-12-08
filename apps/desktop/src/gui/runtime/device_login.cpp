#include "runtime/device_login.h"

#include <algorithm>
#include <openssl/crypto.h>
#include <cstring>

#include "runtime/trusted_devices.h"
namespace {
void Wipe(std::string& value) {
  if (!value.empty()) OPENSSL_cleanse(value.data(), value.size());
  value.clear();
}
}  // namespace

namespace crossdesk {
DeviceLogin::~DeviceLogin() { Wipe(password_); }

int DeviceLogin::Exchange(MiniRtcSignalExchangeStage stage, const nlohmann::json& message,
    const TrustedDevices* identity, char* response, size_t capacity) {
  auto output = [&](const nlohmann::json& reply) {
    std::string text = reply.dump();
    int result = -1;
    if (!text.empty() && text.size() <= capacity) {
      std::memcpy(response, text.data(), text.size());
      result = static_cast<int>(text.size());
    }
    Wipe(text);
    return result;
  };
  if (stage == MiniRtcSignalExchangeStage::PrepareLogin) {
    phase_ = Phase::Idle;
    used_password_ = false;
    capabilities_ = {};
    Wipe(password_);
    request_ = nlohmann::json::object();
    std::string login = message.at("user_id").get<std::string>();
    if (!identity) {
      Wipe(login);
      return -1;  // Never fall back when local key storage fails.
    }
    for (auto it = message.begin(); it != message.end(); ++it) {
      if (it.key() == "user_id" || it.key() == "password" ||
          it.key() == "reconnect_token" || it.key() == "reconnect_version") {
        continue;
      }
      request_[it.key()] = it.value();
    }
    const auto at = login.find('@');
    request_["user_id"] = login.substr(0, at);
    if (at != std::string::npos) password_ = login.substr(at + 1);
    Wipe(login);
    request_["device_key"] = { {"version", 1}, {"public_key", identity->PublicKey()} };
    phase_ = Phase::AwaitingChallenge;
    const int result = output(request_);
    if (result < 0) {
      Wipe(password_);
      request_.clear();
      phase_ = Phase::Idle;
    }
    return result;
  }
  if (!Pending()) return 0;
  const auto type = message.value("type", "");
  if (type == "login_challenge") {
    if (!identity || phase_ != Phase::AwaitingChallenge ||
        message.value("device_key_version", 0) != 1 ||
        message.value("user_id", "") != request_.value("user_id", "")) {
      Wipe(password_);
      return -1;
    }
    const auto nonce = message.value("nonce", "");
    if (nonce.size() != 64 || !std::all_of(nonce.begin(), nonce.end(),
        [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })) {
      Wipe(password_);
      return -1;
    }
    const auto id = request_.value("user_id", "");
    auto reply = request_;
    used_password_ = message.value("password_required", false);
    if (used_password_) {
      if (id.empty() || id.rfind("C-", 0) == 0 || password_.empty()) {
        Wipe(password_);
        return -1;
      }
      reply["user_id"] = id + "@" + password_;
    }
    std::string transcript = nlohmann::json::array(
        {"crossdesk.device-login.v1", id, identity->PublicKey(), nonce}).dump();
    reply["device_key"]["nonce"] = nonce;
    reply["device_key"]["signature"] = identity->Sign(transcript);
    Wipe(transcript);
    phase_ = Phase::AwaitingResult;
    Wipe(password_);
    const int result = output(reply);
    if (used_password_)
      Wipe(reply["user_id"].get_ref<std::string&>());
    reply.clear();
    return result;
  }
  if (type == "login") {
    if (message.value("status", "") == "success") {
      if (phase_ != Phase::AwaitingResult ||
          message.value("device_key_version", 0) != 1) {
        Wipe(password_);
        request_.clear();
        phase_ = Phase::Idle;
        return -1;
      }
      const auto assigned = message.value("user_id", "");
      const auto expected = request_.value("user_id", "");
      if (assigned.empty() || (!expected.empty() && assigned != expected)) {
        Wipe(password_);
        request_.clear();
        phase_ = Phase::Idle;
        return -1;
      }
      capabilities_ = ParseServerCapabilities(message);
    }
    Wipe(password_);
    request_.clear();
    phase_ = Phase::Idle;
  }
  return 0;
}
}  // namespace crossdesk

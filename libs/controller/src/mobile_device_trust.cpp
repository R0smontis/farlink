#include "mobile_device_trust.h"
#include "display_invite.h"
#include "control_activity.h"

#include "minirtc.h"

#include <nlohmann/json.hpp>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/sha.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace crossdesk::mobile_controller {
// The platform must durably save the seed in its secure store before using it.
// A missing seed may be generated on first use; a malformed one must never be
// replaced automatically, since that would invalidate existing pairings.
class DeviceTrustIdentity::Impl {
 public:
  explicit Impl(std::string_view seed) {
    Require(IsHex(seed, 32));
    Secret bytes;
    for (size_t i = 0; i < bytes.value.size(); ++i)
      bytes.value[i] = (Digit(seed[2 * i]) << 4) | Digit(seed[2 * i + 1]);
    key_.reset(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr,
                                           bytes.value.data(), bytes.value.size()));
    Require(bool(key_));
    std::array<unsigned char, 32> public_key{};
    size_t size = public_key.size();
    Require(EVP_PKEY_get_raw_public_key(key_.get(), public_key.data(), &size) == 1 && size == 32);
    public_key_ = Hex(public_key.data(), public_key.size());
    std::array<unsigned char, SHA256_DIGEST_LENGTH> hash{};
    Require(SHA256(public_key.data(), public_key.size(), hash.data()) != nullptr);
    fingerprint_ = Hex(hash.data(), hash.size());
  }

  static std::string GeneratePrivateKey() {
    Key key(EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519"), EVP_PKEY_free);
    Require(bool(key));
    Secret bytes;
    size_t size = bytes.value.size();
    Require(EVP_PKEY_get_raw_private_key(key.get(), bytes.value.data(), &size) == 1 && size == 32);
    return Hex(bytes.value.data(), bytes.value.size());
  }

  std::string PairingInfo(const std::string& device_id, const std::string& name) const {
    Require(Label(device_id) && Label(name));
    return nlohmann::json{{"type", "crossdesk-pairing"}, {"version", 1},
        {"public_key", public_key_}, {"device_id", device_id}, {"name", name}}.dump();
  }

  const std::string& PublicKey() const { return public_key_; }
  const std::string& Fingerprint() const { return fingerprint_; }

  std::string SignAccountBind(std::string_view username, std::string_view device_id,
                             int64_t timestamp) const {
    auto normalized_username = TrimAscii(username);
    const auto normalized_device_id = TrimAscii(device_id);
    std::transform(normalized_username.begin(), normalized_username.end(), normalized_username.begin(),
        [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c); });
    if (normalized_username.empty() || normalized_device_id.empty())
      throw std::invalid_argument("Invalid account binding identity");
    const auto transcript = nlohmann::json::array({"farlink.account-bind.v1", normalized_username,
        normalized_device_id, public_key_, std::to_string(timestamp)}).dump();
    return nlohmann::json{{"ok", true}, {"device_id", normalized_device_id},
        {"public_key", public_key_}, {"timestamp", timestamp}, {"signature", Sign(transcript)}}.dump();
  }

  std::string ProveTrust(std::string_view nonce, const std::string& device_id,
                        const std::string& name) const {
    Require(IsHex(nonce, 32) && Label(device_id) && Label(name));
    const auto transcript = nlohmann::json::array({"crossdesk.device-trust.v1", nonce,
        public_key_, device_id, name}).dump();
    return nlohmann::json{{"type", "device_trust_proof"}, {"version", 1}, {"nonce", nonce},
        {"public_key", public_key_}, {"device_id", device_id}, {"name", name},
        {"signature", Sign(transcript)}}.dump();
  }

  // nullopt: ordinary control message; empty: unsupported/malformed challenge.
  // No peer-controlled parse or crypto exception may escape a data callback.
  std::optional<std::string> ChallengeResponse(std::string_view data,
      const std::string& device_id, const std::string& name) const noexcept {
    if (data.empty() || data.size() > 2048) return std::nullopt;
    try {
      auto message = nlohmann::json::parse(data.begin(), data.end(), nullptr, false);
      if (!message.is_object() || !message.contains("type") ||
          message["type"] != "device_trust_challenge") return std::nullopt;
      if (!message.at("version").is_number_integer() || message.at("version") != 1 ||
          !message.at("nonce").is_string()) return std::string{};
      return ProveTrust(message.at("nonce").get_ref<const std::string&>(), device_id, name);
    } catch (const std::exception&) { return std::string{}; }
  }

  std::string Sign(std::string_view transcript) const {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    std::array<unsigned char, 64> signature{};
    size_t size = signature.size();
    Require(context && EVP_DigestSignInit(context.get(), nullptr, nullptr, nullptr, key_.get()) == 1 &&
            EVP_DigestSign(context.get(), signature.data(), &size,
                reinterpret_cast<const unsigned char*>(transcript.data()), transcript.size()) == 1 && size == 64);
    return Hex(signature.data(), signature.size());
  }
 private:
  static std::string TrimAscii(std::string_view value) {
    constexpr char whitespace[] = " \t\r\n\f\v";
    const auto begin = value.find_first_not_of(whitespace);
    if (begin == std::string_view::npos) return {};
    return std::string(value.substr(begin, value.find_last_not_of(whitespace) - begin + 1));
  }
  using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
  struct Secret {
    std::array<unsigned char, 32> value{};
    ~Secret() { OPENSSL_cleanse(value.data(), value.size()); }
  };
  static void Require(bool ok) {
    if (!ok) throw std::runtime_error("Device signing identity unavailable");
  }
  static int Digit(char c) { return c <= '9' ? c - '0' : c - 'a' + 10; }
  static bool IsHex(std::string_view value, size_t bytes) {
    return value.size() == bytes * 2 && std::all_of(value.begin(), value.end(),
        [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
  }
  static std::string Hex(const unsigned char* bytes, size_t size) {
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
      result += digits[bytes[i] >> 4]; result += digits[bytes[i] & 15];
    }
    return result;
  }
  static bool Label(const std::string& value) {
    return value.size() <= 128 && std::none_of(value.begin(), value.end(),
        [](unsigned char c) { return c < 32 || c == 127; });
  }
  Key key_{nullptr, EVP_PKEY_free};
  std::string public_key_, fingerprint_;
};
DeviceTrustIdentity::DeviceTrustIdentity(std::string_view seed) : impl_(std::make_unique<Impl>(seed)) {}
DeviceTrustIdentity::~DeviceTrustIdentity() = default;
std::string DeviceTrustIdentity::GeneratePrivateKey() { return Impl::GeneratePrivateKey(); }
std::string DeviceTrustIdentity::PairingInfo(const std::string& id, const std::string& name) const {
  return impl_->PairingInfo(id, name);
}
const std::string& DeviceTrustIdentity::PublicKey() const { return impl_->PublicKey(); }
const std::string& DeviceTrustIdentity::Fingerprint() const { return impl_->Fingerprint(); }
std::string DeviceTrustIdentity::Sign(std::string_view transcript) const {
  return impl_->Sign(transcript);
}
std::string DeviceTrustIdentity::ProveTrust(std::string_view nonce, const std::string& id,
                                          const std::string& name) const {
  return impl_->ProveTrust(nonce, id, name);
}
std::string DeviceTrustIdentity::SignControlDisconnect(
    std::string_view request, std::string_view local_id) const noexcept {
  if (request.empty() || request.size() > 4096) return {};
  auto json = nlohmann::json::parse(request, nullptr, false);
  return control_activity::Disconnect(json, local_id, *this);
}

std::optional<std::string> DeviceTrustIdentity::VerifyDisplayInvite(
    std::string_view message, std::string_view local_id) const noexcept {
  try {
    if (message.empty() || message.size() > 512 * 1024) return {};
    auto envelope = nlohmann::json::parse(message.begin(), message.end(), nullptr, false);
    auto invite = VerifiedDisplayInvite(envelope, PublicKey());
    if (invite && invite->at("to").get_ref<const std::string&>() == local_id)
      return invite->dump();
  } catch (...) {}
  return {};
}

std::string DeviceTrustIdentity::SignAccountBind(std::string_view username, std::string_view device_id,
                                               int64_t timestamp) const {
  return impl_->SignAccountBind(username, device_id, timestamp);
}
std::optional<std::string> DeviceTrustIdentity::ChallengeResponse(std::string_view data,
    const std::string& id, const std::string& name) const noexcept {
  return impl_->ChallengeResponse(data, id, name);
}
std::string DeviceTrustIdentity::Advertise(std::string_view host_information) {
  auto info = nlohmann::json::parse(host_information.begin(), host_information.end());
  info["device_trust_version"] = 1;
  return info.dump();
}
void DeviceTrustIdentity::ClearSecret(std::string& value) {
  OPENSSL_cleanse(value.data(), value.size());
  value.clear();
}
bool DeviceTrustIdentity::IsChallenge(std::string_view data) noexcept {
  if (data.empty() || data.size() > 2048) return false;
  try {
    const auto message = nlohmann::json::parse(data.begin(), data.end(), nullptr, false);
    return message.is_object() && message.contains("type") && message["type"] == "device_trust_challenge";
  } catch (const std::exception&) { return false; }
}

class MobileDeviceLogin::Impl {
 public:
  ~Impl() { Finish(); }
  bool Pending() const { return phase_ != Phase::Idle; }

  int Exchange(MiniRtcSignalExchangeStage stage, std::string_view raw_message,
               const DeviceTrustIdentity* identity, char* response, size_t capacity) {
    if (stage == MiniRtcSignalExchangeStage::IncomingMessage && !Pending()) return 0;
    auto output = [&](const nlohmann::json& reply) {
      std::string text = reply.dump();
      int result = -1;
      if (response && text.size() <= capacity) {
        std::memcpy(response, text.data(), text.size());
        result = static_cast<int>(text.size());
      }
      DeviceTrustIdentity::ClearSecret(text);
      return result;
    };
    if (stage == MiniRtcSignalExchangeStage::PrepareLogin) Finish();
    try {
      auto message = nlohmann::json::parse(raw_message.begin(), raw_message.end());
      LoginGuard message_guard{message};
      if (!message.is_object()) return Fail();
      if (stage == MiniRtcSignalExchangeStage::PrepareLogin) {
        if (!identity) return Fail();  // Never fall back when secure key storage fails.
        const auto& login = message.at("user_id").get_ref<const std::string&>();
        for (auto it = message.begin(); it != message.end(); ++it) {
          if (it.key() != "user_id" && it.key() != "password" &&
              it.key() != "reconnect_token" && it.key() != "reconnect_version")
            request_[it.key()] = it.value();
        }
        const auto at = login.find('@');
        request_["user_id"] = login.substr(0, at);
        if (at != std::string::npos) password_ = login.substr(at + 1);
        request_["device_key"] = {{"version", 1}, {"public_key", identity->PublicKey()}};
        phase_ = Phase::AwaitingChallenge;
        const int result = output(request_);
        return result < 0 ? Fail() : result;
      }
      const auto type = message.value("type", "");
      if (type == "login_challenge") {
        if (!identity || phase_ != Phase::AwaitingChallenge ||
            message.value("device_key_version", 0) != 1 ||
            message.value("user_id", "") != request_.value("user_id", "")) return Fail();
        const auto nonce = message.value("nonce", "");
        if (nonce.size() != 64 || !std::all_of(nonce.begin(), nonce.end(),
            [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
          return Fail();
        const auto id = request_.value("user_id", "");
        auto reply = request_;
        LoginGuard reply_guard{reply};
        if (message.value("password_required", false)) {
          if (id.empty() || id.rfind("C-", 0) == 0 || password_.empty()) return Fail();
          reply["user_id"] = id + "@" + password_;
        }
        std::string transcript = nlohmann::json::array(
            {"crossdesk.device-login.v1", id, identity->PublicKey(), nonce}).dump();
        reply["device_key"]["nonce"] = nonce;
        reply["device_key"]["signature"] = identity->Sign(transcript);
        DeviceTrustIdentity::ClearSecret(transcript);
        DeviceTrustIdentity::ClearSecret(password_);
        phase_ = Phase::AwaitingResult;
        const int result = output(reply);
        return result < 0 ? Fail() : result;
      }
      if (type == "login") {
        if (message.value("status", "") == "success") {
          if (phase_ != Phase::AwaitingResult || message.value("device_key_version", 0) != 1)
            return Fail();
          const auto assigned = message.value("user_id", "");
          const auto expected = request_.value("user_id", "");
          if (assigned.empty() || (!expected.empty() && assigned != expected &&
                                  assigned.rfind(expected + "@", 0) != 0)) return Fail();
        }
        Finish();
      }
      return 0;
    } catch (const std::exception&) {
      return Fail();
    }
  }

 private:
  struct LoginGuard {
    nlohmann::json& message;
    ~LoginGuard() {
      const auto id = message.find("user_id");
      if (id != message.end() && id->is_string())
        DeviceTrustIdentity::ClearSecret(id->get_ref<std::string&>());
    }
  };
  enum class Phase { Idle, AwaitingChallenge, AwaitingResult };
  void Finish() {
    DeviceTrustIdentity::ClearSecret(password_);
    request_.clear();
    phase_ = Phase::Idle;
  }
  int Fail() {
    Finish();
    return -1;
  }
  Phase phase_ = Phase::Idle;
  nlohmann::json request_ = nlohmann::json::object();
  std::string password_;
};
MobileDeviceLogin::MobileDeviceLogin() : impl_(std::make_unique<Impl>()) {}
MobileDeviceLogin::~MobileDeviceLogin() = default;
int MobileDeviceLogin::Exchange(MiniRtcSignalExchangeStage stage, std::string_view message,
                               const DeviceTrustIdentity* identity, char* response, size_t capacity) {
  return impl_->Exchange(stage, message, identity, response, capacity);
}
bool MobileDeviceLogin::Pending() const { return impl_->Pending(); }
}  // namespace crossdesk::mobile_controller

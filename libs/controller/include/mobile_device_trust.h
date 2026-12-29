/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-13
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _MOBILE_DEVICE_TRUST_H_
#define _MOBILE_DEVICE_TRUST_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

enum class MiniRtcSignalExchangeStage;

namespace crossdesk::mobile_controller {
// The platform must durably save the seed in its secure store before using it.
// Existing invalid/unavailable identities must never be replaced automatically.
class DeviceTrustIdentity {
 public:
  explicit DeviceTrustIdentity(std::string_view seed);
  ~DeviceTrustIdentity();
  static std::string GeneratePrivateKey();
  static void ClearSecret(std::string& value);
  static std::string Advertise(std::string_view host_information);
  static bool IsChallenge(std::string_view data) noexcept;
  std::string PairingInfo(const std::string& device_id, const std::string& name) const;
  const std::string& PublicKey() const;
  const std::string& Fingerprint() const;
  std::string Sign(std::string_view transcript) const;
  // Keep JSON and OpenSSL implementation details out of the iOS bridge.
  std::optional<std::string> VerifyDisplayInvite(std::string_view message,
      std::string_view local_id) const noexcept;
  std::string ProveTrust(std::string_view nonce, const std::string& device_id,
                        const std::string& name) const;
  std::string SignControlDisconnect(std::string_view request, std::string_view local_id) const noexcept;
  // Compact JSON proof using this identity and the canonical account-bind transcript.
  std::string SignAccountBind(std::string_view username, std::string_view device_id,
                             int64_t timestamp) const;
  // nullopt: ordinary control message; empty: unsupported/malformed challenge.
  std::optional<std::string> ChallengeResponse(std::string_view data,
      const std::string& device_id, const std::string& name) const noexcept;
 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

// One exchange per signaling peer; callbacks run on that peer's signaling thread.
class MobileDeviceLogin {
 public:
  MobileDeviceLogin();
  ~MobileDeviceLogin();
  int Exchange(MiniRtcSignalExchangeStage stage, std::string_view raw_message,
               const DeviceTrustIdentity* identity, char* response, size_t capacity);
  bool Pending() const;

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};
}  // namespace crossdesk::mobile_controller

#endif

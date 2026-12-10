/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _TRUSTED_DEVICES_H_
#define _TRUSTED_DEVICES_H_

#include <openssl/evp.h>

#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace crossdesk {

class TrustedDevices {
 public:
  enum class Source { Manual, Account };
  struct Device {
    std::string public_key, name, device_id;
    Source source = Source::Manual;
    bool operator==(const Device& other) const {
      return public_key == other.public_key && name == other.name &&
             device_id == other.device_id && source == other.source;
    }
  };
  enum class ProofFailure {
    None,
    Malformed,
    UnsupportedVersion,
    NonceMismatch,
    InvalidSignature,
    CryptoUnavailable
  };

  TrustedDevices(const std::filesystem::path& directory,
                 const std::filesystem::path& cache,
                 bool require_existing = false);
  std::string Fingerprint() const;
  const std::string& PublicKey() const { return public_key_; }
  // Callers supply a canonical, purpose-specific transcript.
  std::string Sign(std::string_view transcript) const;
  // Verify an arbitrary, domain-separated transcript against a known Ed25519
  // public key. Returns false for malformed keys/signatures or crypto errors;
  // never throws on untrusted input.
  static bool VerifySignature(const std::string& public_key,
                              std::string_view transcript,
                              const std::string& signature);
  static std::string Fingerprint(const std::string& public_key);
  static std::string Nonce();
  nlohmann::json Prove(const std::string& nonce,
                       const std::string& device_id, const std::string& name) const;
  static std::optional<Device> Verify(const nlohmann::json& proof,
      const std::string& nonce, ProofFailure* failure = nullptr);
  // Stable diagnostic codes contain no peer-supplied data or key material.
  static const char* ProofFailureReason(ProofFailure failure);
  static constexpr size_t kMaxPairingInfoSize = 2048;
  std::string PairingInfo(const std::string& device_id, const std::string& name) const;
  static std::optional<Device> ParsePairingInfo(std::string_view text);
  std::optional<Source> SourceOf(const std::string& verified_key) const;
  bool Contains(const std::string& public_key,
                bool allow_account_trust = false) const;
  std::vector<Device> List() const;
  // Call only after a local add action for a verified peer or valid pairing info.
  void Add(const Device& device);
  void Remove(const std::string& public_key);
  // Account Auto-Mesh helpers: strictly isolated to Source::Account entries.
  // Manual pairings are never modified or removed by account sync or sign-out.
  bool ReconcileAccountDevices(const std::vector<Device>& account_devices);
  // Replace a complete snapshot from the authenticated machine host.
  // Validation and persistence finish before the in-memory list changes.
  void Replace(const std::vector<Device>& devices);
  // A legacy host omitted source. Only reuse provenance already known locally.
  std::optional<Device> ReadHostTrustEntry(const nlohmann::json& entry) const;
 private:
  void Save(const std::map<std::string, Device>& devices,
            const std::set<std::string>& denied_account_keys) const;
  std::filesystem::path path_;
  std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key_{nullptr, EVP_PKEY_free};
  std::string public_key_;
  mutable std::mutex mutex_;
  std::map<std::string, Device> devices_;
  std::set<std::string> denied_account_keys_;
};

// A connection has already passed transport authentication. Only latch an
// account grant when device trust was actually needed to admit it, not when
// an independently authorized controller sends an optional identity proof.
class ControllerAdmission {
 public:
  bool Allows(bool trusted_only, bool allow_account,
              std::optional<TrustedDevices::Source> verified_source) {
    if (verified_source == TrustedDevices::Source::Manual) {
      used_account_grant_ = false;
      return true;
    }
    if (!trusted_only && !used_account_grant_) return true;
    if (!allow_account || verified_source != TrustedDevices::Source::Account) return false;
    used_account_grant_ = true;
    return true;
  }
 private:
  bool used_account_grant_ = false;
};

}  // namespace crossdesk

#endif

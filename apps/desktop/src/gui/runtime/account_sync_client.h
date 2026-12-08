/*
 * Copyright (c) 2026 Farlink Contributors
 */

#ifndef _ACCOUNT_SYNC_CLIENT_H_
#define _ACCOUNT_SYNC_CLIENT_H_

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "runtime/account_sync_types.h"

namespace crossdesk {

struct AccountEndpoint {
  std::string host;
  int port = 9099;
  std::string ca_cert_path;
  bool use_tls = true;
  int timeout_seconds = 10;

  bool Valid() const { return !host.empty() && port > 0 && port <= 65535; }
};

struct AccountApiError {
  int http_status = 0;
  std::string code;
  std::string message;
  int retry_after = 0;
  bool totp_required = false;

  bool Ok() const { return http_status >= 200 && http_status < 300; }
};

struct AccountLoginParams {
  std::string username;
  std::string password;
  std::string totp_code;
  std::string device_id;
  std::string public_key;
  std::string host_name;
  std::string platform;
  bool auto_trust_enabled = true;
  // Signer returning lowercase hex Ed25519 signature over canonical transcript.
  std::function<std::string(std::string_view)> sign_transcript;
};

struct AccountDevicePatch {
  std::optional<std::string> alias;
  std::optional<std::vector<std::string>> groups;
  std::optional<std::string> host_name;
  std::optional<std::string> platform;
  std::optional<bool> auto_trust_enabled;
};

struct AccountTotpSetup {
  std::string secret;
  std::string otpauth_uri;
};

struct AccountDevicesResult {
  AccountApiError error;
  std::vector<AccountDevice> devices;
};

struct AccountGroupsResult {
  AccountApiError error;
  std::vector<AccountGroup> groups;
};

struct AccountSessionResult {
  AccountApiError error;
  AccountSession session;
};

struct AccountTotpResult {
  AccountApiError error;
  AccountTotpSetup setup;
};

struct AccountSingleDeviceResult {
  AccountApiError error;
  AccountDevice device;
};

struct AccountSingleGroupResult {
  AccountApiError error;
  AccountGroup group;
};

// Synchronous HTTPS client for farlink-server /api/v1/* endpoints.
// Callers invoke methods from background worker threads, never on the UI thread.
class AccountSyncClient {
 public:
  static AccountApiError Register(const AccountEndpoint& endpoint,
                                  const std::string& invite_code,
                                  const std::string& username,
                                  const std::string& password);

  static AccountSessionResult Login(const AccountEndpoint& endpoint,
                                    const AccountLoginParams& params);

  static AccountSessionResult Refresh(const AccountEndpoint& endpoint,
                                      const AccountSession& current);

  static AccountApiError Logout(const AccountEndpoint& endpoint,
                                const std::string& access_token,
                                bool unbind_device = true);

  static AccountDevicesResult ListDevices(const AccountEndpoint& endpoint,
                                          const std::string& access_token);

  static AccountDevicesResult GetTrustMesh(const AccountEndpoint& endpoint,
                                           const std::string& access_token);

  static AccountSingleDeviceResult UpdateDevice(
      const AccountEndpoint& endpoint, const std::string& access_token,
      const std::string& device_id, const AccountDevicePatch& patch);

  static AccountApiError RevokeDevice(const AccountEndpoint& endpoint,
                                      const std::string& access_token,
                                      const std::string& device_id);

  static AccountGroupsResult ListGroups(const AccountEndpoint& endpoint,
                                        const std::string& access_token);

  static AccountSingleGroupResult CreateGroup(const AccountEndpoint& endpoint,
                                              const std::string& access_token,
                                              const std::string& name,
                                              int sort_order = 0);

  static AccountSingleGroupResult UpdateGroup(const AccountEndpoint& endpoint,
                                              const std::string& access_token,
                                              const std::string& group_id,
                                              const std::string& name,
                                              int sort_order = 0);

  static AccountApiError DeleteGroup(const AccountEndpoint& endpoint,
                                     const std::string& access_token,
                                     const std::string& group_id);

  static AccountTotpResult SetupTotp(const AccountEndpoint& endpoint,
                                     const std::string& access_token);

  static AccountApiError ConfirmTotp(const AccountEndpoint& endpoint,
                                     const std::string& access_token,
                                     const std::string& code);

  static AccountApiError DisableTotp(const AccountEndpoint& endpoint,
                                     const std::string& access_token,
                                     const std::string& code);
};

}  // namespace crossdesk

#endif

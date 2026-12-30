/*
 * Copyright (c) 2026 Farlink Contributors
 */

#include "runtime/account_sync_client.h"

#include "direct_route.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <utility>

#include <minirtc.h>
#include <nlohmann/json.hpp>

#include <httplib.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#if defined(__linux__)
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <pthread.h>
#endif

namespace crossdesk {
namespace {

constexpr size_t kMaxApiResponseBytes = 2 * 1024 * 1024;

struct RawHttpResponse {
  int status = 0;
  std::string body;
  std::string transport_error;
  bool is_tls_error = false;
};

bool ApiAuthority(const AccountEndpoint& endpoint, MiniRtcSignalServerAddress& address) {
  if (MiniRtcParseSignalServerAddress(endpoint.host.data(), endpoint.host.size(), &address) != 0) return false;
  if (!address.port) address.port = endpoint.port;
  return address.port > 0 && address.port <= 65535;
}

std::string UrlEncodeSegment(std::string_view seg) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(seg.size());
  for (unsigned char c : seg) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[(c >> 4) & 0x0F]);
      out.push_back(kHex[c & 0x0F]);
    }
  }
  return out;
}

#if defined(__linux__)
// OpenSSL's socket BIO cannot request MSG_NOSIGNAL. Block SIGPIPE only on this
// worker thread, consume a newly generated one, then restore the caller's mask.
class ScopedSigpipeBlock {
 public:
  ScopedSigpipeBlock() {
    sigemptyset(&blocked_);
    sigaddset(&blocked_, SIGPIPE);
    active_ = pthread_sigmask(SIG_BLOCK, &blocked_, &previous_) == 0 &&
              sigismember(&previous_, SIGPIPE) == 0;
    sigset_t pending;
    pending_ = sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1;
  }
  ~ScopedSigpipeBlock() {
    if (!active_) return;
    if (!pending_) {
      const timespec no_wait{};
      while (sigtimedwait(&blocked_, nullptr, &no_wait) < 0 && errno == EINTR) {}
    }
    pthread_sigmask(SIG_SETMASK, &previous_, nullptr);
  }
 private:
  sigset_t blocked_{};
  sigset_t previous_{};
  bool active_ = false;
  bool pending_ = false;
};
#endif

int RecordCertificateVerification(int verified, X509_STORE_CTX* store) {
  if (!verified) {
    auto* ssl = static_cast<SSL*>(X509_STORE_CTX_get_ex_data(
        store, SSL_get_ex_data_X509_STORE_CTX_idx()));
    auto* error = static_cast<long*>(SSL_CTX_get_app_data(SSL_get_SSL_CTX(ssl)));
    if (*error == X509_V_OK) *error = X509_STORE_CTX_get_error(store);
  }
  return verified;
}

RawHttpResponse PerformHttpRequest(const AccountEndpoint& endpoint,
                                   const std::string& method,
                                   const std::string& path,
                                   const std::string& bearer_token,
                                   const std::string& json_body) {
  RawHttpResponse resp;
  MiniRtcSignalServerAddress address{};
  if (!ApiAuthority(endpoint, address)) {
    resp.transport_error = "invalid_endpoint";
    return resp;
  }
  std::string host = address.host;
  if (host.front() == '[') host = host.substr(1, host.size() - 2);
  long verify_error = X509_V_OK;
#if defined(__linux__)
  ScopedSigpipeBlock sigpipe_block;
#endif
  httplib::SSLClient client(host, address.port);
  if (endpoint.bypass_tunnels) {
    client.set_socket_policy([interfaces = minirtc::route::Enumerate()](
        socket_t fd, const sockaddr* target, size_t length) {
      return minirtc::route::PrepareTcp(interfaces, fd, target, length);
    });
  }
#ifdef SO_NOSIGPIPE
  client.set_socket_options([](socket_t socket) {
    const int enabled = 1;
    setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled));
  });
#endif
  auto* ctx = client.ssl_context();
  if (!ctx || MiniRtcConfigureTlsContext(ctx, endpoint.ca_cert_path.c_str()) != 0) {
    resp.is_tls_error = true;
    const auto error = ERR_get_error();
    resp.transport_error = error ? ERR_error_string(error, nullptr)
                                 : "TLS trust store configuration failed";
    return resp;
  }

  // httplib 0.26 otherwise replaces SSL_VERIFY_PEER with SSL_VERIFY_NONE and
  // performs its own post-handshake checks. Keep verification in OpenSSL so
  // every platform uses exactly MiniRTC's system + custom trust policy.
  client.enable_server_certificate_verification(false);
  SSL_CTX_set_app_data(ctx, &verify_error);
  SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, RecordCertificateVerification);
  auto* param = SSL_CTX_get0_param(ctx);
  X509_VERIFY_PARAM_set_hostflags(param, X509_CHECK_FLAG_NEVER_CHECK_SUBJECT |
                                           X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
  unsigned char ip_bytes[16];
  const bool is_ip = inet_pton(AF_INET, host.c_str(), ip_bytes) == 1 ||
                     inet_pton(AF_INET6, host.c_str(), ip_bytes) == 1;
  const bool name_configured = is_ip
      ? X509_VERIFY_PARAM_set1_ip_asc(param, host.c_str()) == 1
      : X509_VERIFY_PARAM_set1_host(param, host.c_str(), host.size()) == 1;
  if (!name_configured) {
    resp.transport_error = "invalid_endpoint";
    return resp;
  }
  // SSLClient sets DNS-only SNI before SSL_connect. The context's hostname/IP
  // verification parameters are inherited by the individual SSL connection.
  const int timeout = (std::max)(1, endpoint.timeout_seconds);
  client.set_connection_timeout(timeout);
  client.set_read_timeout(timeout);
  client.set_write_timeout(timeout);
  client.set_max_timeout(std::chrono::seconds(timeout));
  client.set_follow_location(false);  // Never forward bearer tokens elsewhere.
  client.set_keep_alive(false);

  httplib::Request request;
  request.method = method;
  request.path = path;
  request.body = json_body;
  request.set_header("Accept", "application/json");
  request.set_header("Content-Type", "application/json");
  if (!bearer_token.empty()) request.set_header("Authorization", "Bearer " + bearer_token);
  request.start_time_ = std::chrono::steady_clock::now();
  bool too_large = false;
  request.response_handler = [&](const httplib::Response& response) {
    too_large = response.get_header_value_u64("Content-Length") > kMaxApiResponseBytes;
    return !too_large;
  };
  // Stream instead of allowing httplib to buffer an unbounded response. This
  // applies to both Content-Length and decoded chunked/compressed bodies.
  request.content_receiver = [&](const char* data, size_t size, size_t, size_t) {
    if (size > kMaxApiResponseBytes - resp.body.size()) {
      too_large = true;
      return false;
    }
    resp.body.append(data, size);
    return true;
  };
  httplib::Response response;
  httplib::Error error = httplib::Error::Success;
  if (!client.send(request, response, error)) {
    if (verify_error == X509_V_OK) verify_error = client.get_openssl_verify_result();
    resp.is_tls_error = verify_error != X509_V_OK;
    resp.transport_error = resp.is_tls_error
        ? X509_verify_cert_error_string(verify_error)
        : too_large ? "response_too_large" : httplib::to_string(error);
    resp.body.clear();
    return resp;
  }
  resp.status = response.status;
  return resp;
}

AccountApiError ParseApiResponse(const RawHttpResponse& raw,
                                 nlohmann::json* parsed_out) {
  AccountApiError err;
  err.http_status = raw.status;
  if (!raw.transport_error.empty()) {
    err.code = raw.is_tls_error ? "tls_cert_error" : "network_error";
    err.is_tls_error = raw.is_tls_error;
    err.message = raw.transport_error;
    return err;
  }
  if (!raw.body.empty()) {
    auto j = nlohmann::json::parse(raw.body, nullptr, false);
    if (!j.is_discarded()) {
      if (j.is_object()) {
        if (j.contains("error") && j["error"].is_string()) {
          err.code = j["error"].get<std::string>();
        }
        if (j.contains("message") && j["message"].is_string()) {
          err.message = j["message"].get<std::string>();
        }
        err.retry_after = JsonInt(j, "retry_after", 0);
        err.totp_required = JsonBool(j, "totp_required", false);
      }
      if (parsed_out) *parsed_out = std::move(j);
    }
  }
  if (!err.Ok() && err.code.empty()) {
    err.code = "http_" + std::to_string(err.http_status);
  }
  return err;
}

}  // namespace

AccountApiError AccountSyncClient::Register(const AccountEndpoint& endpoint,
                                            const std::string& invite_code,
                                            const std::string& username,
                                            const std::string& password) {
  const nlohmann::json body = {
      {"invite_code", TrimAscii(invite_code)},
      {"username", TrimAscii(username)},
      {"password", password},
  };
  const auto raw =
      PerformHttpRequest(endpoint, "POST", "/api/v1/auth/register", "", body.dump());
  return ParseApiResponse(raw, nullptr);
}

AccountSessionResult AccountSyncClient::Login(const AccountEndpoint& endpoint,
                                              const AccountLoginParams& params) {
  AccountSessionResult out;
  const std::string trimmed_username = TrimAscii(params.username);
  nlohmann::json body = {
      {"username", trimmed_username},
      {"password", params.password},
  };
  if (!params.totp_code.empty()) {
    body["totp_code"] = params.totp_code;
  }
  if (!params.device_id.empty() && !params.public_key.empty() &&
      params.sign_transcript) {
    const int64_t ts = std::chrono::duration_cast<std::chrono::seconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    const std::string transcript = BuildAccountBindTranscript(
        trimmed_username, params.device_id, params.public_key, ts);
    std::string sig;
    try {
      sig = params.sign_transcript(transcript);
    } catch (const std::runtime_error&) {
      out.error.code = "sign_failed";
      out.error.message = "device signing key unavailable";
      return out;
    }
    if (sig.empty()) {
      out.error.code = "sign_failed";
      out.error.message = "failed to sign device bind transcript";
      return out;
    }
    body["device"] = {
        {"device_id", params.device_id},
        {"public_key", LowerAscii(params.public_key)},
        {"host_name", AccountHostName(params.host_name)},
        {"platform", params.platform},
        {"timestamp", ts},
        {"signature", sig},
        {"auto_trust_enabled", params.auto_trust_enabled},
    };
    if (!params.wake_mac.empty()) body["device"]["wake_mac"] = params.wake_mac;
  }

  nlohmann::json parsed;
  const auto raw =
      PerformHttpRequest(endpoint, "POST", "/api/v1/auth/login", "", body.dump());
  out.error = ParseApiResponse(raw, &parsed);
  if (!out.error.Ok() || !parsed.is_object()) return out;

  out.session.server_host = endpoint.host;
  out.session.server_port = endpoint.port;
  out.session.access_token = JsonString(parsed, "access_token");
  out.session.refresh_token = JsonString(parsed, "refresh_token");
  out.session.access_expires_at = JsonInt64(parsed, "access_expires_at", 0);
  out.session.refresh_expires_at = JsonInt64(parsed, "refresh_expires_at", 0);
  out.session.bound_device_id = params.device_id;
  if (parsed.contains("user") && parsed["user"].is_object()) {
    const auto& u = parsed["user"];
    out.session.username = JsonString(u, "username", trimmed_username);
    std::string role = JsonString(u, "role");
    if (role.empty()) {
      role = JsonBool(u, "is_admin", false) ? "admin" : "user";
    }
    out.session.role = std::move(role);
    out.session.totp_enabled = JsonBool(u, "totp_enabled", false);
  } else {
    out.session.username = trimmed_username;
    out.session.role = "user";
  }
  return out;
}

AccountSessionResult AccountSyncClient::Refresh(const AccountEndpoint& endpoint,
                                                const AccountSession& current) {
  AccountSessionResult out;
  out.session = current;
  const nlohmann::json body = {{"refresh_token", current.refresh_token}};
  nlohmann::json parsed;
  const auto raw =
      PerformHttpRequest(endpoint, "POST", "/api/v1/auth/refresh", "", body.dump());
  out.error = ParseApiResponse(raw, &parsed);
  if (!out.error.Ok() || !parsed.is_object()) return out;

  out.session.access_token = JsonString(parsed, "access_token");
  out.session.refresh_token = JsonString(parsed, "refresh_token");
  out.session.access_expires_at = JsonInt64(parsed, "access_expires_at", 0);
  out.session.refresh_expires_at = JsonInt64(parsed, "refresh_expires_at", 0);
  return out;
}

AccountApiError AccountSyncClient::Logout(const AccountEndpoint& endpoint,
                                          const AccountSession& session) {
  const auto unbind = [&](const std::string& access) {
    return ParseApiResponse(PerformHttpRequest(endpoint, "POST", "/api/v1/auth/logout", access,
                                               R"({"unbind_device":true})"), nullptr);
  };
  auto result = unbind(session.access_token);
  if (result.http_status != 401 || session.refresh_token.empty()) return result;
  auto refreshed = Refresh(endpoint, session);
  if (!refreshed.error.Ok()) return refreshed.error;
  return unbind(refreshed.session.access_token);
}

AccountApiError AccountSyncClient::UpdateControlPolicy(const AccountEndpoint& endpoint,
    const std::string& token, const AccountControlPolicy& change) {
  nlohmann::json parsed;
  const auto raw = PerformHttpRequest(endpoint, "PUT", "/api/v1/account/control-policy",
                                      token, change.ToJson().dump());
  auto error = ParseApiResponse(raw, &parsed);
  if (error.Ok()) {
    const auto confirmed = AccountControlPolicy::Parse(parsed);
    if (confirmed.revision != change.revision + 1 ||
        confirmed.allow_multi_control != change.allow_multi_control) {
      error.http_status = 0;
      error.code = "invalid_control_policy";
    }
  }
  return error;
}

AccountDevicesResult AccountSyncClient::ListDevices(
    const AccountEndpoint& endpoint, const std::string& access_token) {
  AccountDevicesResult out;
  nlohmann::json parsed;
  const auto raw =
      PerformHttpRequest(endpoint, "GET", "/api/v1/devices", access_token, "");
  out.error = ParseApiResponse(raw, &parsed);
  if (!out.error.Ok()) return out;
  if (!parsed.is_object() || !parsed.contains("devices") || !parsed["devices"].is_array()) {
    out.error.http_status = 0;
    out.error.code = "invalid_account_device_list";
    return out;
  }
  if (parsed.contains("control_policy"))
    out.control_policy = AccountControlPolicy::Parse(parsed.at("control_policy"));
  out.devices.reserve(parsed["devices"].size());
  for (const auto& item : parsed["devices"]) {
    // An older server may echo an update event but silently ignore wake_mac.
    // Do not cause an endless resync by PUTting an unsupported field.
    if (!out.supports_wake_mac) out.supports_wake_mac = item.contains("wake_mac");
    auto d = AccountDeviceFromJson(item);
    if (!d.device_id.empty()) out.devices.push_back(std::move(d));
  }
  if (const auto status = ParseAccountRouterStatus(parsed)) {
    out.router_state = *status;
  } else if (!out.devices.empty()) {
    // Earlier servers report presence only in the router list. A failure of
    // this optional request must not discard a verified device roster.
    const auto routers = PerformHttpRequest(endpoint, "GET", "/api/v1/routers", access_token, "");
    nlohmann::json list;
    if (ParseApiResponse(routers, &list).Ok()) {
      out.router_state = ParseAccountRouterStatus(list).value_or(AccountSnapshot{});
    }
  }
  return out;
}

AccountRouterWakeResult AccountSyncClient::WakeDeviceViaRouter(
    const AccountEndpoint& endpoint, const std::string& access_token,
    const std::string& mac, const std::string& device_id) {
  AccountRouterWakeResult out;
  nlohmann::json body = nlohmann::json::object();
  if (!mac.empty()) body["mac"] = mac;
  if (!device_id.empty()) body["device_id"] = device_id;
  if (body.empty()) {
    out.error.code = "missing_wake_target";
    return out;
  }
  nlohmann::json parsed;
  const auto raw = PerformHttpRequest(endpoint, "POST", "/api/v1/routers/wake",
                                      access_token, body.dump());
  out.error = ParseApiResponse(raw, &parsed);
  if (!out.error.Ok()) return out;
  if (JsonString(parsed, "status") != "sent" || JsonInt(parsed, "packets_sent") < 1) {
    out.error.http_status = 0;
    out.error.code = "invalid_wake_acknowledgement";
    return out;
  }
  out.router_name = JsonString(parsed, "router_name");
  return out;
}

AccountDevicesResult AccountSyncClient::GetTrustMesh(
    const AccountEndpoint& endpoint, const std::string& access_token) {
  AccountDevicesResult out;
  nlohmann::json parsed;
  const auto raw = PerformHttpRequest(endpoint, "GET", "/api/v1/devices/trust-mesh",
                                      access_token, "");
  out.error = ParseApiResponse(raw, &parsed);
  if (!out.error.Ok() || !parsed.is_object()) return out;
  if (parsed.contains("peers") && parsed["peers"].is_array()) {
    for (const auto& item : parsed["peers"]) {
      auto d = AccountDeviceFromJson(item);
      if (!d.device_id.empty() && !d.public_key.empty()) {
        out.devices.push_back(std::move(d));
      }
    }
  }
  return out;
}

AccountSingleDeviceResult AccountSyncClient::UpdateDevice(
    const AccountEndpoint& endpoint, const std::string& access_token,
    const std::string& device_id, const AccountDevicePatch& patch) {
  AccountSingleDeviceResult out;
  nlohmann::json body = nlohmann::json::object();
  if (patch.alias.has_value()) body["alias"] = *patch.alias;
  if (patch.groups.has_value()) body["groups"] = *patch.groups;
  if (patch.host_name.has_value()) body["host_name"] = *patch.host_name;
  if (patch.wake_mac && !patch.wake_mac->empty()) body["wake_mac"] = *patch.wake_mac;
  if (patch.quick_launch_json.has_value()) {
    body["quick_launch_json"] = *patch.quick_launch_json;
  }
  if (patch.device_info_json.has_value()) {
    body["device_info_json"] = *patch.device_info_json;
  }
  if (patch.platform.has_value()) body["platform"] = *patch.platform;
  if (patch.auto_trust_enabled.has_value()) {
    body["auto_trust_enabled"] = *patch.auto_trust_enabled;
  }
  nlohmann::json parsed;
  const auto raw = PerformHttpRequest(
      endpoint, "PUT", "/api/v1/devices/" + UrlEncodeSegment(device_id),
      access_token, body.dump());
  out.error = ParseApiResponse(raw, &parsed);
  if (!out.error.Ok()) return out;
  if (parsed.contains("device")) out.device = AccountDeviceFromJson(parsed["device"]);
  if (out.device.device_id.empty() || out.device.device_id != device_id) {
    out.error.http_status = 0;
    out.error.code = "invalid_account_device";
  }
  return out;
}

AccountApiError AccountSyncClient::RevokeDevice(const AccountEndpoint& endpoint,
                                                const std::string& access_token,
                                                const std::string& device_id) {
  const auto raw = PerformHttpRequest(
      endpoint, "DELETE", "/api/v1/devices/" + UrlEncodeSegment(device_id),
      access_token, "");
  return ParseApiResponse(raw, nullptr);
}

AccountGroupsResult AccountSyncClient::ListGroups(
    const AccountEndpoint& endpoint, const std::string& access_token) {
  AccountGroupsResult out;
  nlohmann::json parsed;
  const auto raw =
      PerformHttpRequest(endpoint, "GET", "/api/v1/groups", access_token, "");
  out.error = ParseApiResponse(raw, &parsed);
  if (!out.error.Ok() || !parsed.is_object()) return out;
  if (parsed.contains("groups") && parsed["groups"].is_array()) {
    for (const auto& item : parsed["groups"]) {
      auto g = AccountGroupFromJson(item);
      if (!g.id.empty()) out.groups.push_back(std::move(g));
    }
  }
  return out;
}

AccountSingleGroupResult AccountSyncClient::CreateGroup(
    const AccountEndpoint& endpoint, const std::string& access_token,
    const std::string& name, int sort_order) {
  AccountSingleGroupResult out;
  const nlohmann::json body = {{"name", name}, {"sort_order", sort_order}};
  nlohmann::json parsed;
  const auto raw = PerformHttpRequest(endpoint, "POST", "/api/v1/groups",
                                      access_token, body.dump());
  out.error = ParseApiResponse(raw, &parsed);
  if (!out.error.Ok() || !parsed.is_object()) return out;
  if (parsed.contains("group") && parsed["group"].is_object()) {
    out.group = AccountGroupFromJson(parsed["group"]);
  }
  return out;
}

AccountSingleGroupResult AccountSyncClient::UpdateGroup(
    const AccountEndpoint& endpoint, const std::string& access_token,
    const std::string& group_id, const std::string& name, int sort_order) {
  AccountSingleGroupResult out;
  const nlohmann::json body = {{"name", name}, {"sort_order", sort_order}};
  nlohmann::json parsed;
  const auto raw = PerformHttpRequest(
      endpoint, "PUT", "/api/v1/groups/" + UrlEncodeSegment(group_id),
      access_token, body.dump());
  out.error = ParseApiResponse(raw, &parsed);
  if (!out.error.Ok() || !parsed.is_object()) return out;
  if (parsed.contains("group") && parsed["group"].is_object()) {
    out.group = AccountGroupFromJson(parsed["group"]);
  }
  return out;
}

AccountApiError AccountSyncClient::DeleteGroup(const AccountEndpoint& endpoint,
                                               const std::string& access_token,
                                               const std::string& group_id) {
  const auto raw = PerformHttpRequest(
      endpoint, "DELETE", "/api/v1/groups/" + UrlEncodeSegment(group_id),
      access_token, "");
  return ParseApiResponse(raw, nullptr);
}

AccountTotpResult AccountSyncClient::SetupTotp(const AccountEndpoint& endpoint,
                                               const std::string& access_token) {
  AccountTotpResult out;
  nlohmann::json parsed;
  const auto raw = PerformHttpRequest(endpoint, "POST", "/api/v1/auth/totp/setup",
                                      access_token, "{}");
  out.error = ParseApiResponse(raw, &parsed);
  if (!out.error.Ok() || !parsed.is_object()) return out;
  out.setup.secret = JsonString(parsed, "secret");
  out.setup.otpauth_uri = JsonString(parsed, "otpauth_uri");
  return out;
}

AccountApiError AccountSyncClient::ConfirmTotp(const AccountEndpoint& endpoint,
                                               const std::string& access_token,
                                               const std::string& code) {
  const nlohmann::json body = {{"code", code}};
  const auto raw = PerformHttpRequest(endpoint, "POST", "/api/v1/auth/totp/confirm",
                                      access_token, body.dump());
  return ParseApiResponse(raw, nullptr);
}

AccountApiError AccountSyncClient::DisableTotp(const AccountEndpoint& endpoint,
                                               const std::string& access_token,
                                               const std::string& code) {
  const nlohmann::json body = {{"code", code}};
  const auto raw = PerformHttpRequest(endpoint, "POST", "/api/v1/auth/totp/disable",
                                      access_token, body.dump());
  return ParseApiResponse(raw, nullptr);
}

}  // namespace crossdesk

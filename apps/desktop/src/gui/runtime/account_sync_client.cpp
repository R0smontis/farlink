/*
 * Copyright (c) 2026 Farlink Contributors
 */

#include "runtime/account_sync_client.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <utility>

#include <minirtc.h>
#include <nlohmann/json.hpp>

#ifdef __APPLE__
#include <curl/curl.h>
#else
#include <httplib.h>
#endif

namespace crossdesk {
namespace {

constexpr size_t kMaxApiResponseBytes = 2 * 1024 * 1024;

struct RawHttpResponse {
  int status = 0;
  std::string body;
  std::string transport_error;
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

#ifdef __APPLE__
size_t CurlWriteBody(char* data, size_t size, size_t count, void* ctx) {
  auto* body = static_cast<std::string*>(ctx);
  if (size != 0 && count > (kMaxApiResponseBytes - body->size()) / size) {
    return 0;
  }
  const size_t bytes = size * count;
  body->append(data, bytes);
  return bytes;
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
  std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(),
                                                           curl_easy_cleanup);
  if (!curl) {
    resp.transport_error = "curl_init_failed";
    return resp;
  }

  // Account routes use /api/v1 on the configured HTTPS origin. A WebSocket
  // target must never turn the configured port into part of the request path.
  const std::string url = std::string("https://") + address.host + ":" + std::to_string(address.port) + path;

  curl_slist* headers = nullptr;
  headers = curl_slist_append(headers, "Accept: application/json");
  if (!json_body.empty()) {
    headers = curl_slist_append(headers, "Content-Type: application/json");
  }
  if (!bearer_token.empty()) {
    const std::string auth = "Authorization: Bearer " + bearer_token;
    headers = curl_slist_append(headers, auth.c_str());
  }
  std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers_guard(
      headers, curl_slist_free_all);

  curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
  curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl.get(), CURLOPT_CUSTOMREQUEST, method.c_str());
  curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT,
                   static_cast<long>(std::max(1, endpoint.timeout_seconds)));
  curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT,
                   static_cast<long>(std::max(1, endpoint.timeout_seconds)));
  curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, CurlWriteBody);
  curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &resp.body);
  curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, 1L);
  curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYHOST, 2L);
  if (!endpoint.ca_cert_path.empty()) {
    curl_easy_setopt(curl.get(), CURLOPT_CAINFO, endpoint.ca_cert_path.c_str());
  }
  if (!json_body.empty()) {
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, json_body.data());
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE,
                     static_cast<long>(json_body.size()));
  }

  const CURLcode rc = curl_easy_perform(curl.get());
  if (rc != CURLE_OK) {
    resp.transport_error = curl_easy_strerror(rc);
    return resp;
  }
  long code = 0;
  curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &code);
  resp.status = static_cast<int>(code);
  return resp;
}
#else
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
  httplib::Headers headers = {{"Accept", "application/json"}};
  if (!bearer_token.empty()) {
    headers.emplace("Authorization", "Bearer " + bearer_token);
  }

  auto dispatch = [&](auto& client) {
    const int timeout_s = (std::max)(1, endpoint.timeout_seconds);
    client.set_connection_timeout(timeout_s, 0);
    client.set_read_timeout(timeout_s, 0);
    client.set_write_timeout(timeout_s, 0);
    httplib::Result r;
    if (method == "GET") {
      r = client.Get(path, headers);
    } else if (method == "POST") {
      r = client.Post(path, headers, json_body, "application/json");
    } else if (method == "PUT") {
      r = client.Put(path, headers, json_body, "application/json");
    } else if (method == "DELETE") {
      r = client.Delete(path, headers, json_body, "application/json");
    } else {
      resp.transport_error = "unsupported_method";
      return;
    }
    if (!r) {
      resp.transport_error = httplib::to_string(r.error());
      return;
    }
    resp.status = r->status;
    resp.body = std::move(r->body);
  };

  std::string host = address.host;
  if (host.front() == '[') host = host.substr(1, host.size() - 2);
  httplib::SSLClient client(host, address.port);
  client.enable_server_certificate_verification(true);
  if (!endpoint.ca_cert_path.empty()) client.set_ca_cert_path(endpoint.ca_cert_path);
  dispatch(client);
  return resp;
}
#endif

AccountApiError ParseApiResponse(const RawHttpResponse& raw,
                                 nlohmann::json* parsed_out) {
  AccountApiError err;
  err.http_status = raw.status;
  if (!raw.transport_error.empty()) {
    err.code = "network_error";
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
        {"host_name", params.host_name},
        {"platform", params.platform},
        {"timestamp", ts},
        {"signature", sig},
        {"auto_trust_enabled", params.auto_trust_enabled},
    };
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
  for (const auto& item : parsed["devices"]) {
    auto d = AccountDeviceFromJson(item);
    if (!d.device_id.empty()) out.devices.push_back(std::move(d));
  }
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
  if (patch.platform.has_value()) body["platform"] = *patch.platform;
  if (patch.auto_trust_enabled.has_value()) {
    body["auto_trust_enabled"] = *patch.auto_trust_enabled;
  }
  nlohmann::json parsed;
  const auto raw = PerformHttpRequest(
      endpoint, "PUT", "/api/v1/devices/" + UrlEncodeSegment(device_id),
      access_token, body.dump());
  out.error = ParseApiResponse(raw, &parsed);
  if (!out.error.Ok() || !parsed.is_object()) return out;
  if (parsed.contains("device") && parsed["device"].is_object()) {
    out.device = AccountDeviceFromJson(parsed["device"]);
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

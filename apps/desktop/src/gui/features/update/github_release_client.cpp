#include "release_check.h"

#ifdef __APPLE__
#include <curl/curl.h>
#include <memory>
#else
#include <httplib.h>
#endif

namespace crossdesk::updates {
namespace {

using namespace std::chrono_literals;
constexpr char kGitHubHost[] = "api.github.com";
constexpr char kReleasesPath[] = "/repos/R0smontis/farlink/releases?per_page=100";
constexpr size_t kMaximumResponseBytes = 4 * 1024 * 1024;

CheckResult HttpError(int status, bool limit_reached) {
  return {.error = status == 429 || (status == 403 && limit_reached)
                      ? CheckError::rate_limited : CheckError::http,
          .http_status = status};
}

#ifdef __APPLE__
CheckError TransportError(CURLcode error) {
  switch (error) {
    case CURLE_OPERATION_TIMEDOUT:
      return CheckError::timeout;
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CACERT_BADFILE:
    case CURLE_SSL_CONNECT_ERROR:
      return CheckError::tls;
    case CURLE_FILESIZE_EXCEEDED:
    case CURLE_WRITE_ERROR:
      return CheckError::invalid_response;
    default:
      return CheckError::network;
  }
}

size_t ReceiveBody(char* data, size_t size, size_t count, void* context) {
  auto& body = *static_cast<std::string*>(context);
  const auto bytes = size * count;
  if (bytes > kMaximumResponseBytes - body.size()) return 0;
  try {
    body.append(data, bytes);
  } catch (const std::bad_alloc&) {
    return 0;
  }
  return bytes;
}

bool RateLimitReached(CURL* client) {
  curl_header* header = nullptr;
  return (curl_easy_header(client, "X-RateLimit-Remaining", 0, CURLH_HEADER,
                           -1, &header) == CURLHE_OK && std::string_view(header->value) == "0") ||
         curl_easy_header(client, "Retry-After", 0, CURLH_HEADER, -1, &header) == CURLHE_OK;
}
#else
CheckError TransportError(httplib::Error error) {
  switch (error) {
    case httplib::Error::ConnectionTimeout:
      return CheckError::timeout;
    case httplib::Error::SSLLoadingCerts:
    case httplib::Error::SSLConnection:
    case httplib::Error::SSLServerVerification:
    case httplib::Error::SSLServerHostnameVerification:
      return CheckError::tls;
    default:
      return CheckError::network;
  }
}
#endif

}  // namespace

CheckResult CheckForUpdate(std::string_view current_version) {
  const std::string user_agent = "Farlink/" + std::string(current_version);
#ifdef __APPLE__
  // The macOS SDK's libcurl verifies against the system trust store.
  static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
  if (initialized != CURLE_OK) return {.error = CheckError::network};
  const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(
      curl_easy_init(), curl_easy_cleanup);
  const std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
      curl_slist_append(nullptr, "Accept: application/vnd.github+json"), curl_slist_free_all);
  if (!client || !headers ||
      !curl_slist_append(headers.get(), "X-GitHub-Api-Version: 2022-11-28"))
    return {.error = CheckError::network};

  std::string url = "https://";
  url += kGitHubHost;
  url += kReleasesPath;
  std::string body;
  curl_easy_setopt(client.get(), CURLOPT_URL, url.c_str());
  curl_easy_setopt(client.get(), CURLOPT_USERAGENT, user_agent.c_str());
  curl_easy_setopt(client.get(), CURLOPT_HTTPHEADER, headers.get());
  curl_easy_setopt(client.get(), CURLOPT_SSL_VERIFYPEER, 1L);
  curl_easy_setopt(client.get(), CURLOPT_SSL_VERIFYHOST, 2L);
  curl_easy_setopt(client.get(), CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(client.get(), CURLOPT_CONNECTTIMEOUT, 3L);
  curl_easy_setopt(client.get(), CURLOPT_TIMEOUT, static_cast<long>(kCheckDeadline.count()));
  curl_easy_setopt(client.get(), CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(client.get(), CURLOPT_MAXFILESIZE_LARGE,
                   static_cast<curl_off_t>(kMaximumResponseBytes));
  curl_easy_setopt(client.get(), CURLOPT_WRITEFUNCTION, ReceiveBody);
  curl_easy_setopt(client.get(), CURLOPT_WRITEDATA, &body);
  const auto error = curl_easy_perform(client.get());
  if (error != CURLE_OK) return {.error = TransportError(error)};
  long status = 0;
  curl_easy_getinfo(client.get(), CURLINFO_RESPONSE_CODE, &status);
  if (status != 200)
    return HttpError(static_cast<int>(status), status == 403 && RateLimitReached(client.get()));
#else
  httplib::SSLClient client(kGitHubHost, 443);
  if (!client.is_valid()) return {.error = CheckError::tls};
  client.enable_server_certificate_verification(true);
  client.enable_server_hostname_verification(true);
  client.set_follow_location(false);
  client.set_connection_timeout(3s);
  client.set_read_timeout(kCheckDeadline);
  client.set_write_timeout(3s);
  client.set_max_timeout(kCheckDeadline);
#ifdef __linux__
  // The Linux packages use the distribution's trust store, which may not be
  // at the build-time path embedded in the bundled OpenSSL library.
  if (SSL_CTX_load_verify_locations(client.ssl_context(), nullptr, "/etc/ssl/certs") != 1)
    ERR_clear_error();
#endif

  const httplib::Headers headers{
      {"User-Agent", user_agent},
      {"Accept", "application/vnd.github+json"},
      {"X-GitHub-Api-Version", "2022-11-28"},
  };
  const auto deadline = std::chrono::steady_clock::now() + kCheckDeadline;
  CheckResult result;
  std::string body;
  const auto response = client.Get(
      kReleasesPath, headers,
      [&](const httplib::Response& header) {
        if (header.status == 200) return true;
        result = HttpError(header.status, header.get_header_value("X-RateLimit-Remaining") == "0" ||
                                           header.has_header("Retry-After"));
        return false;
      },
      [&](const char* data, size_t size) {
        if (size > kMaximumResponseBytes - body.size()) {
          result.error = CheckError::invalid_response;
          return false;
        }
        if (std::chrono::steady_clock::now() >= deadline) return false;
        body.append(data, size);
        return true;
      });
  if (result.error != CheckError::none) return result;
  if (std::chrono::steady_clock::now() >= deadline)
    return {.error = CheckError::timeout};
  if (!response) return {.error = TransportError(response.error())};
#endif
  return SelectRelease(current_version, body);
}

}  // namespace crossdesk::updates

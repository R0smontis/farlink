#include "release_check.h"

#include <array>
#include <fstream>
#include <memory>
#include <system_error>

#include <openssl/evp.h>

#ifdef __APPLE__
#include <curl/curl.h>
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

namespace {

constexpr int kMaxRedirects = 5;
constexpr size_t kMaxChecksumsBytes = 64 * 1024;
constexpr uint64_t kMaxAssetBytes = 512ULL * 1024ULL * 1024ULL;

struct ParsedHttpsUrl {
  std::string host;
  int port = 443;
  std::string target;
};

std::optional<ParsedHttpsUrl> ParseHttpsUrl(std::string_view url) {
  if (!IsTrustedDownloadUrl(url)) return std::nullopt;
  url.remove_prefix(std::string_view("https://").size());
  const auto slash = url.find('/');
  if (slash == url.npos) return std::nullopt;
  ParsedHttpsUrl out;
  std::string_view authority = url.substr(0, slash);
  const auto colon = authority.find(':');
  if (colon != authority.npos) {
    out.host = std::string(authority.substr(0, colon));
    out.port = 443;
  } else {
    out.host = std::string(authority);
  }
  out.target = std::string(url.substr(slash));
  return out;
}

std::string ResolveRedirect(std::string_view current_url,
                            std::string_view location) {
  if (location.starts_with("https://")) return std::string(location);
  if (location.starts_with("/")) {
    const auto parsed = ParseHttpsUrl(current_url);
    if (!parsed) return {};
    return "https://" + parsed->host + std::string(location);
  }
  return {};
}

DownloadError MapCheckError(CheckError error) {
  switch (error) {
    case CheckError::timeout: return DownloadError::timeout;
    case CheckError::tls: return DownloadError::tls;
    case CheckError::http:
    case CheckError::rate_limited: return DownloadError::http;
    default: return DownloadError::network;
  }
}

struct DownloadSink {
  std::ofstream* file = nullptr;
  std::string* memory = nullptr;
  uint64_t max_bytes = 0;
  uint64_t written = 0;
  uint64_t expected_total = 0;
  const std::atomic<bool>* cancel = nullptr;
  const std::function<void(DownloadProgress)>* on_progress = nullptr;
  bool io_error = false;
  bool overflow = false;
  bool cancelled = false;

  bool Write(const char* data, size_t size) {
    if (cancel && cancel->load(std::memory_order_acquire)) {
      cancelled = true;
      return false;
    }
    if (size > max_bytes - written) {
      overflow = true;
      return false;
    }
    if (file) {
      file->write(data, static_cast<std::streamsize>(size));
      if (!file->good()) {
        io_error = true;
        return false;
      }
    } else if (memory) {
      try {
        memory->append(data, size);
      } catch (...) {
        io_error = true;
        return false;
      }
    }
    written += size;
    if (on_progress && *on_progress) {
      (*on_progress)(DownloadProgress{written, expected_total});
    }
    return true;
  }
};

#ifdef __APPLE__
size_t CurlSinkWrite(char* data, size_t size, size_t count, void* context) {
  auto& sink = *static_cast<DownloadSink*>(context);
  const size_t bytes = size * count;
  return sink.Write(data, bytes) ? bytes : 0;
}

size_t CurlHeaderLocation(char* data, size_t size, size_t count, void* context) {
  auto& location = *static_cast<std::string*>(context);
  const size_t bytes = size * count;
  std::string_view line(data, bytes);
  constexpr std::string_view kPrefix = "location:";
  if (line.size() >= kPrefix.size()) {
    bool match = true;
    for (size_t i = 0; i < kPrefix.size(); ++i) {
      char c = line[i];
      if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
      if (c != kPrefix[i]) { match = false; break; }
    }
    if (match) {
      std::string_view val = line.substr(kPrefix.size());
      while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);
      while (!val.empty() && (val.back() == '\r' || val.back() == '\n' || val.back() == ' ')) {
        val.remove_suffix(1);
      }
      location.assign(val);
    }
  }
  return bytes;
}

int CurlProgressCallback(void* context, curl_off_t dltotal, curl_off_t dlnow,
                         curl_off_t, curl_off_t) {
  auto& sink = *static_cast<DownloadSink*>(context);
  if (sink.cancel && sink.cancel->load(std::memory_order_acquire)) {
    sink.cancelled = true;
    return 1;
  }
  if (dltotal > 0) sink.expected_total = static_cast<uint64_t>(dltotal);
  if (sink.on_progress && *sink.on_progress && dlnow >= 0) {
    (*sink.on_progress)(DownloadProgress{static_cast<uint64_t>(dlnow), sink.expected_total});
  }
  return 0;
}
#endif

DownloadResult DownloadTrustedHttps(
    std::string_view user_agent, std::string url, DownloadSink& sink,
    std::chrono::seconds timeout) {
  for (int redirect = 0; redirect <= kMaxRedirects; ++redirect) {
    if (sink.cancel && sink.cancel->load(std::memory_order_acquire)) {
      return {.error = DownloadError::cancelled};
    }
    const auto parsed = ParseHttpsUrl(url);
    if (!parsed) return {.error = DownloadError::invalid_url};
    sink.written = 0;
    if (sink.memory) sink.memory->clear();
    if (sink.file) {
      sink.file->seekp(0);
    }

#ifdef __APPLE__
    static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (initialized != CURLE_OK) return {.error = DownloadError::network};
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(
        curl_easy_init(), curl_easy_cleanup);
    if (!client) return {.error = DownloadError::network};
    std::string location;
    curl_easy_setopt(client.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(client.get(), CURLOPT_USERAGENT, std::string(user_agent).c_str());
    curl_easy_setopt(client.get(), CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(client.get(), CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(client.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(client.get(), CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(client.get(), CURLOPT_TIMEOUT, static_cast<long>(timeout.count()));
    curl_easy_setopt(client.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(client.get(), CURLOPT_HEADERFUNCTION, CurlHeaderLocation);
    curl_easy_setopt(client.get(), CURLOPT_HEADERDATA, &location);
    curl_easy_setopt(client.get(), CURLOPT_WRITEFUNCTION, CurlSinkWrite);
    curl_easy_setopt(client.get(), CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(client.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(client.get(), CURLOPT_XFERINFOFUNCTION, CurlProgressCallback);
    curl_easy_setopt(client.get(), CURLOPT_XFERINFODATA, &sink);
    const auto err = curl_easy_perform(client.get());
    if (sink.cancelled) return {.error = DownloadError::cancelled};
    if (sink.io_error) return {.error = DownloadError::io};
    if (sink.overflow) return {.error = DownloadError::http};
    long status = 0;
    curl_easy_getinfo(client.get(), CURLINFO_RESPONSE_CODE, &status);
    if (err == CURLE_OK && (status == 301 || status == 302 || status == 303 ||
                            status == 307 || status == 308)) {
      const std::string next = ResolveRedirect(url, location);
      if (next.empty() || !IsTrustedDownloadUrl(next)) {
        return {.error = DownloadError::invalid_url,
                .http_status = static_cast<int>(status)};
      }
      url = next;
      continue;
    }
    if (err != CURLE_OK) {
      return {.error = MapCheckError(TransportError(err)),
              .http_status = static_cast<int>(status)};
    }
    if (status != 200) {
      return {.error = DownloadError::http, .http_status = static_cast<int>(status)};
    }
    return {.error = DownloadError::none, .http_status = 200};
#else
    httplib::SSLClient client(parsed->host, parsed->port);
    if (!client.is_valid()) return {.error = DownloadError::tls};
    client.enable_server_certificate_verification(true);
    client.enable_server_hostname_verification(true);
    client.set_follow_location(false);
    client.set_connection_timeout(10s);
    client.set_read_timeout(timeout);
    client.set_write_timeout(10s);
    client.set_max_timeout(timeout);
#ifdef __linux__
    if (SSL_CTX_load_verify_locations(client.ssl_context(), nullptr, "/etc/ssl/certs") != 1)
      ERR_clear_error();
#endif
    const httplib::Headers headers{{"User-Agent", std::string(user_agent)}};
    int status = 0;
    std::string location;
    const auto res = client.Get(
        parsed->target, headers,
        [&](const httplib::Response& hdr) {
          status = hdr.status;
          if (status == 301 || status == 302 || status == 303 ||
              status == 307 || status == 308) {
            location = hdr.get_header_value("Location");
            return false;
          }
          if (status != 200) return false;
          const std::string cl = hdr.get_header_value("Content-Length");
          if (!cl.empty()) {
            try {
              const uint64_t len = std::stoull(cl);
              if (len > sink.max_bytes) {
                sink.overflow = true;
                return false;
              }
              sink.expected_total = len;
            } catch (...) {
            }
          }
          return true;
        },
        [&](const char* data, size_t size) { return sink.Write(data, size); });
    if (sink.cancelled) return {.error = DownloadError::cancelled};
    if (sink.io_error) return {.error = DownloadError::io};
    if (sink.overflow) return {.error = DownloadError::http};
    if (status == 301 || status == 302 || status == 303 ||
        status == 307 || status == 308) {
      const std::string next = ResolveRedirect(url, location);
      if (next.empty() || !IsTrustedDownloadUrl(next)) {
        return {.error = DownloadError::invalid_url, .http_status = status};
      }
      url = next;
      continue;
    }
    if (status != 0 && status != 200) {
      return {.error = DownloadError::http, .http_status = status};
    }
    if (!res) {
      return {.error = MapCheckError(TransportError(res.error()))};
    }
    return {.error = DownloadError::none, .http_status = 200};
#endif
  }
  return {.error = DownloadError::http};
}

}  // namespace

std::optional<std::string> ComputeFileSha256(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) return std::nullopt;
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(
      EVP_MD_CTX_new(), EVP_MD_CTX_free);
  if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) {
    return std::nullopt;
  }
  std::array<char, 65536> buffer{};
  while (input.good()) {
    input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto got = input.gcount();
    if (got > 0) {
      if (EVP_DigestUpdate(ctx.get(), buffer.data(), static_cast<size_t>(got)) != 1) {
        return std::nullopt;
      }
    }
  }
  if (!input.eof()) return std::nullopt;
  unsigned char digest[EVP_MAX_MD_SIZE]{};
  unsigned int digest_len = 0;
  if (EVP_DigestFinal_ex(ctx.get(), digest, &digest_len) != 1 || digest_len != 32) {
    return std::nullopt;
  }
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (unsigned int i = 0; i < digest_len; ++i) {
    out.push_back(kHex[(digest[i] >> 4) & 0x0F]);
    out.push_back(kHex[digest[i] & 0x0F]);
  }
  return out;
}

DownloadResult DownloadVerifiedRelease(
    std::string_view current_version, const CheckResult& release,
    const std::filesystem::path& staging_dir, const std::atomic<bool>& cancel,
    const std::function<void(DownloadProgress)>& on_progress) {
  if (!release.HasVerifiedAsset()) {
    return {.error = DownloadError::invalid_url};
  }
  const std::string user_agent = "Farlink/" + std::string(current_version);

  std::string sums_body;
  DownloadSink sums_sink;
  sums_sink.memory = &sums_body;
  sums_sink.max_bytes = kMaxChecksumsBytes;
  sums_sink.cancel = &cancel;
  auto sums_res = DownloadTrustedHttps(user_agent, release.checksums_url,
                                       sums_sink, std::chrono::seconds(20));
  if (sums_res.error != DownloadError::none) return sums_res;

  const auto expected = ParseSha256Sums(sums_body, release.asset.name);
  if (!expected) {
    return {.error = DownloadError::checksum_missing};
  }

  std::error_code ec;
  std::filesystem::create_directories(staging_dir, ec);
  if (ec) return {.error = DownloadError::io};

  const auto part_path = staging_dir / (release.asset.name + ".part");
  const auto final_path = staging_dir / release.asset.name;
  std::filesystem::remove(part_path, ec);
  std::filesystem::remove(final_path, ec);

  {
    std::ofstream out(part_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return {.error = DownloadError::io};
    DownloadSink asset_sink;
    asset_sink.file = &out;
    asset_sink.max_bytes = kMaxAssetBytes;
    asset_sink.expected_total = release.asset.size_bytes;
    asset_sink.cancel = &cancel;
    asset_sink.on_progress = &on_progress;
    auto asset_res = DownloadTrustedHttps(user_agent, release.asset.download_url,
                                          asset_sink, kDownloadTimeout);
    out.flush();
    const bool stream_ok = out.good();
    out.close();
    if (asset_res.error != DownloadError::none) {
      std::filesystem::remove(part_path, ec);
      return asset_res;
    }
    if (!stream_ok) {
      std::filesystem::remove(part_path, ec);
      return {.error = DownloadError::io};
    }
  }

  const auto actual = ComputeFileSha256(part_path);
  if (!actual) {
    std::filesystem::remove(part_path, ec);
    return {.error = DownloadError::io};
  }
  if (*actual != *expected) {
    std::filesystem::remove(part_path, ec);
    return {.error = DownloadError::checksum_mismatch,
            .expected_sha256 = *expected,
            .actual_sha256 = *actual};
  }

  std::filesystem::rename(part_path, final_path, ec);
  if (ec) {
    std::filesystem::remove(part_path, ec);
    return {.error = DownloadError::io};
  }
  return {.error = DownloadError::none,
          .http_status = 200,
          .file_path = final_path,
          .expected_sha256 = *expected,
          .actual_sha256 = *actual};
}

}  // namespace crossdesk::updates

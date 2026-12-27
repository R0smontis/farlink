#include "github_release_client.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

#include <curl/curl.h>
#include <openssl/evp.h>

#include "network/network_proxy.h"

namespace crossdesk::updates {
namespace {

using namespace std::chrono_literals;
using detail::Deadline;
using detail::ReleaseDocument;
using detail::ReleaseDocumentKind;
using Clock = std::chrono::steady_clock;
constexpr char kGitHubHost[] = "api.github.com";
constexpr char kReleasesPath[] = "/repos/R0smontis/farlink/releases?per_page=100";
constexpr size_t kMaximumResponseBytes = 4 * 1024 * 1024;
constexpr char kGitHubWebHost[] = "github.com";
constexpr char kReleasesWebPath[] = "/R0smontis/farlink/releases";
constexpr char kAtomPath[] = "/R0smontis/farlink/releases.atom";
constexpr char kLatestPath[] = "/R0smontis/farlink/releases/latest";
constexpr char kExpandedAssetsPath[] = "/R0smontis/farlink/releases/expanded_assets/";
constexpr std::string_view kReleasePagePath = "/R0smontis/farlink/releases/tag/";
constexpr std::string_view kReleaseDownloadPath = "/R0smontis/farlink/releases/download/";
constexpr std::string_view kGitHubOrigin = "https://github.com";
constexpr size_t kMaximumFragmentBytes = 1024 * 1024;
constexpr size_t kMaximumReleases = 100;
constexpr int kMaximumPages = 4;
constexpr int kMaximumAssetRequests = 4;

struct ResponseBuffer : ReleaseDocument {
  size_t maximum_bytes = kMaximumResponseBytes;
};

CheckResult HttpError(int status) {
  CheckResult result;
  result.error = status == 429 ? CheckError::rate_limited : CheckError::http;
  result.http_status = status;
  return result;
}

CheckError TransportError(CURLcode error) {
  switch (error) {
    case CURLE_OPERATION_TIMEDOUT:
      return CheckError::timeout;
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CACERT_BADFILE:
    case CURLE_SSL_CONNECT_ERROR:
      return CheckError::tls;
    case CURLE_COULDNT_RESOLVE_PROXY:
    case CURLE_PROXY:
      return CheckError::proxy;
    case CURLE_FILESIZE_EXCEEDED:
    case CURLE_WRITE_ERROR:
      return CheckError::invalid_response;
    default:
      return CheckError::network;
  }
}

size_t ReceiveBody(char* data, size_t size, size_t count, void* context) {
  auto& document = *static_cast<ResponseBuffer*>(context);
  if (size != 0 && count >
      (document.maximum_bytes - document.body.size()) / size) return 0;
  const auto bytes = size * count;
  try {
    document.body.append(data, bytes);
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

size_t CurlHeaderLocation(char* data, size_t size, size_t count, void* context);

bool ConfigureRoute(CURL* client, std::string_view url, const ConfigCenter::NetworkProxy& proxy) {
  const auto route = network::ResolveProxy(proxy, url);
  if (route.mode == MiniRtcProxyUnavailable) return false;
  // Do not let process environment bypass an explicit route or implicitly
  // override the in-app choice to connect directly.
  if (route.mode == MiniRtcProxyDirect) return curl_easy_setopt(client, CURLOPT_PROXY, "") == CURLE_OK;
  const std::string endpoint = route.host + ':' + std::to_string(route.port);
  return curl_easy_setopt(client, CURLOPT_PROXY, endpoint.c_str()) == CURLE_OK &&
         curl_easy_setopt(client, CURLOPT_PROXYTYPE, route.mode == MiniRtcProxySocks5
                          ? CURLPROXY_SOCKS5_HOSTNAME : CURLPROXY_HTTP) == CURLE_OK &&
         curl_easy_setopt(client, CURLOPT_NOPROXY, "") == CURLE_OK &&
         curl_easy_setopt(client, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L) == CURLE_OK;
}

void VerifyTls(CURL* client) {
  curl_easy_setopt(client, CURLOPT_SSL_VERIFYPEER, 1L);
  curl_easy_setopt(client, CURLOPT_SSL_VERIFYHOST, 2L);
#ifdef _WIN32
  curl_easy_setopt(client, CURLOPT_SSL_OPTIONS, CURLSSLOPT_NATIVE_CA);
#elif defined(__linux__)
  curl_easy_setopt(client, CURLOPT_CAPATH, "/etc/ssl/certs");
#endif
}

bool IsRedirect(int status) {
  return status == 301 || status == 302 || status == 303 ||
         status == 307 || status == 308;
}

ReleaseDocument FetchReleaseDocument(
    ReleaseDocumentKind kind, const std::string& path, Deadline deadline,
    const std::string& user_agent, const ConfigCenter::NetworkProxy& proxy) {
  ResponseBuffer document;
  const bool api = kind == ReleaseDocumentKind::api;
  const bool latest = kind == ReleaseDocumentKind::latest;
  if (!api && kind != ReleaseDocumentKind::releases)
    document.maximum_bytes = kMaximumFragmentBytes;
  const char* host = api ? kGitHubHost : kGitHubWebHost;
  const char* accept = api ? "application/vnd.github+json" :
      kind == ReleaseDocumentKind::atom ? "application/atom+xml" : "text/html";
  static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
  if (initialized != CURLE_OK) {
    document.result.error = CheckError::network;
    return document;
  }
  const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(
      curl_easy_init(), curl_easy_cleanup);
  const std::string accept_header = std::string("Accept: ") + accept;
  const std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
      curl_slist_append(nullptr, accept_header.c_str()), curl_slist_free_all);
  if (!client || !headers ||
      (api && !curl_slist_append(headers.get(), "X-GitHub-Api-Version: 2022-11-28"))) {
    document.result.error = CheckError::network;
    return document;
  }

  const std::string url = "https://" + std::string(host) + path;
  if (!ConfigureRoute(client.get(), url, proxy)) {
    document.result.error = CheckError::proxy;
    return document;
  }
  // Proxy discovery can itself take time. Only spend the remaining budget.
  const auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(
      deadline - Clock::now());
  if (timeout <= 0ms) {
    document.result.error = CheckError::timeout;
    return document;
  }
  const auto connect_timeout = std::min(timeout, 2000ms);
  curl_easy_setopt(client.get(), CURLOPT_ACCEPT_ENCODING, "");
  curl_easy_setopt(client.get(), CURLOPT_URL, url.c_str());
  curl_easy_setopt(client.get(), CURLOPT_USERAGENT, user_agent.c_str());
  curl_easy_setopt(client.get(), CURLOPT_HTTPHEADER, headers.get());
  VerifyTls(client.get());
  curl_easy_setopt(client.get(), CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(client.get(), CURLOPT_CONNECTTIMEOUT_MS,
                   static_cast<long>(connect_timeout.count()));
  curl_easy_setopt(client.get(), CURLOPT_TIMEOUT_MS, static_cast<long>(timeout.count()));
  curl_easy_setopt(client.get(), CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(client.get(), CURLOPT_MAXFILESIZE_LARGE,
                   static_cast<curl_off_t>(document.maximum_bytes));
  curl_easy_setopt(client.get(), CURLOPT_WRITEFUNCTION, ReceiveBody);
  curl_easy_setopt(client.get(), CURLOPT_WRITEDATA, &document);
  if (latest) {
    curl_easy_setopt(client.get(), CURLOPT_HEADERFUNCTION, CurlHeaderLocation);
    curl_easy_setopt(client.get(), CURLOPT_HEADERDATA, &document.location);
  }
  const auto error = curl_easy_perform(client.get());
  if (error != CURLE_OK) {
    long connect_status = 0;
    curl_easy_getinfo(client.get(), CURLINFO_HTTP_CONNECTCODE, &connect_status);
    document.result.error = connect_status >= 300 ||
        ((proxy.mode == ConfigCenter::NetworkProxy::Mode::http ||
          proxy.mode == ConfigCenter::NetworkProxy::Mode::socks5) &&
         error == CURLE_COULDNT_CONNECT) ? CheckError::proxy : TransportError(error);
    return document;
  }
  long status = 0;
  curl_easy_getinfo(client.get(), CURLINFO_RESPONSE_CODE, &status);
  document.result.http_status = static_cast<int>(status);
  if (status == 403 && RateLimitReached(client.get()))
    document.result.error = CheckError::rate_limited;
  return document;
}

// Read only quoted attributes of actual opening elements. Do not interpret
// entities, comments or CDATA as release links.
std::optional<std::string_view> NextOpeningElement(
    std::string_view text, std::string_view name, size_t& cursor) {
  while (cursor < text.size()) {
    const auto begin = text.find('<', cursor);
    if (begin == text.npos) break;
    const auto rest = text.substr(begin);
    const bool comment = rest.substr(0, 4) == "<!--";
    if (comment || rest.substr(0, 9) == "<![CDATA[") {
      const std::string_view closer = comment ? "-->" : "]]>";
      const auto end = text.find(closer, begin + 4);
      if (end == text.npos) break;
      cursor = end + closer.size();
      continue;
    }
    char quote = 0;
    size_t end = begin + 1;
    for (; end < text.size(); ++end) {
      const char ch = text[end];
      if (quote != 0) {
        if (ch == quote) quote = 0;
      } else if (ch == '\'' || ch == '"') {
        quote = ch;
      } else if (ch == '>') {
        break;
      }
    }
    if (end == text.size()) break;
    cursor = end + 1;
    const auto element = text.substr(begin + 1, end - begin - 1);
    const auto type = element.substr(0, element.find_first_of(" \t\r\n/"));
    if (type == "script" || type == "style") {
      const std::string_view closing = type == "script" ? "</script>" : "</style>";
      const auto close = text.find(closing, cursor);
      if (close == text.npos) break;
      cursor = close + closing.size();
      continue;
    }
    if (element.substr(0, name.size()) == name && element.size() > name.size() &&
        std::string_view(" \t\r\n/").find(element[name.size()]) != text.npos) {
      return element.substr(name.size());
    }
    if (element == name) return std::string_view{};
  }
  cursor = text.size();
  return std::nullopt;
}

std::optional<std::string_view> QuotedAttribute(
    std::string_view attributes, std::string_view name) {
  while (!attributes.empty()) {
    const auto first = attributes.find_first_not_of(" \t\r\n");
    if (first == attributes.npos) break;
    attributes.remove_prefix(first);
    const auto end = attributes.find_first_of(" \t\r\n=/");
    if (end == attributes.npos || end == 0) break;
    const auto key = attributes.substr(0, end);
    attributes.remove_prefix(end);
    const auto equals = attributes.find_first_not_of(" \t\r\n");
    if (equals == attributes.npos) break;
    if (attributes[equals] != '=') continue;  // Boolean HTML attribute.
    attributes.remove_prefix(equals + 1);
    const auto value = attributes.find_first_not_of(" \t\r\n");
    if (value == attributes.npos ||
        (attributes[value] != '\'' && attributes[value] != '"')) break;
    const char quote = attributes[value];
    attributes.remove_prefix(value + 1);
    const auto close = attributes.find(quote);
    if (close == attributes.npos) break;
    if (key == name) return attributes.substr(0, close);
    attributes.remove_prefix(close + 1);
  }
  return std::nullopt;
}

std::optional<std::string> ReleaseTagFromUrl(std::string_view url) {
  if (url.substr(0, kGitHubOrigin.size()) == kGitHubOrigin) url.remove_prefix(kGitHubOrigin.size());
  if (url.substr(0, kReleasePagePath.size()) != kReleasePagePath) return std::nullopt;
  url.remove_prefix(kReleasePagePath.size());
  if (url.empty() || url.size() > 3 * 255) return std::nullopt;
  std::string tag;
  for (size_t i = 0; i < url.size(); ++i) {
    if (url[i] == '%' && i + 2 < url.size() && url[i + 1] == '2' &&
        (url[i + 2] == 'B' || url[i + 2] == 'b')) {
      tag += '+';
      i += 2;
    } else {
      tag += url[i];
    }
  }
  if (!detail::IsValidVersion(tag)) return std::nullopt;
  return tag;
}

using Tags = std::vector<std::string>;

Tags AtomTags(std::string_view body) {
  Tags tags;
  size_t cursor = 0;
  const auto feed = NextOpeningElement(body, "feed", cursor);
  if (!feed || QuotedAttribute(*feed, "xmlns") != "http://www.w3.org/2005/Atom")
    return {};
  const auto feed_end = body.find("</feed>", cursor);
  if (feed_end == body.npos) return {};
  const auto entries = body.substr(0, feed_end);
  while (tags.size() < kMaximumReleases && NextOpeningElement(entries, "entry", cursor)) {
    const auto end = entries.find("</entry>", cursor);
    if (end == entries.npos) return {};
    const auto entry = entries.substr(cursor, end - cursor);
    size_t link_cursor = 0;
    while (const auto link = NextOpeningElement(entry, "link", link_cursor)) {
      if (QuotedAttribute(*link, "rel") != "alternate") continue;
      const auto href = QuotedAttribute(*link, "href");
      if (!href) continue;
      if (auto tag = ReleaseTagFromUrl(*href)) {
        tags.push_back(std::move(*tag));
        break;
      }
    }
    cursor = end + std::string_view("</entry>").size();
  }
  return tags;
}

bool MatchesGitHubPath(std::string_view href, std::string_view expected) {
  if (href.substr(0, kGitHubOrigin.size()) == kGitHubOrigin) href.remove_prefix(kGitHubOrigin.size());
  size_t position = 0;
  for (size_t i = 0; i < href.size(); ++i) {
    char ch = href[i];
    if (ch == '%' && i + 2 < href.size() && href[i + 1] == '2' &&
        (href[i + 2] == 'B' || href[i + 2] == 'b')) {
      ch = '+';
      i += 2;
    }
    if (position == expected.size() || ch != expected[position++]) return false;
  }
  return position == expected.size();
}

std::string ReleasesPath(int page) {
  if (page == 1) return kReleasesWebPath;
  return std::string(kReleasesWebPath) + "?page=" + std::to_string(page);
}

bool HasNextPage(std::string_view body, int page) {
  const auto next = ReleasesPath(page + 1);
  size_t cursor = 0;
  while (const auto link = NextOpeningElement(body, "a", cursor)) {
    if (QuotedAttribute(*link, "rel") != "next" &&
        QuotedAttribute(*link, "class") != "next_page") continue;
    const auto href = QuotedAttribute(*link, "href");
    if (href && MatchesGitHubPath(*href, next)) return true;
  }
  return false;
}

bool HasReleaseBadge(std::string_view header, std::string_view badge) {
  size_t cursor = 0;
  while (NextOpeningElement(header, "span", cursor)) {
    const auto label = header.substr(cursor, header.find('<', cursor) - cursor);
    const auto first = label.find_first_not_of(" \t\r\n");
    if (first == label.npos) continue;
    const auto last = label.find_last_not_of(" \t\r\n");
    if (label.substr(first, last - first + 1) == badge) return true;
  }
  return false;
}

// Only read a release's own header. Notes can link to other releases or
// contain text that looks like GitHub's prerelease badge.
bool ReadReleasePage(std::string_view body, UpdateChannel channel, Tags& tags) {
  size_t cursor = 0;
  bool recognized = false;
  while (tags.size() < kMaximumReleases) {
    const auto section = NextOpeningElement(body, "section", cursor);
    if (!section) break;
    auto id = QuotedAttribute(*section, "data-release-anchor");
    if (!id) id = QuotedAttribute(*section, "id");
    constexpr std::string_view prefix = "release-";
    if (!id || !id->starts_with(prefix)) continue;
    id->remove_prefix(prefix.size());
    const auto end = body.find("</section>", cursor);
    if (end == body.npos) return false;
    auto header = body.substr(cursor, end - cursor);
    cursor = end + std::string_view("</section>").size();
    header = header.substr(0, header.find("markdown-body"));
    size_t pos = 0;
    while (const auto link = NextOpeningElement(header, "a", pos)) {
      const auto href = QuotedAttribute(*link, "href");
      if (!href) continue;
      auto tag = ReleaseTagFromUrl(*href);
      if (!tag || *tag != *id) continue;
      recognized = true;
      if (!HasReleaseBadge(header, "Draft") &&
          detail::AcceptsRelease(channel, *tag, HasReleaseBadge(header, "Pre-release")))
        tags.push_back(std::move(*tag));
      break;
    }
  }
  return recognized;
}

void ReadAssets(std::string_view body, const ReleasePlatform& platform,
                CheckResult& selected) {
  const auto expected = detail::ExpectedAssets(platform, selected.tag);
  if (expected.kind == UpdateAssetKind::none) return;
  // A link is only evidence that a known filename exists. Reconstruct the
  // download URL from the trusted origin, validated tag and exact name.
  const std::array<std::string, 4> names{
      expected.checksums, "SHA256SUMS", expected.filename, expected.alternate};
  std::array<std::string, 4> paths;
  std::array<bool, 4> found{};
  for (size_t i = 0; i < names.size(); ++i)
    paths[i] = std::string(kReleaseDownloadPath) + selected.tag + "/" + names[i];
  size_t cursor = 0;
  while (const auto anchor = NextOpeningElement(body, "a", cursor)) {
    const auto href = QuotedAttribute(*anchor, "href");
    if (!href) continue;
    for (size_t i = 0; i < names.size(); ++i) {
      if (!names[i].empty() && MatchesGitHubPath(*href, paths[i])) found[i] = true;
    }
  }
  if ((!found[0] && !found[1]) || (!found[2] && !found[3])) return;
  const size_t sums = found[0] ? 0 : 1;
  const size_t package = found[2] ? 2 : 3;
  const auto url = std::string(kGitHubOrigin) + paths[package];
  const auto checksums_url = std::string(kGitHubOrigin) + paths[sums];
  if (!IsTrustedDownloadUrl(url) || !IsTrustedDownloadUrl(checksums_url)) return;
  selected.asset = {expected.kind, names[package], url, 0};
  selected.checksums_name = names[sums];
  selected.checksums_url = checksums_url;
}

}  // namespace

CheckResult detail::CheckGitHubReleases(
    std::string_view current_version, UpdateChannel channel,
    const ReleasePlatform& platform, Deadline deadline, const FetchDocument& fetch) {
  using Kind = ReleaseDocumentKind;
  if (!IsValidVersion(current_version)) {
    CheckResult invalid;
    invalid.error = CheckError::invalid_version;
    return invalid;
  }

  const auto request = [&](Kind kind, const std::string& path, Deadline until) {
    const auto now = Clock::now();
    until = std::min(until, now + 2s);
    if (until <= now) {
      ReleaseDocument timeout;
      timeout.result.error = CheckError::timeout;
      return timeout;
    }
    auto doc = fetch(kind, path, until);
    if (doc.result.error != CheckError::none) return doc;
    const int status = doc.result.http_status;
    if (kind == Kind::latest && IsRedirect(status)) return doc;
    if (status != 200) doc.result = HttpError(status);
    else if (kind == Kind::latest) doc.result.error = CheckError::invalid_response;
    return doc;
  };

  // GitHub paginates by publication date, not SemVer. Rank across pages
  // and reserve time for expanded_assets even on a slow connection.
  Tags tags;
  bool complete = false;
  for (int page = 1; page <= kMaximumPages; ++page) {
    const auto doc = request(Kind::releases, ReleasesPath(page), page == 1 ? deadline : deadline - 3s);
    if (doc.result.error != CheckError::none || !ReadReleasePage(doc.body, channel, tags))
      break;
    if (!HasNextPage(doc.body, page)) {
      complete = true;
      break;
    }
  }

  // A broken next page should not consume the budget for an update we
  // already found. Atom lacks the GitHub prerelease flag, so only use it
  // on beta. Stable can fall back to the validated /latest redirect.
  const auto newer = [&](const std::string& tag) { return IsNewerVersion(tag, current_version); };
  if (!complete && std::none_of(tags.begin(), tags.end(), newer)) {
    if (channel == UpdateChannel::beta) {
      const auto atom = request(Kind::atom, kAtomPath, deadline - 1s);
      if (atom.result.error == CheckError::none) {
        auto feed = AtomTags(atom.body);
        complete = !feed.empty();
        tags.insert(tags.end(), feed.begin(), feed.end());
      }
    }
    if (!complete) {
      const auto latest = request(Kind::latest, kLatestPath, deadline - 1s);
      if (latest.result.error == CheckError::none) {
        auto tag = ReleaseTagFromUrl(latest.location);
        if (tag && AcceptsRelease(channel, *tag, false)) {
          tags.push_back(std::move(*tag));
          complete = channel == UpdateChannel::stable;
        }
      }
    }
  }

  std::stable_sort(tags.begin(), tags.end(), IsNewerVersion);
  tags.erase(std::unique(tags.begin(), tags.end()), tags.end());
  CheckResult manual;
  int attempts = 0;
  for (const auto& tag : tags) {
    if (!newer(tag) || attempts >= kMaximumAssetRequests) break;
    CheckResult selected;
    selected.tag = tag;
    selected.release_url = std::string(kGitHubOrigin) + std::string(kReleasePagePath) + tag;
    if (platform.os == ReleasePlatform::Os::linux_other) return selected;
    if (manual.tag.empty()) manual = selected;
    ++attempts;
    const auto assets = request(Kind::assets, kExpandedAssetsPath + tag, deadline);
    if (assets.result.error != CheckError::none) {
      if (assets.result.error == CheckError::timeout || assets.result.error == CheckError::proxy ||
          assets.result.error == CheckError::tls || assets.result.error == CheckError::rate_limited)
        break;
      continue;
    }
    ReadAssets(assets.body, platform, selected);
    if (selected.HasVerifiedAsset()) return selected;
  }
  if (complete && manual.tag.empty()) return {};

  // Only consult the API when the public pages were unavailable or failed
  // to provide a usable package. Keep a valid manual link if the API fails.
  auto api = request(Kind::api, kReleasesPath, deadline);
  auto result = api.result.error == CheckError::none
                    ? SelectRelease(current_version, api.body, channel, platform)
                    : std::move(api.result);
  if (!manual.tag.empty() && !result.HasVerifiedAsset() &&
      !IsNewerVersion(result.tag, manual.tag)) return manual;
  return result;
}

CheckResult CheckForUpdate(std::string_view current_version) {
  return CheckForUpdate(current_version, DefaultUpdateChannel(current_version));
}

CheckResult CheckForUpdate(std::string_view current_version, UpdateChannel channel) {
  return CheckForUpdate(current_version, channel, {});
}

CheckResult CheckForUpdate(std::string_view current_version, UpdateChannel channel,
                           const ConfigCenter::NetworkProxy& proxy) {
  const auto deadline = Clock::now() + kCheckDeadline;
  return detail::CheckGitHubReleases(
      current_version, channel, CurrentReleasePlatform(), deadline,
      [&](ReleaseDocumentKind kind, const std::string& path, Deadline until) {
        return FetchReleaseDocument(kind, path, until,
                                    "Farlink/" + std::string(current_version), proxy);
      });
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
  if (location.substr(0, 8) == "https://") return std::string(location);
  if (!location.empty() && location.front() == '/') {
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

DownloadResult DownloadStatus(DownloadError error, int http_status = 0) {
  DownloadResult result;
  result.error = error;
  result.http_status = http_status;
  return result;
}

DownloadResult DownloadTrustedHttps(
    std::string_view user_agent, std::string url, DownloadSink& sink,
    std::chrono::seconds timeout, const ConfigCenter::NetworkProxy& proxy) {
  for (int redirect = 0; redirect <= kMaxRedirects; ++redirect) {
    if (sink.cancel && sink.cancel->load(std::memory_order_acquire)) {
      return DownloadStatus(DownloadError::cancelled);
    }
    const auto parsed = ParseHttpsUrl(url);
    if (!parsed) return DownloadStatus(DownloadError::invalid_url);
    sink.written = 0;
    if (sink.memory) sink.memory->clear();
    if (sink.file) {
      sink.file->seekp(0);
    }

    static const auto initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (initialized != CURLE_OK) return DownloadStatus(DownloadError::network);
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> client(
        curl_easy_init(), curl_easy_cleanup);
    if (!client) return DownloadStatus(DownloadError::network);
    if (!ConfigureRoute(client.get(), url, proxy)) return DownloadStatus(DownloadError::network);
    std::string location;
    curl_easy_setopt(client.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(client.get(), CURLOPT_USERAGENT, std::string(user_agent).c_str());
    VerifyTls(client.get());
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
    if (sink.cancelled) return DownloadStatus(DownloadError::cancelled);
    if (sink.io_error) return DownloadStatus(DownloadError::io);
    if (sink.overflow) return DownloadStatus(DownloadError::http);
    long status = 0;
    curl_easy_getinfo(client.get(), CURLINFO_RESPONSE_CODE, &status);
    if (err == CURLE_OK && (status == 301 || status == 302 || status == 303 ||
                            status == 307 || status == 308)) {
      const std::string next = ResolveRedirect(url, location);
      if (next.empty() || !IsTrustedDownloadUrl(next)) {
        return DownloadStatus(DownloadError::invalid_url, static_cast<int>(status));
      }
      url = next;
      continue;
    }
    if (err != CURLE_OK) {
      return DownloadStatus(MapCheckError(TransportError(err)), static_cast<int>(status));
    }
    if (status != 200) {
      return DownloadStatus(DownloadError::http, static_cast<int>(status));
    }
    return DownloadStatus(DownloadError::none, 200);
  }
  return DownloadStatus(DownloadError::http);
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
    const std::function<void(DownloadProgress)>& on_progress, const ConfigCenter::NetworkProxy& proxy) {
  if (!release.HasVerifiedAsset()) {
    return DownloadStatus(DownloadError::invalid_url);
  }
  const std::string user_agent = "Farlink/" + std::string(current_version);

  std::string sums_body;
  DownloadSink sums_sink;
  sums_sink.memory = &sums_body;
  sums_sink.max_bytes = kMaxChecksumsBytes;
  sums_sink.cancel = &cancel;
  auto sums_res = DownloadTrustedHttps(user_agent, release.checksums_url,
                                       sums_sink, std::chrono::seconds(20), proxy);
  if (sums_res.error != DownloadError::none) return sums_res;

  const auto expected = ParseSha256Sums(sums_body, release.asset.name);
  if (!expected) {
    return DownloadStatus(DownloadError::checksum_missing);
  }

  std::error_code ec;
  std::filesystem::create_directories(staging_dir, ec);
  if (ec) return DownloadStatus(DownloadError::io);

  const auto part_path = staging_dir / (release.asset.name + ".part");
  const auto final_path = staging_dir / release.asset.name;
  std::filesystem::remove(part_path, ec);
  std::filesystem::remove(final_path, ec);

  {
    std::ofstream out(part_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return DownloadStatus(DownloadError::io);
    DownloadSink asset_sink;
    asset_sink.file = &out;
    asset_sink.max_bytes = kMaxAssetBytes;
    asset_sink.expected_total = release.asset.size_bytes;
    asset_sink.cancel = &cancel;
    asset_sink.on_progress = &on_progress;
    auto asset_res = DownloadTrustedHttps(user_agent, release.asset.download_url,
                                          asset_sink, kDownloadTimeout, proxy);
    out.flush();
    const bool stream_ok = out.good();
    out.close();
    if (asset_res.error != DownloadError::none) {
      std::filesystem::remove(part_path, ec);
      return asset_res;
    }
    if (!stream_ok) {
      std::filesystem::remove(part_path, ec);
      return DownloadStatus(DownloadError::io);
    }
  }

  const auto actual = ComputeFileSha256(part_path);
  if (!actual) {
    std::filesystem::remove(part_path, ec);
    return DownloadStatus(DownloadError::io);
  }
  if (*actual != *expected) {
    std::filesystem::remove(part_path, ec);
    return {DownloadError::checksum_mismatch, 0, {}, *expected, *actual};
  }

  std::filesystem::rename(part_path, final_path, ec);
  if (ec) {
    std::filesystem::remove(part_path, ec);
    return DownloadStatus(DownloadError::io);
  }
  return {DownloadError::none, 200, final_path, *expected, *actual};
}

}  // namespace crossdesk::updates

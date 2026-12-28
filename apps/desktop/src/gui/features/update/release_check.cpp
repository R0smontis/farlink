#include "github_release_client.h"

#include <nlohmann/json.hpp>

#include "release_order.h"

#if defined(_WIN32)
#include "platform/windows/executable_path.h"
#include "platform/windows/service/installation_directory.h"
#ifdef _MSC_VER
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#endif
#endif

namespace crossdesk::updates {
namespace {

constexpr std::string_view kReleasePage =
    "https://github.com/R0smontis/farlink/releases/tag/";

using namespace catalog;

constexpr std::string_view kDownloadPrefix =
    "https://github.com/R0smontis/farlink/releases/download/";

bool IsReleasePage(std::string_view url, std::string_view tag) {
  if (url.substr(0, kReleasePage.size()) != kReleasePage) return false;
  url.remove_prefix(kReleasePage.size());
  if (url == tag) return true;
  // GitHub can percent-encode the build metadata separator in the path.
  const auto plus = tag.find('+');
  return plus != tag.npos && url.size() == tag.size() + 2 &&
         url.substr(0, plus) == tag.substr(0, plus) &&
         url.substr(plus, 3) == "%2B" && url.substr(plus + 3) == tag.substr(plus + 1);
}

bool IsSafeAssetName(std::string_view name) {
  if (name.empty() || name.size() > 255) return false;
  if (name == "." || name == ".." || name.find("..") != name.npos) return false;
  for (char c : name) {
    if (c == '/' || c == '\\' || static_cast<unsigned char>(c) < 0x20) return false;
  }
  return true;
}

bool MatchesTagSegment(std::string_view segment, std::string_view tag) {
  if (segment == tag) return true;
  const auto plus = tag.find('+');
  return plus != tag.npos && segment.size() == tag.size() + 2 &&
         segment.substr(0, plus) == tag.substr(0, plus) &&
         segment.substr(plus, 3) == "%2B" &&
         segment.substr(plus + 3) == tag.substr(plus + 1);
}

bool IsReleaseDownloadUrl(std::string_view url, std::string_view tag,
                          std::string_view asset_name) {
  if (!IsSafeAssetName(asset_name)) return false;
  if (url.substr(0, kDownloadPrefix.size()) != kDownloadPrefix) return false;
  url.remove_prefix(kDownloadPrefix.size());
  const auto slash = url.find('/');
  if (slash == url.npos) return false;
  if (!MatchesTagSegment(url.substr(0, slash), tag)) return false;
  url.remove_prefix(slash + 1);
  return url == asset_name;
}

bool EqualsIgnoreCase(std::string_view value, std::string_view expected) {
  if (value.size() != expected.size()) return false;
  for (size_t i = 0; i < expected.size(); ++i) {
    char a = value[i];
    char b = expected[i];
    if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
    if (a != b) return false;
  }
  return true;
}

void ExtractPlatformAssets(const nlohmann::json& release, std::string_view tag,
                           const ReleasePlatform& platform, CheckResult& out) {
  const auto assets_it = release.find("assets");
  if (assets_it == release.end() || !assets_it->is_array()) return;
  const auto expected = detail::ExpectedAssets(platform, tag);
  if (expected.kind == UpdateAssetKind::none) return;

  UpdateAsset asset;
  std::string checksums_url;
  std::string checksums_name;

  for (const auto& item : *assets_it) {
    if (!item.is_object()) continue;
    const auto name_it = item.find("name");
    const auto url_it = item.find("browser_download_url");
    if (name_it == item.end() || !name_it->is_string() ||
        url_it == item.end() || !url_it->is_string()) {
      continue;
    }
    const std::string& name = name_it->get_ref<const std::string&>();
    const std::string& url = url_it->get_ref<const std::string&>();
    if (!IsReleaseDownloadUrl(url, tag, name)) continue;
    uint64_t size = 0;
    if (auto size_it = item.find("size");
        size_it != item.end() && size_it->is_number_unsigned()) {
      size = size_it->get<uint64_t>();
    }

    if (name == expected.checksums) {
      checksums_name = name;
      checksums_url = url;
      continue;
    }
    if (name == "SHA256SUMS" && checksums_url.empty()) {
      checksums_name = name;
      checksums_url = url;
      continue;
    }

    if (EqualsIgnoreCase(name, expected.filename) || EqualsIgnoreCase(name, expected.alternate)) {
      asset = {expected.kind, name, url, size};
    }
  }

  if (checksums_url.empty() || asset.kind == UpdateAssetKind::none) return;
  out.asset = std::move(asset);
  out.checksums_name = std::move(checksums_name);
  out.checksums_url = std::move(checksums_url);
}

}  // namespace

namespace detail {

PlatformAssets ExpectedAssets(const ReleasePlatform& platform, std::string_view tag) {
  PlatformAssets expected;
  std::string prefix;
  std::string suffix;
  if (platform.os == ReleasePlatform::Os::macos) {
    prefix = "farlink-macos-" + (platform.arch.empty() ? std::string("arm64") : platform.arch) + "-";
    suffix = ".dmg";
    expected.kind = UpdateAssetKind::macos_dmg;
    expected.checksums = "SHA256SUMS.macos.txt";
  } else if (platform.os == ReleasePlatform::Os::windows) {
    prefix = "farlink-windows-" + (platform.arch.empty() ? std::string("x64") : platform.arch) + "-";
    suffix = platform.portable ? "-portable.zip" : "-setup.exe";
    expected.kind = platform.portable ? UpdateAssetKind::windows_portable_zip
                                      : UpdateAssetKind::windows_setup_exe;
    expected.checksums = "SHA256SUMS.windows.txt";
  } else {
    return expected;
  }
  expected.filename = prefix + std::string(tag) + suffix;
  if (tag.starts_with('v')) expected.alternate = prefix + std::string(tag.substr(1)) + suffix;
  if (!IsSafeAssetName(expected.filename)) expected.filename.clear();
  if (!IsSafeAssetName(expected.alternate)) expected.alternate.clear();
  return expected;
}

}  // namespace detail

bool IsWindowsSetupInstall(const std::filesystem::path& directory,
                           const std::filesystem::path& program_files,
                           const std::filesystem::path& local_app_data) {
  if (directory.empty()) return false;
  const auto matches = [&directory](const std::filesystem::path& path) {
#ifdef _WIN32
    return platform::SameWindowsPath(directory, path);
#else
    return directory == path;
#endif
  };
  if ((!program_files.empty() && matches(program_files / "Farlink")) ||
      (!local_app_data.empty() && matches(local_app_data / "Programs" / "Farlink"))) return true;
  std::error_code ec;
  return std::filesystem::is_regular_file(directory / "unins000.exe", ec);
}

ReleasePlatform CurrentReleasePlatform() {
  ReleasePlatform p;
#if defined(__APPLE__)
  p.os = ReleasePlatform::Os::macos;
#if defined(__arm64__) || defined(__aarch64__)
  p.arch = "arm64";
#else
  p.arch = "x86_64";
#endif
#elif defined(_WIN32)
  p.os = ReleasePlatform::Os::windows;
#if defined(_M_ARM64) || defined(__aarch64__)
  p.arch = "arm64";
#else
  p.arch = "x64";
#endif
  const std::filesystem::path executable(platform::CurrentExecutablePath());
  p.portable = !IsWindowsSetupInstall(executable.parent_path(),
      platform::FarlinkKnownFolder(FOLDERID_ProgramFiles),
      platform::FarlinkKnownFolder(FOLDERID_LocalAppData));
#else
  p.os = ReleasePlatform::Os::linux_other;
#endif
  return p;
}

bool IsTrustedDownloadUrl(std::string_view url) {
  constexpr std::string_view kHttps = "https://";
  if (url.substr(0, kHttps.size()) != kHttps) return false;
  url.remove_prefix(kHttps.size());
  const auto path_pos = url.find('/');
  if (path_pos == url.npos || path_pos == 0) return false;
  std::string_view authority = url.substr(0, path_pos);
  if (authority.find('@') != authority.npos) return false;
  const auto colon = authority.find(':');
  if (colon != authority.npos) {
    if (authority.substr(colon + 1) != "443") return false;
    authority = authority.substr(0, colon);
  }
  std::string host(authority);
  for (char& c : host) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return host == "github.com" ||
         host == "objects.githubusercontent.com" ||
         host == "release-assets.githubusercontent.com" ||
         host == "github-releases.githubusercontent.com" ||
         host == "codeload.github.com";
}

std::optional<std::string> ParseSha256Sums(std::string_view text,
                                           std::string_view asset_name) {
  if (!IsSafeAssetName(asset_name)) return std::nullopt;
  size_t pos = 0;
  while (pos < text.size()) {
    auto end = text.find('\n', pos);
    if (end == text.npos) end = text.size();
    std::string_view line = text.substr(pos, end - pos);
    pos = end < text.size() ? end + 1 : end;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.size() < 66) continue;
    std::string digest;
    digest.reserve(64);
    bool valid_hex = true;
    for (size_t i = 0; i < 64; ++i) {
      const char c = line[i];
      if (c >= '0' && c <= '9') digest.push_back(c);
      else if (c >= 'a' && c <= 'f') digest.push_back(c);
      else if (c >= 'A' && c <= 'F') digest.push_back(static_cast<char>(c - 'A' + 'a'));
      else { valid_hex = false; break; }
    }
    if (!valid_hex) continue;
    if (line[64] != ' ' && line[64] != '\t') continue;
    size_t name_start = 65;
    while (name_start < line.size() &&
           (line[name_start] == ' ' || line[name_start] == '\t')) {
      ++name_start;
    }
    if (name_start < line.size() && line[name_start] == '*') ++name_start;
    std::string_view file = line.substr(name_start);
    if (file.substr(0, 2) == "./") file.remove_prefix(2);
    if (file == asset_name) return digest;
  }
  return std::nullopt;
}

bool CheckResult::IsUpdateFor(std::string_view current_version) const {
  Version candidate, current;
  return error == CheckError::none && checked_version == current_version &&
         ParseVersion(current_version, current) && ParseVersion(tag, candidate) &&
         IsUpgrade(candidate, published_at, current, installed_published_at);
}

UpdateChannel DefaultUpdateChannel(std::string_view current_version) {
  Version current;
  return ParseVersion(current_version, current) && !current.prerelease.empty()
             ? UpdateChannel::beta
             : UpdateChannel::stable;
}

CheckResult SelectRelease(std::string_view current_version, std::string_view json) {
  return SelectRelease(current_version, json, DefaultUpdateChannel(current_version));
}

CheckResult SelectRelease(std::string_view current_version, std::string_view json,
                          const ReleasePlatform& platform) {
  return SelectRelease(current_version, json, DefaultUpdateChannel(current_version),
                       platform);
}

CheckResult SelectRelease(std::string_view current_version, std::string_view json,
                          UpdateChannel channel) {
  return SelectRelease(current_version, json, channel, CurrentReleasePlatform());
}

CheckResult SelectRelease(std::string_view current_version, std::string_view json,
                          UpdateChannel channel, const ReleasePlatform& platform) {
  Version current;
  CheckResult result;
  if (!ParseVersion(current_version, current)) {
    result.error = CheckError::invalid_version;
    return result;
  }

  const auto releases = nlohmann::json::parse(json, nullptr, false);
  if (!releases.is_array()) {
    result.error = CheckError::invalid_response;
    return result;
  }

  Tags tags;
  for (size_t i = 0; i < releases.size(); ++i) {
    const auto& release = releases[i];
    if (!release.is_object()) continue;
    const auto draft = release.find("draft");
    const auto prerelease = release.find("prerelease");
    const auto tag_name = release.find("tag_name");
    const auto html_url = release.find("html_url");
    if (draft == release.end() || !draft->is_boolean() || draft->get<bool>() ||
        prerelease == release.end() || !prerelease->is_boolean() ||
        tag_name == release.end() || !tag_name->is_string() ||
        html_url == release.end() || !html_url->is_string()) continue;

    const auto& candidate = tag_name->get_ref<const std::string&>();
    const auto& page = html_url->get_ref<const std::string&>();
    if (!IsValidVersion(candidate) || !IsReleasePage(page, candidate)) continue;
    const auto date = release.find("published_at");
    const auto published = date != release.end() && date->is_string()
        ? PublicationTime(date->get_ref<const std::string&>()) : 0;
    tags.push_back({candidate, prerelease->get<bool>(), published, i});
  }

  const auto selection = SelectUpdates(current_version, channel == UpdateChannel::beta, tags);
  for (const auto& candidate : selection.updates) {
    const auto& release = releases[candidate.source_index];
    CheckResult next;
    next.tag = candidate.tag;
    next.release_url = release.at("html_url").get_ref<const std::string&>();
    next.checked_version = current_version;
    next.installed_published_at = selection.installed;
    next.published_at = candidate.published;
    ExtractPlatformAssets(release, candidate.tag, platform, next);
    // A newer release may still be uploading packages for this platform.
    // Keep a manual release page only if no verified update is available.
    if (next.HasVerifiedAsset()) return next;
    if (result.tag.empty()) result = std::move(next);
  }
  return result;
}

}  // namespace crossdesk::updates

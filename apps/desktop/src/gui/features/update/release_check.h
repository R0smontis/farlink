#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include "config_center.h"

namespace crossdesk::updates {

inline constexpr auto kCheckDeadline = std::chrono::seconds(8);
inline constexpr auto kDownloadTimeout = std::chrono::seconds(300);

enum class CheckError {
  none,
  invalid_version,
  network,
  timeout,
  tls,
  rate_limited,
  http,
  invalid_response,
  proxy,
};

enum class UpdateAssetKind {
  none,
  macos_dmg,
  windows_setup_exe,
  windows_portable_zip,
};

enum class UpdateChannel {
  stable,
  beta,
};

struct ReleasePlatform {
  enum class Os { macos, windows, linux_other };
  Os os = Os::linux_other;
  std::string arch;
  bool portable = false;
};

struct UpdateAsset {
  UpdateAssetKind kind = UpdateAssetKind::none;
  std::string name;
  std::string download_url;
  uint64_t size_bytes = 0;
};

struct CheckResult {
  CheckError error = CheckError::none;
  int http_status = 0;
  std::string tag;
  std::string release_url;
  UpdateAsset asset;
  std::string checksums_url;
  std::string checksums_name;
  // Publication dates are only meaningful for the exact installation checked.
  std::string checked_version;
  uint64_t installed_published_at = 0;
  uint64_t published_at = 0;

  bool IsUpdateFor(std::string_view current_version) const;

  bool HasVerifiedAsset() const {
    return asset.kind != UpdateAssetKind::none && !asset.name.empty() &&
           !asset.download_url.empty() && !checksums_url.empty();
  }
};

enum class DownloadError {
  none,
  cancelled,
  invalid_url,
  network,
  timeout,
  tls,
  http,
  io,
  checksum_missing,
  checksum_mismatch,
};

struct DownloadProgress {
  uint64_t downloaded = 0;
  uint64_t total = 0;
};

struct DownloadResult {
  DownloadError error = DownloadError::none;
  int http_status = 0;
  std::filesystem::path file_path;
  std::string expected_sha256;
  std::string actual_sha256;
};

// Setup and portable packages contain the same executable. An uninstaller
// also identifies a custom installation outside the two default locations.
bool IsWindowsSetupInstall(const std::filesystem::path& directory,
                           const std::filesystem::path& program_files,
                           const std::filesystem::path& local_app_data);
ReleasePlatform CurrentReleasePlatform();

// Validates that a download or redirect URL uses HTTPS on an allowed GitHub
// release/CDN host.
bool IsTrustedDownloadUrl(std::string_view url);

// Parses SHA256SUMS lines ("<64-hex>  <filename>" or "<64-hex> *<filename>")
// and returns the normalized lowercase 64-hex digest for `asset_name`.
std::optional<std::string> ParseSha256Sums(std::string_view text,
                                           std::string_view asset_name);

// Computes the lowercase hex SHA-256 digest of a local file in streaming chunks.
std::optional<std::string> ComputeFileSha256(const std::filesystem::path& path);

// Chooses the beta channel for a prerelease build and the stable channel for
// a stable build. Invalid versions fall back to stable; selection still
// reports the invalid version to the caller.
UpdateChannel DefaultUpdateChannel(std::string_view current_version);

// Prefer the highest newer release with a platform package and checksum.
// Otherwise keep the highest eligible manual release page. A successful
// result with an empty tag means no newer release on this channel.
CheckResult SelectRelease(std::string_view current_version,
                          std::string_view json);
CheckResult SelectRelease(std::string_view current_version,
                          std::string_view json,
                          const ReleasePlatform& platform);
CheckResult SelectRelease(std::string_view current_version,
                          std::string_view json, UpdateChannel channel);
CheckResult SelectRelease(std::string_view current_version,
                          std::string_view json, UpdateChannel channel,
                          const ReleasePlatform& platform);

// Synchronous transport entry points. Call off the GUI thread.
CheckResult CheckForUpdate(std::string_view current_version);
CheckResult CheckForUpdate(std::string_view current_version,
                           UpdateChannel channel);
CheckResult CheckForUpdate(std::string_view current_version, UpdateChannel channel,
                           const ConfigCenter::NetworkProxy& proxy);
DownloadResult DownloadVerifiedRelease(
    std::string_view current_version, const CheckResult& release,
    const std::filesystem::path& staging_dir, const std::atomic<bool>& cancel,
    const std::function<void(DownloadProgress)>& on_progress,
    const ConfigCenter::NetworkProxy& proxy = {});

}  // namespace crossdesk::updates

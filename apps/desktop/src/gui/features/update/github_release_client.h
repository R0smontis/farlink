#pragma once

#include "release_check.h"

namespace crossdesk::updates::detail {

struct PlatformAssets {
  UpdateAssetKind kind = UpdateAssetKind::none;
  std::string filename;
  std::string alternate;
  std::string checksums;
};
PlatformAssets ExpectedAssets(const ReleasePlatform& platform, std::string_view tag);

// Keep HTTP separate so tests can replay GitHub responses without a network.
enum class ReleaseDocumentKind { releases, assets, atom, latest, api };
struct ReleaseDocument {
  CheckResult result;
  std::string body;
  std::string location;
};

using Deadline = std::chrono::steady_clock::time_point;
using FetchDocument = std::function<ReleaseDocument(
    ReleaseDocumentKind kind, const std::string& path, Deadline deadline)>;

CheckResult CheckGitHubReleases(std::string_view current_version, UpdateChannel channel,
                                const ReleasePlatform& platform, Deadline deadline,
                                const FetchDocument& fetch);

}  // namespace crossdesk::updates::detail

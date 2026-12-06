#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "release_check.h"

namespace crossdesk::updates {

struct InstallLaunchResult {
  bool launched = false;
  std::string error;
};

// Returns true when the current installation supports silent staged replacement
// for the given verified release asset (e.g., writable .app bundle on macOS,
// Inno Setup / portable directory on Windows).
bool CanAutoInstall(UpdateAssetKind kind);

// Returns a staging directory suitable for downloading & applying updates.
std::filesystem::path UpdateStagingDirectory(const std::filesystem::path& cache_dir,
                                             std::string_view tag);

// Spawns a detached helper process that waits for the current Farlink PID to
// exit, verifies the package and replacement against target_tag, and relaunches
// only after the target installation has been replaced successfully.
InstallLaunchResult LaunchStagedInstall(const std::filesystem::path& asset_path,
                                        UpdateAssetKind kind,
                                        std::string_view target_tag);

}  // namespace crossdesk::updates

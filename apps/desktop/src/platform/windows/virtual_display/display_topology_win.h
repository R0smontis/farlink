#ifndef FARLINK_DISPLAY_TOPOLOGY_WIN_H_
#define FARLINK_DISPLAY_TOPOLOGY_WIN_H_

#include <Windows.h>
#include <wingdi.h>

#include <filesystem>
#include <string>
#include <vector>

#include "super_screen_policy.h"

namespace crossdesk {

struct DisplayTopologySnapshot {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
};

struct SuperScreenTopology {
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  std::wstring device_name;
  super_screen_policy::Mode mode;
};

bool QueryActiveDisplayTopology(DisplayTopologySnapshot* topology,
                                std::string* error = nullptr);
bool RestorePhysicalDisplayTopology(const DisplayTopologySnapshot& topology,
                                    std::string* error = nullptr);
bool HasActivePhysicalDisplay();
bool IsActivePrimaryDisplay(const std::wstring& device_name);
bool ConfigureVirtualPrimaryDisplay(const std::wstring& device_name,
                                    const super_screen_policy::Mode& requested,
                                    SuperScreenTopology* topology,
                                    std::string* error = nullptr);
bool ConfigureVirtualOnlyTopology(const SuperScreenTopology& topology,
                                  std::string* error = nullptr);

super_screen_policy::RecoveryRecord MakeRecoveryRecord(
    const DisplayTopologySnapshot& topology, std::string driver,
    std::string driver_id, super_screen_policy::Mode mode, bool virtual_device_owned);
bool ParseRecoveryRecord(const super_screen_policy::RecoveryRecord& record,
                         DisplayTopologySnapshot* topology,
                         std::string* error = nullptr);
bool SaveSuperScreenRecovery(const std::filesystem::path& path,
                             const super_screen_policy::RecoveryRecord& record,
                             std::string* error = nullptr);
bool LoadSuperScreenRecovery(const std::filesystem::path& path,
                             super_screen_policy::RecoveryRecord* record,
                             std::string* error = nullptr);
void DeleteSuperScreenRecovery(const std::filesystem::path& path);

}  // namespace crossdesk

#endif

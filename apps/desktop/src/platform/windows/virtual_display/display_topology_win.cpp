#include "display_topology_win.h"

#include <Windows.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <system_error>
#include <utility>

#include "usbmmidd_virtual_display.h"

namespace crossdesk {
namespace {
using Json = nlohmann::json;

void SetError(std::string* error, std::string message) {
  if (error) *error = std::move(message);
}

bool QuerySourceName(const DISPLAYCONFIG_PATH_INFO& path,
                     std::wstring* device_name) {
  DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
  source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
  source.header.size = sizeof(source);
  source.header.adapterId = path.sourceInfo.adapterId;
  source.header.id = path.sourceInfo.id;
  if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) return false;
  if (device_name) *device_name = source.viewGdiDeviceName;
  return true;
}

bool IsPhysicalPath(const DISPLAYCONFIG_PATH_INFO& path) {
  if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE) || !path.targetInfo.targetAvailable ||
      path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED ||
      path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL)
    return false;
  // MttVDD and some other IDDs advertise an HDMI connector. Require an
  // independently identified physical source before giving up the last IDD.
  std::wstring name;
  if (!QuerySourceName(path, &name)) return false;
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW adapter{};
    adapter.cb = sizeof(adapter);
    if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) return false;
    if (_wcsicmp(name.c_str(), adapter.DeviceName) == 0)
      return (adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
             !(adapter.StateFlags & (DISPLAY_DEVICE_MIRRORING_DRIVER | DISPLAY_DEVICE_REMOTE)) &&
             !KnownVirtualDisplayDriver(adapter);
  }
}

bool IsSourceMode(const DISPLAYCONFIG_MODE_INFO& mode) {
  return mode.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
}
bool IsTargetMode(const DISPLAYCONFIG_MODE_INFO& mode) {
  return mode.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
}

std::string Hex(const void* data, size_t bytes) {
  constexpr char kHex[] = "0123456789abcdef";
  const auto* input = static_cast<const uint8_t*>(data);
  std::string result(bytes * 2, '0');
  for (size_t i = 0; i < bytes; ++i) {
    result[2 * i] = kHex[input[i] >> 4];
    result[2 * i + 1] = kHex[input[i] & 15];
  }
  return result;
}

int HexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool Unhex(const std::string& text, void* destination, size_t bytes) {
  if (text.size() != bytes * 2) return false;
  auto* output = static_cast<uint8_t*>(destination);
  for (size_t i = 0; i < bytes; ++i) {
    const int hi = HexDigit(text[2 * i]);
    const int lo = HexDigit(text[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    output[i] = static_cast<uint8_t>((hi << 4) | lo);
  }
  return true;
}

bool AtomicWrite(const std::filesystem::path& path, const std::string& contents,
                 std::string* error) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec) {
    SetError(error, "super_screen_recovery_directory_failed:" + ec.message());
    return false;
  }
  const auto temporary = path.wstring() + L".tmp";
  HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    SetError(error, "super_screen_recovery_write_failed:" +
                         std::to_string(GetLastError()));
    return false;
  }
  DWORD written = 0;
  const bool ok = WriteFile(file, contents.data(),
                            static_cast<DWORD>(contents.size()), &written,
                            nullptr) && written == contents.size() &&
                  FlushFileBuffers(file);
  const DWORD code = ok ? ERROR_SUCCESS : GetLastError();
  CloseHandle(file);
  if (!ok || !MoveFileExW(temporary.c_str(), path.c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    const DWORD move_error = ok ? GetLastError() : code;
    DeleteFileW(temporary.c_str());
    SetError(error, "super_screen_recovery_write_failed:" +
                         std::to_string(move_error));
    return false;
  }
  return true;
}

}  // namespace

bool QueryActiveDisplayTopology(DisplayTopologySnapshot* topology,
                                std::string* error) {
  if (!topology) {
    SetError(error, "super_screen_topology_argument_invalid");
    return false;
  }
  for (int attempt = 0; attempt < 5; ++attempt) {
    UINT32 path_count = 0, mode_count = 0;
    LONG rc = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count,
                                          &mode_count);
    if (rc != ERROR_SUCCESS) {
      SetError(error, "super_screen_topology_query_failed:" + std::to_string(rc));
      return false;
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
    UINT32 actual_paths = path_count, actual_modes = mode_count;
    rc = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &actual_paths, paths.data(),
                            &actual_modes, modes.data(), nullptr);
    if (rc == ERROR_INSUFFICIENT_BUFFER) continue;
    if (rc != ERROR_SUCCESS) {
      SetError(error, "super_screen_topology_query_failed:" + std::to_string(rc));
      return false;
    }
    paths.resize(actual_paths);
    modes.resize(actual_modes);
    *topology = {std::move(paths), std::move(modes)};
    return true;
  }
  SetError(error, "super_screen_topology_changed_during_query");
  return false;
}

bool HasActivePhysicalDisplay() {
  DisplayTopologySnapshot current;
  if (!QueryActiveDisplayTopology(&current)) return false;
  return std::any_of(current.paths.begin(), current.paths.end(), IsPhysicalPath);
}

bool IsActivePrimaryDisplay(const std::wstring& device_name) {
  if (device_name.empty()) return false;
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW display{};
    display.cb = sizeof(display);
    if (!EnumDisplayDevicesW(nullptr, index, &display, 0)) break;
    if (_wcsicmp(display.DeviceName, device_name.c_str()) == 0)
      return (display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
             (display.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE);
  }
  return false;
}

bool RestorePhysicalDisplayTopology(const DisplayTopologySnapshot& topology,
                                    std::string* error) {
  if (topology.paths.empty()) {
    SetError(error, "super_screen_topology_backup_empty");
    return false;
  }
  const auto wait_for_physical = [] {
    for (int i = 0; i < 16; ++i) {
      if (HasActivePhysicalDisplay()) return true;
      Sleep(125);
    }
    return HasActivePhysicalDisplay();
  };
  const LONG rc = SetDisplayConfig(
      static_cast<UINT32>(topology.paths.size()),
      const_cast<DISPLAYCONFIG_PATH_INFO*>(topology.paths.data()),
      static_cast<UINT32>(topology.modes.size()),
      const_cast<DISPLAYCONFIG_MODE_INFO*>(topology.modes.data()),
      SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
  if (rc == ERROR_SUCCESS && wait_for_physical()) return true;
  // After a reboot or GPU re-enumeration the recorded adapter LUIDs may no
  // longer exist. Our temporary layout was never saved to the CCD database.
  if (SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_USE_DATABASE_CURRENT) ==
          ERROR_SUCCESS && wait_for_physical()) return true;
  if (SetDisplayConfig(0, nullptr, 0, nullptr, SDC_APPLY | SDC_TOPOLOGY_EXTEND) ==
          ERROR_SUCCESS && wait_for_physical()) return true;
  SetError(error, rc == ERROR_SUCCESS ? "super_screen_physical_display_not_restored"
      : "super_screen_topology_restore_failed:" + std::to_string(rc));
  return false;
}

bool ConfigureVirtualPrimaryDisplay(const std::wstring& device_name,
                                    const super_screen_policy::Mode& requested,
                                    SuperScreenTopology* output,
                                    std::string* error) {
  if (!output || device_name.empty() || requested.width <= 0 ||
      requested.height <= 0 || requested.refresh_hz <= 0) {
    SetError(error, "super_screen_virtual_display_unavailable");
    return false;
  }
  DisplayTopologySnapshot current;
  if (!QueryActiveDisplayTopology(&current, error)) return false;
  size_t virtual_path = current.paths.size();
  for (size_t i = 0; i < current.paths.size(); ++i) {
    std::wstring source;
    if (IsPhysicalPath(current.paths[i]) ||
        !QuerySourceName(current.paths[i], &source) ||
        _wcsicmp(source.c_str(), device_name.c_str()) != 0)
      continue;
    virtual_path = i;
    break;
  }
  if (virtual_path == current.paths.size()) {
    SetError(error, "super_screen_virtual_display_not_attached");
    return false;
  }
  auto paths = std::move(current.paths);
  auto modes = std::move(current.modes);
  auto& target_path = paths[virtual_path];
  if (target_path.sourceInfo.modeInfoIdx >= modes.size() ||
      !IsSourceMode(modes[target_path.sourceInfo.modeInfoIdx])) {
    SetError(error, "super_screen_virtual_source_mode_missing");
    return false;
  }
  // CCD requires one mode per (adapter, source). Cloned monitors share an
  // index, so move each source just once and never overwrite a shared one.
  auto& source = modes[target_path.sourceInfo.modeInfoIdx];
  for (const auto& path : paths) {
    if (&path != &target_path &&
        path.sourceInfo.modeInfoIdx == target_path.sourceInfo.modeInfoIdx) {
      SetError(error, "super_screen_virtual_source_cloned");
      return false;
    }
  }
  LONG min_left = 0;
  for (const auto& mode : modes) {
    if (IsSourceMode(mode) && &mode != &source)
      min_left = (std::min)(min_left, mode.sourceMode.position.x);
  }
  const int64_t x_offset = static_cast<int64_t>(requested.width) - min_left;
  for (auto& mode : modes) {
    if (!IsSourceMode(mode) || &mode == &source) continue;
    const int64_t x = mode.sourceMode.position.x + x_offset;
    if (x > (std::numeric_limits<LONG>::max)()) {
      SetError(error, "super_screen_topology_position_overflow");
      return false;
    }
    mode.sourceMode.position.x = static_cast<LONG>(x);
  }
  source.sourceMode.width = static_cast<UINT32>(requested.width);
  source.sourceMode.height = static_cast<UINT32>(requested.height);
  source.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
  source.sourceMode.position = {0, 0};
  const LONG rc = SetDisplayConfig(
      static_cast<UINT32>(paths.size()), paths.data(),
      static_cast<UINT32>(modes.size()), modes.data(),
      SDC_VALIDATE | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
  if (rc != ERROR_SUCCESS) {
    SetError(error, "super_screen_primary_topology_validation_failed:" +
                         std::to_string(rc));
    return false;
  }
  const LONG apply = SetDisplayConfig(
      static_cast<UINT32>(paths.size()), paths.data(),
      static_cast<UINT32>(modes.size()), modes.data(),
      SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
  if (apply != ERROR_SUCCESS) {
    SetError(error, "super_screen_primary_topology_failed:" +
                         std::to_string(apply));
    return false;
  }
  if (!IsActivePrimaryDisplay(device_name)) {
    SetError(error, "super_screen_virtual_display_not_primary");
    return false;
  }
  *output = {std::move(paths), std::move(modes), device_name, requested};
  return true;
}

bool ConfigureVirtualOnlyTopology(const SuperScreenTopology& topology,
                                  std::string* error) {
  if (topology.device_name.empty() || topology.paths.empty()) {
    SetError(error, "super_screen_virtual_only_topology_empty");
    return false;
  }
  const auto found = std::find_if(topology.paths.begin(), topology.paths.end(),
      [&](const DISPLAYCONFIG_PATH_INFO& path) {
        std::wstring source;
        return !IsPhysicalPath(path) && QuerySourceName(path, &source) &&
               _wcsicmp(source.c_str(), topology.device_name.c_str()) == 0;
      });
  if (found == topology.paths.end() ||
      found->sourceInfo.modeInfoIdx >= topology.modes.size() ||
      found->targetInfo.modeInfoIdx >= topology.modes.size() ||
      !IsSourceMode(topology.modes[found->sourceInfo.modeInfoIdx]) ||
      !IsTargetMode(topology.modes[found->targetInfo.modeInfoIdx])) {
    SetError(error, "super_screen_virtual_only_path_unavailable");
    return false;
  }
  DISPLAYCONFIG_PATH_INFO path = *found;
  DISPLAYCONFIG_MODE_INFO source = topology.modes[path.sourceInfo.modeInfoIdx];
  DISPLAYCONFIG_MODE_INFO target = topology.modes[path.targetInfo.modeInfoIdx];
  source.sourceMode.width = static_cast<UINT32>(topology.mode.width);
  source.sourceMode.height = static_cast<UINT32>(topology.mode.height);
  source.sourceMode.position = {0, 0};
  path.sourceInfo.modeInfoIdx = 0;
  path.targetInfo.modeInfoIdx = 1;
  path.flags |= DISPLAYCONFIG_PATH_ACTIVE;
  DISPLAYCONFIG_MODE_INFO modes[] = {source, target};
  const LONG validate = SetDisplayConfig(
      1, &path, 2, modes,
      SDC_VALIDATE | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
  if (validate != ERROR_SUCCESS) {
    SetError(error, "super_screen_topology_validation_failed:" +
                         std::to_string(validate));
    return false;
  }
  const LONG rc = SetDisplayConfig(
      1, &path, 2, modes,
      SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES);
  if (rc != ERROR_SUCCESS) {
    SetError(error, "super_screen_topology_switch_failed:" +
                         std::to_string(rc));
    return false;
  }
  return IsActivePrimaryDisplay(topology.device_name);
}

super_screen_policy::RecoveryRecord MakeRecoveryRecord(
    const DisplayTopologySnapshot& topology, std::string driver,
    std::string driver_id, super_screen_policy::Mode mode, bool virtual_device_owned) {
  super_screen_policy::RecoveryRecord result;
  result.driver = std::move(driver);
  result.driver_id = std::move(driver_id);
  result.path_count = static_cast<int>(topology.paths.size());
  result.mode_count = static_cast<int>(topology.modes.size());
  result.applied = mode;
  result.virtual_device_owned = virtual_device_owned;
  result.paths_hex = Hex(topology.paths.data(), topology.paths.size() * sizeof(DISPLAYCONFIG_PATH_INFO));
  result.modes_hex = Hex(topology.modes.data(), topology.modes.size() * sizeof(DISPLAYCONFIG_MODE_INFO));
  return result;
}

bool ParseRecoveryRecord(const super_screen_policy::RecoveryRecord& record,
                         DisplayTopologySnapshot* topology,
                         std::string* error) {
  if (!topology || record.path_count <= 0 || record.path_count > 256 ||
      record.mode_count < 0 || record.mode_count > 1024 ||
      record.paths_hex.size() != static_cast<size_t>(record.path_count) * sizeof(DISPLAYCONFIG_PATH_INFO) * 2 ||
      record.modes_hex.size() != static_cast<size_t>(record.mode_count) * sizeof(DISPLAYCONFIG_MODE_INFO) * 2) {
    SetError(error, "super_screen_topology_backup_invalid");
    return false;
  }
  DisplayTopologySnapshot decoded;
  decoded.paths.resize(record.path_count);
  decoded.modes.resize(record.mode_count);
  if (!Unhex(record.paths_hex, decoded.paths.data(), decoded.paths.size() * sizeof(DISPLAYCONFIG_PATH_INFO)) ||
      !Unhex(record.modes_hex, decoded.modes.data(), decoded.modes.size() * sizeof(DISPLAYCONFIG_MODE_INFO))) {
    SetError(error, "super_screen_topology_backup_invalid");
    return false;
  }
  for (const auto& path : decoded.paths) {
    if (path.sourceInfo.modeInfoIdx != DISPLAYCONFIG_PATH_MODE_IDX_INVALID &&
        path.sourceInfo.modeInfoIdx >= decoded.modes.size()) {
      SetError(error, "super_screen_topology_backup_invalid");
      return false;
    }
    if (path.targetInfo.modeInfoIdx != DISPLAYCONFIG_PATH_MODE_IDX_INVALID &&
        path.targetInfo.modeInfoIdx >= decoded.modes.size()) {
      SetError(error, "super_screen_topology_backup_invalid");
      return false;
    }
  }
  *topology = std::move(decoded);
  return true;
}

bool SaveSuperScreenRecovery(const std::filesystem::path& path,
                             const super_screen_policy::RecoveryRecord& record,
                             std::string* error) {
  if (record.path_count <= 0 || record.path_count > 256 ||
      record.mode_count < 0 || record.mode_count > 1024 ||
      record.paths_hex.empty() || record.paths_hex.size() > 4 * 1024 * 1024 ||
      record.modes_hex.size() > 16 * 1024 * 1024) {
    SetError(error, "super_screen_topology_backup_invalid");
    return false;
  }
  DisplayTopologySnapshot validated;
  if (!ParseRecoveryRecord(record, &validated, error)) return false;
  try {
    return AtomicWrite(path, record.ToJson().dump(2), error);
  } catch (const std::exception&) {
    SetError(error, "super_screen_recovery_serialize_failed");
    return false;
  }
}

bool LoadSuperScreenRecovery(const std::filesystem::path& path,
                             super_screen_policy::RecoveryRecord* record,
                             std::string* error) {
  if (!record) {
    SetError(error, "super_screen_recovery_argument_invalid");
    return false;
  }
  try {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size == 0 || size > 24 * 1024 * 1024) {
      SetError(error, "super_screen_recovery_record_unavailable");
      return false;
    }
    std::ifstream input(path, std::ios::binary);
    const Json json = Json::parse(input, nullptr, false);
    if (json.is_discarded() || !super_screen_policy::RecoveryRecord::FromJson(json, record)) {
      SetError(error, "super_screen_recovery_record_invalid");
      return false;
    }
    DisplayTopologySnapshot validated;
    return ParseRecoveryRecord(*record, &validated, error);
  } catch (const std::exception&) {
    SetError(error, "super_screen_recovery_record_invalid");
    return false;
  }
}

void DeleteSuperScreenRecovery(const std::filesystem::path& path) {
  std::error_code ignored;
  std::filesystem::remove(path, ignored);
  std::filesystem::remove(path.wstring() + L".tmp", ignored);
}

}  // namespace crossdesk

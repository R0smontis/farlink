/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "usbmmidd_virtual_display.h"

// clang-format off
#include <Windows.h>
#include <initguid.h>  // defines GUID_DEVCLASS_DISPLAY in this unit
#include <SetupAPI.h>
#include <devguid.h>
// clang-format on

#include <algorithm>
#include <cwchar>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "display_readiness_poll.h"
#include "rd_log.h"
#include "../screen_capturer/display_presence.h"

namespace crossdesk {

namespace {

constexpr DWORD kInstallerPollIntervalMs = 250;
constexpr DWORD kDriverInstallTimeoutMs = 90 * 1000;
constexpr DWORD kInstallerCommandTimeoutMs = 20 * 1000;

constexpr wchar_t kUsbmmiddMonitorRegistryPath[] =
    L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\WUDF\\Services\\usbmmIdd\\Parameters\\Monitors";

std::string Narrow(const std::wstring& value) {
  if (value.empty()) return {};
  const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                       static_cast<int>(value.size()), nullptr,
                                       0, nullptr, nullptr);
  std::string result(static_cast<size_t>((std::max)(size, 0)), '\0');
  if (size > 0) {
    WideCharToMultiByte(CP_UTF8, 0, value.data(),
                        static_cast<int>(value.size()), result.data(), size,
                        nullptr, nullptr);
  }
  return result;
}

void SetError(std::string* error, const std::string& message) {
  if (error != nullptr) *error = message;
}

std::filesystem::path CurrentExecutableDirectory() {
  wchar_t module_path[MAX_PATH] = {0};
  const DWORD length = GetModuleFileNameW(nullptr, module_path, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) return {};
  return std::filesystem::path(module_path).parent_path();
}

struct UsbmmiddAdapter {
  std::wstring device_name;  // \\.\DISPLAYn
  bool attached_to_desktop = false;
};

std::vector<UsbmmiddAdapter> EnumerateUsbmmiddAdapters() {
  std::vector<UsbmmiddAdapter> adapters;
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW device{};
    device.cb = sizeof(device);
    if (!EnumDisplayDevicesW(nullptr, index, &device, 0)) break;
    if (!IsUsbmmiddAdapter(device.DeviceString, device.DeviceID)) continue;
    UsbmmiddAdapter adapter;
    adapter.device_name = device.DeviceName;
    adapter.attached_to_desktop =
        (device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0;
    adapters.push_back(std::move(adapter));
  }
  return adapters;
}

int CountPluggedUsbmmiddMonitors() {
  int count = 0;
  for (const auto& adapter : EnumerateUsbmmiddAdapters()) {
    if (adapter.attached_to_desktop ||
        HasConnectedDisplayMonitor(adapter.device_name.c_str())) ++count;
  }
  return count;
}

// Runs "<installer> <arguments>" hidden with the package folder as the
// working directory (the installer resolves usbmmIdd.dll relative to it).
bool RunUsbmmiddInstaller(const UsbmmiddPackage& package,
                          const std::wstring& arguments, DWORD timeout_ms,
                          std::string* error) {
  if (!package.Available()) {
    SetError(error, "usbmmidd_package_missing");
    return false;
  }
  std::wstring command_line =
      L"\"" + package.installer.wstring() + L"\" " + arguments;
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  const std::wstring working_directory = package.directory.wstring();
  if (!CreateProcessW(package.installer.c_str(), command_line.data(), nullptr,
                      nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                      working_directory.c_str(), &startup, &process)) {
    const DWORD code = GetLastError();
    // 740 (ERROR_ELEVATION_REQUIRED) is the non-elevated GUI fallback path.
    SetError(error, "usbmmidd_installer_launch_failed:" + std::to_string(code));
    return false;
  }
  CloseHandle(process.hThread);
  const DWORD wait = WaitForSingleObject(process.hProcess, timeout_ms);
  DWORD exit_code = 0;
  if (wait != WAIT_OBJECT_0) {
    TerminateProcess(process.hProcess, 1);
    CloseHandle(process.hProcess);
    SetError(error, wait == WAIT_TIMEOUT ? "usbmmidd_installer_timeout"
                                         : "usbmmidd_installer_wait_failed");
    return false;
  }
  GetExitCodeProcess(process.hProcess, &exit_code);
  CloseHandle(process.hProcess);
  if (exit_code != 0) {
    SetError(error, "usbmmidd_installer_exit:" + std::to_string(exit_code));
    return false;
  }
  return true;
}

// Waits until |predicate| holds or the deadline passes.
template <typename Predicate>
bool WaitUntil(DWORD timeout_ms, Predicate predicate) {
  const ULONGLONG deadline = GetTickCount64() + timeout_ms;
  while (true) {
    if (predicate()) return true;
    const ULONGLONG now = GetTickCount64();
    if (now >= deadline) return false;
    Sleep(static_cast<DWORD>(
        (std::min)(static_cast<ULONGLONG>(kInstallerPollIntervalMs),
                   deadline - now)));
  }
}

// The uninstaller removes the driver only when CrossDesk installed it, so a
// driver the user set up for other software is left alone. The helper runs as
// SYSTEM and the in-process path is elevated, so HKLM is writable here; a
// failure only costs a stale device node after uninstall.
void MarkUsbmmiddDriverInstalledByCrossDesk() {
  HKEY key = nullptr;
  const LONG open = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kUsbmmiddInstallMarkerKey,
                                    0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                                    nullptr);
  if (open != ERROR_SUCCESS) {
    LOG_WARN("usbmmidd: failed to record the driver install marker, error={}",
             open);
    return;
  }
  const DWORD value = 1;
  const LONG set = RegSetValueExW(key, kUsbmmiddInstallMarkerValue, 0, REG_DWORD,
                                  reinterpret_cast<const BYTE*>(&value),
                                  sizeof(value));
  RegCloseKey(key);
  if (set != ERROR_SUCCESS) {
    LOG_WARN("usbmmidd: failed to record the driver install marker, error={}",
             set);
  }
}

bool DeviceHasUsbmmiddHardwareId(HDEVINFO device_info,
                                 SP_DEVINFO_DATA* device_data) {
  DWORD required = 0;
  SetupDiGetDeviceRegistryPropertyW(device_info, device_data, SPDRP_HARDWAREID,
                                    nullptr, nullptr, 0, &required);
  if (required == 0) return false;
  std::vector<wchar_t> buffer(required / sizeof(wchar_t) + 2, L'\0');
  if (!SetupDiGetDeviceRegistryPropertyW(
          device_info, device_data, SPDRP_HARDWAREID, nullptr,
          reinterpret_cast<BYTE*>(buffer.data()),
          static_cast<DWORD>(buffer.size() * sizeof(wchar_t)), nullptr)) {
    return false;
  }
  // REG_MULTI_SZ: hardware ids separated by NUL, terminated by a double NUL.
  for (const wchar_t* id = buffer.data(); *id != L'\0'; id += wcslen(id) + 1) {
    if (ContainsCaseInsensitive(id, kUsbmmiddHardwareId)) return true;
  }
  return false;
}

std::vector<super_screen_policy::Mode> EnumerateTimedModes(const std::wstring& device) {
  std::vector<super_screen_policy::Mode> modes;
  for (DWORD index = 0;; ++index) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsExW(device.c_str(), index, &mode, 0)) break;
    if (mode.dmBitsPerPel != 32 || mode.dmPelsWidth < 2 ||
        mode.dmPelsWidth > 16384 || mode.dmPelsHeight < 2 ||
        mode.dmPelsHeight > 16384 || mode.dmDisplayFrequency < 1 ||
        mode.dmDisplayFrequency > 1000) continue;
    const super_screen_policy::Mode candidate{static_cast<int>(mode.dmPelsWidth),
        static_cast<int>(mode.dmPelsHeight),
        static_cast<int>(mode.dmDisplayFrequency)};
    modes.push_back(candidate);
  }
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  if (EnumDisplaySettingsExW(device.c_str(), ENUM_CURRENT_SETTINGS, &current, 0) &&
      current.dmBitsPerPel == 32 && current.dmPelsWidth >= 2 &&
      current.dmPelsWidth <= 16384 && current.dmPelsHeight >= 2 &&
      current.dmPelsHeight <= 16384 && current.dmDisplayFrequency > 0 &&
      current.dmDisplayFrequency <= 1000) {
    const super_screen_policy::Mode candidate{static_cast<int>(current.dmPelsWidth),
        static_cast<int>(current.dmPelsHeight),
        static_cast<int>(current.dmDisplayFrequency)};
    modes.push_back(candidate);
  }
  return modes;
}

std::string EncodeBytes(const BYTE* bytes, size_t size) {
  constexpr char hex[] = "0123456789abcdef";
  std::string result(size * 2, '0');
  for (size_t i = 0; i < size; ++i) {
    result[2 * i] = hex[bytes[i] >> 4];
    result[2 * i + 1] = hex[bytes[i] & 15];
  }
  return result;
}

bool DecodeBytes(const std::string& text, std::vector<BYTE>* bytes) {
  if (text.size() % 2 || text.size() > 1024 * 1024) return false;
  auto digit = [](char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  bytes->resize(text.size() / 2);
  for (size_t i = 0; i < bytes->size(); ++i) {
    const int hi = digit(text[2 * i]), lo = digit(text[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    (*bytes)[i] = static_cast<BYTE>((hi << 4) | lo);
  }
  return true;
}

bool ValidDisplayMode(VirtualDisplayMode mode) {
  return mode.width > 0 && mode.height > 0 && mode.width <= 16384 &&
         mode.height <= 16384;
}

// One atomic registry value keeps the mode and its observation time together.
// HKCU works for a normal GUI; HKLM makes the same record available before
// login to the SYSTEM host. Pick the newest, not an arbitrarily preferred hive.
struct RememberedDisplayMode {
  VirtualDisplayMode mode;
  ULONGLONG observed_at = 0;
};
constexpr wchar_t kRememberedModeValue[] = L"LastAttachedDisplayModeV2";
std::mutex remembered_mode_mutex;
RememberedDisplayMode last_observed_mode;

RememberedDisplayMode ReadRememberedMode(HKEY root) {
  RememberedDisplayMode saved;
  DWORD size = sizeof(saved);
  if (RegGetValueW(root, kUsbmmiddInstallMarkerKey, kRememberedModeValue,
                   RRF_RT_REG_BINARY | RRF_SUBKEY_WOW6464KEY, nullptr, &saved,
                   &size) == ERROR_SUCCESS && size == sizeof(saved) &&
      ValidDisplayMode(saved.mode)) return saved;
  // Migrate the packed value written by earlier versions.
  DWORD packed = 0;
  size = sizeof(packed);
  if (RegGetValueW(root, kUsbmmiddInstallMarkerKey, L"LastAttachedDisplayMode",
                   RRF_RT_REG_DWORD | RRF_SUBKEY_WOW6464KEY, nullptr, &packed,
                   &size) == ERROR_SUCCESS) {
    VirtualDisplayMode mode{static_cast<int>(packed >> 16),
                            static_cast<int>(packed & 0xffff)};
    if (ValidDisplayMode(mode)) return {mode, 0};
  }
  return {};
}

void SaveRememberedMode(HKEY root, const RememberedDisplayMode& record) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(root, kUsbmmiddInstallMarkerKey, 0, nullptr, 0,
                      KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key,
                      nullptr) != ERROR_SUCCESS) return;
  RegSetValueExW(key, kRememberedModeValue, 0, REG_BINARY,
                 reinterpret_cast<const BYTE*>(&record), sizeof(record));
  RegCloseKey(key);
}

struct PhysicalDisplayTarget {
  std::wstring device;
  std::wstring monitor_path;
  DISPLAYCONFIG_PATH_TARGET_INFO target;
  bool cloned = false;
};

std::vector<PhysicalDisplayTarget> ActivePhysicalDisplays(bool* queried) {
  *queried = false;
  for (int attempt = 0; attempt < 4; ++attempt) {
    UINT32 path_count = 0, mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count,
                                    &mode_count) != ERROR_SUCCESS) break;
    // Once CCD is accessible, a racing/failed topology query is inconclusive.
    // Do not fall back to stale EnumDisplayDevices children in that window.
    *queried = true;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths((std::max)(path_count, 1u));
    std::vector<DISPLAYCONFIG_MODE_INFO> modes((std::max)(mode_count, 1u));
    const LONG result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count,
        paths.data(), &mode_count, modes.data(), nullptr);
    if (result == ERROR_INSUFFICIENT_BUFFER) continue;
    if (result != ERROR_SUCCESS) break;
    std::vector<PhysicalDisplayTarget> displays;
    for (UINT32 i = 0; i < path_count; ++i) {
      const auto& path = paths[i];
      if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE) ||
          !path.targetInfo.targetAvailable ||
          path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED ||
          path.targetInfo.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_VIRTUAL)
        continue;
      DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
      target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target),
                       path.targetInfo.adapterId, path.targetInfo.id};
      if (DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS ||
          !HasDisplayTargetIdentity(target)) continue;
      DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
      source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                       path.sourceInfo.adapterId, path.sourceInfo.id};
      if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
      const bool cloned = std::count_if(paths.begin(), paths.begin() + path_count,
          [&](const DISPLAYCONFIG_PATH_INFO& other) {
            return (other.flags & DISPLAYCONFIG_PATH_ACTIVE) &&
                other.sourceInfo.id == path.sourceInfo.id &&
                other.sourceInfo.adapterId.LowPart == path.sourceInfo.adapterId.LowPart &&
                other.sourceInfo.adapterId.HighPart == path.sourceInfo.adapterId.HighPart;
          }) > 1;
      displays.push_back({source.viewGdiDeviceName, target.monitorDevicePath,
                          path.targetInfo, cloned});
    }
    return displays;
  }
  return {};
}

}  // namespace

std::vector<std::pair<std::wstring, bool>> QueryWindowsDisplayKinds() {
  std::vector<std::pair<std::wstring, bool>> result;
  if (GetSystemMetrics(SM_REMOTESESSION)) return result;
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW adapter{};
    adapter.cb = sizeof(adapter);
    if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) break;
    if ((adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
        KnownVirtualDisplayDriver(adapter)) result.emplace_back(adapter.DeviceName, true);
  }
  bool queried = false;
  for (const auto& source : ActivePhysicalDisplays(&queried)) {
    if (source.cloned || std::any_of(result.begin(), result.end(), [&](const auto& item) {
          return item.second && _wcsicmp(item.first.c_str(), source.device.c_str()) == 0;
        })) continue;
    switch (source.target.outputTechnology) {
      case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL:
      case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_LVDS:
      case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HD15:
      case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DVI:
      case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI:
      case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EXTERNAL:
      case DISPLAYCONFIG_OUTPUT_TECHNOLOGY_DISPLAYPORT_EMBEDDED:
        result.emplace_back(source.device, false);
        break;
      default:
        break;
    }
  }
  return result;
}

VirtualDisplayMode QueryAttachedPhysicalDisplayMode(std::wstring* device_name) {
  if (device_name) device_name->clear();
  VirtualDisplayMode attached;
  // RDP creates a display mode for that client, not the console's next boot.
  if (!GetSystemMetrics(SM_REMOTESESSION)) {
    bool queried = false;
    const auto sources = ActivePhysicalDisplays(&queried);
    for (DWORD index = 0;; ++index) {
      DISPLAY_DEVICEW adapter{};
      adapter.cb = sizeof(adapter);
      if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) break;
      if (!(adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
          (adapter.StateFlags & (DISPLAY_DEVICE_MIRRORING_DRIVER |
                                 DISPLAY_DEVICE_REMOTE)) ||
          KnownVirtualDisplayDriver(adapter)) continue;
      // A converter can retain an active EnumDisplayDevices monitor after its
      // real target disappears. Require the corresponding available CCD path
      // when CCD is accessible; an IDD path must not validate a phantom GPU.
      if (queried && std::none_of(sources.begin(), sources.end(),
          [&](const PhysicalDisplayTarget& source) {
            return _wcsicmp(source.device.c_str(), adapter.DeviceName) == 0;
          })) continue;
      bool present = false;
      for (DWORD child = 0; !present; ++child) {
        DISPLAY_DEVICEW monitor{};
        monitor.cb = sizeof(monitor);
        if (!EnumDisplayDevicesW(adapter.DeviceName, child, &monitor, 0)) break;
        present = (monitor.StateFlags & DISPLAY_DEVICE_ACTIVE) != 0 &&
                  monitor.DeviceID[0] != L'\0' &&
                  !ContainsCaseInsensitive(monitor.DeviceID, L"Default_Monitor");
      }
      DEVMODEW mode{};
      mode.dmSize = sizeof(mode);
      if (!present || !EnumDisplaySettingsExW(adapter.DeviceName, ENUM_CURRENT_SETTINGS, &mode, 0))
        continue;
      const VirtualDisplayMode current{static_cast<int>(mode.dmPelsWidth),
                                       static_cast<int>(mode.dmPelsHeight)};
      if (!ValidDisplayMode(current)) continue;
      if (!ValidDisplayMode(attached) ||
          (adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE)) {
        attached = current;
        if (device_name) *device_name = adapter.DeviceName;
      }
      if (adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) break;
    }
  }
  return attached;
}

bool RestoreAttachedPhysicalDisplayModes(std::string* error) {
  if (GetSystemMetrics(SM_REMOTESESSION) || CountUsbmmiddMonitors() != 0) {
    SetError(error, "physical_display_topology_not_ready");
    return false;
  }
  bool queried = false;
  const auto displays = ActivePhysicalDisplays(&queried);
  if (displays.empty()) {
    SetError(error, "physical_display_not_ready");
    return false;
  }
  bool restored = true;
  for (const auto& display : displays) {
    if (IsAnyVirtualDisplayDevice(display.device)) continue;
    // One source mode affects every cloned target. Do not force a native 4K
    // mode onto another real/third-party screen sharing a 1080p clone source.
    if (display.cloned) {
      LOG_INFO("Physical display '{}': keeping the shared clone mode", Narrow(display.device));
      continue;
    }
    DISPLAYCONFIG_TARGET_PREFERRED_MODE preferred{};
    preferred.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_PREFERRED_MODE,
        sizeof(preferred), display.target.adapterId, display.target.id};
    const LONG preferred_error = DisplayConfigGetDeviceInfo(&preferred.header);
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (preferred_error != ERROR_SUCCESS ||
        !ValidDisplayMode({static_cast<int>(preferred.width), static_cast<int>(preferred.height)}) ||
        !EnumDisplaySettingsExW(display.device.c_str(), ENUM_CURRENT_SETTINGS, &mode, 0)) {
      SetError(error, "physical_display_preferred_mode_unavailable:" + std::to_string(preferred_error));
      restored = false;
      continue;
    }
    DWORD width = preferred.width, height = preferred.height;
    if (mode.dmDisplayOrientation == DMDO_90 || mode.dmDisplayOrientation == DMDO_270)
      std::swap(width, height);
    if (mode.dmPelsWidth == width && mode.dmPelsHeight == height) continue;
    const DWORD old_width = mode.dmPelsWidth, old_height = mode.dmPelsHeight;
    mode.dmPelsWidth = width;
    mode.dmPelsHeight = height;
    // Do not reuse the phantom's timing, change the primary screen/position,
    // or write this temporary recovery into the user's persistent settings.
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYORIENTATION;
    LONG result = ChangeDisplaySettingsExW(display.device.c_str(), &mode, nullptr, CDS_TEST, nullptr);
    if (result == DISP_CHANGE_SUCCESSFUL) {
      // Display numbers may be recycled during hotplug. Validate the target
      // identity again after CDS_TEST before changing this source's mode.
      const auto current = ActivePhysicalDisplays(&queried);
      const bool same_target = std::any_of(current.begin(), current.end(),
          [&](const PhysicalDisplayTarget& target) {
            return !target.cloned && target.device == display.device &&
                target.monitor_path == display.monitor_path &&
                target.target.id == display.target.id &&
                target.target.adapterId.LowPart == display.target.adapterId.LowPart &&
                target.target.adapterId.HighPart == display.target.adapterId.HighPart;
          });
      if (!same_target || CountUsbmmiddMonitors() != 0) {
        SetError(error, "physical_display_changed_during_restore");
        restored = false;
        continue;
      }
      result = ChangeDisplaySettingsExW(display.device.c_str(), &mode, nullptr, 0, nullptr);
    }
    if (result != DISP_CHANGE_SUCCESSFUL) {
      SetError(error, "physical_display_mode_change_failed:" + std::to_string(result));
      restored = false;
      continue;
    }
    DEVMODEW applied{};
    applied.dmSize = sizeof(applied);
    if (!EnumDisplaySettingsExW(display.device.c_str(), ENUM_CURRENT_SETTINGS, &applied, 0) ||
        applied.dmPelsWidth != width || applied.dmPelsHeight != height) {
      SetError(error, "physical_display_mode_not_applied");
      restored = false;
      continue;
    }
    LOG_INFO("Physical display '{}' restored from {}x{} to preferred {}x{}",
             Narrow(display.device), old_width, old_height, width, height);
  }
  return restored;
}

VirtualDisplayMode ResolveVirtualDisplayMode(bool remember_attached) {
  std::lock_guard lock(remembered_mode_mutex);
  RememberedDisplayMode saved = last_observed_mode;
  for (HKEY root : {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER}) {
    const auto record = ReadRememberedMode(root);
    if (ValidDisplayMode(record.mode) &&
        (!ValidDisplayMode(saved.mode) || record.observed_at > saved.observed_at))
      saved = record;
  }
  // A reattached physical screen may temporarily clone the fallback monitor.
  // Do not let that temporary desktop mode replace the original observation.
  const auto attached = remember_attached && CountUsbmmiddMonitors() == 0
                            ? QueryAttachedPhysicalDisplayMode()
                            : VirtualDisplayMode{};
  if (ValidDisplayMode(attached)) {
    if (attached != saved.mode) {
      FILETIME now{};
      GetSystemTimeAsFileTime(&now);
      saved = {attached, (static_cast<ULONGLONG>(now.dwHighDateTime) << 32) |
                             now.dwLowDateTime};
      LOG_INFO("Remembered attached display mode: {}x{}", attached.width,
               attached.height);
    }
    // Also propagate a record first observed by another process/hive. Avoid
    // repeated writes on the display probe's steady-state path.
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
      const auto record = ReadRememberedMode(root);
      if (record.mode != saved.mode || record.observed_at != saved.observed_at)
        SaveRememberedMode(root, saved);
    }
  }
  last_observed_mode = saved;  // Still usable when neither hive is writable.
  return ValidDisplayMode(saved.mode) ? saved.mode : kDefaultVirtualDisplayMode;
}

UsbmmiddPackage LocateUsbmmiddPackage() {
  UsbmmiddPackage package;
  const std::filesystem::path base = CurrentExecutableDirectory();
  if (base.empty()) return package;
  std::error_code ignored;
  for (const wchar_t* relative : kUsbmmiddPackageDirectories) {
    const std::filesystem::path directory = base / relative;
    const std::filesystem::path installer = directory / kUsbmmiddInstallerName;
    if (!std::filesystem::is_regular_file(installer, ignored)) continue;
    package.directory = directory;
    package.installer = installer;
    const std::filesystem::path inf = directory / kUsbmmiddInfName;
    if (std::filesystem::is_regular_file(inf, ignored)) package.inf = inf;
    break;
  }
  return package;
}

const char* KnownVirtualDisplayDriver(const DISPLAY_DEVICEW& adapter) {
  if (adapter.StateFlags & (DISPLAY_DEVICE_MIRRORING_DRIVER | DISPLAY_DEVICE_REMOTE))
    return nullptr;
  const std::wstring name = adapter.DeviceString;
  const std::wstring id = adapter.DeviceID;
  if (IsUsbmmiddAdapter(name, id)) return "usbmmidd";
  if (ContainsCaseInsensitive(name, L"SudoMaker Virtual Display") ||
      ContainsCaseInsensitive(name, L"SudoVDA") ||
      ContainsCaseInsensitive(id, L"SudoVDA")) return "sudovda";
  if (ContainsCaseInsensitive(name, L"Parsec Virtual Display") ||
      ContainsCaseInsensitive(name, L"Parsec VDD") ||
      ContainsCaseInsensitive(id, L"ParsecVDA")) return "parsec";
  if (ContainsCaseInsensitive(name, L"MttVDD") ||
      ContainsCaseInsensitive(id, L"MttVDD") ||
      _wcsicmp(adapter.DeviceString, L"Virtual Display Driver") == 0 ||
      ContainsCaseInsensitive(name, L"Virtual Display Driver by MTT"))
    return "mttvdd";
  return nullptr;
}

bool HasConnectedDisplayMonitor(const wchar_t* device) {
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW monitor{};
    monitor.cb = sizeof(monitor);
    if (!EnumDisplayDevicesW(device, index, &monitor, 0)) return false;
    if (monitor.StateFlags & (DISPLAY_DEVICE_ATTACHED | DISPLAY_DEVICE_ACTIVE))
      return true;
  }
}

int CountUsbmmiddMonitors() {
  int count = 0;
  for (const auto& adapter : EnumerateUsbmmiddAdapters()) {
    if (adapter.attached_to_desktop) ++count;
  }
  return count;
}

std::wstring FindUsbmmiddDisplayDeviceName() {
  for (const auto& adapter : EnumerateUsbmmiddAdapters()) {
    if (adapter.attached_to_desktop) return adapter.device_name;
  }
  return {};
}

bool IsUsbmmiddDisplayDevice(const std::wstring& device_name) {
  for (const auto& adapter : EnumerateUsbmmiddAdapters()) {
    if (adapter.attached_to_desktop &&
        _wcsicmp(adapter.device_name.c_str(), device_name.c_str()) == 0)
      return true;
  }
  return false;
}

bool IsAnyVirtualDisplayDevice(const std::wstring& device_name) {
  if (device_name.empty()) return false;
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW adapter{};
    adapter.cb = sizeof(adapter);
    if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) break;
    if (!(adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
        _wcsicmp(adapter.DeviceName, device_name.c_str()) != 0)
      continue;
    return KnownVirtualDisplayDriver(adapter) != nullptr;
  }
  return false;
}

std::vector<super_screen_policy::Mode> EnumerateVirtualDisplayModes(
    const std::wstring& device_name) {
  return EnumerateTimedModes(device_name);
}

bool ResolveVirtualDisplaySource(
    const std::function<bool(const DISPLAYCONFIG_PATH_TARGET_INFO&)>& matches,
    super_screen_policy::Mode requested, std::wstring* device_name) {
  UINT32 path_count = 0, mode_count = 0;
  if (GetDisplayConfigBufferSizes(QDC_ALL_PATHS, &path_count, &mode_count) != ERROR_SUCCESS)
    return false;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
  std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
  if (QueryDisplayConfig(QDC_ALL_PATHS, &path_count, paths.data(), &mode_count,
                         modes.data(), nullptr) != ERROR_SUCCESS) return false;
  paths.resize(path_count);
  // Active paths are returned first. Do not pick an alternate path to an
  // already active target or a source occupied by the old virtual monitor.
  for (const auto& path : paths) {
    if (!path.targetInfo.targetAvailable || !matches(path.targetInfo)) continue;
    const bool active = (path.flags & DISPLAYCONFIG_PATH_ACTIVE) != 0;
    const auto& candidate = path.sourceInfo;
    if (!active && std::any_of(paths.begin(), paths.end(), [&](const auto& other) {
          const auto& source = other.sourceInfo;
          return (other.flags & DISPLAYCONFIG_PATH_ACTIVE) && source.id == candidate.id &&
                 source.adapterId.LowPart == candidate.adapterId.LowPart &&
                 source.adapterId.HighPart == candidate.adapterId.HighPart;
        })) continue;
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
    source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                     candidate.adapterId, candidate.id};
    if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS &&
        source.viewGdiDeviceName[0] && super_screen_policy::SupportsMode(
            EnumerateTimedModes(source.viewGdiDeviceName), requested)) {
      *device_name = source.viewGdiDeviceName;
      return true;
    }
    if (active) return false;
  }
  return false;
}

bool IsUsbmmiddDriverInstalled() {
  const HDEVINFO device_info = SetupDiGetClassDevsW(
      &GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DIGCF_PRESENT);
  if (device_info == INVALID_HANDLE_VALUE) {
    // Fall back to the adapter list; it misses an installed-but-idle driver.
    return !EnumerateUsbmmiddAdapters().empty();
  }
  bool installed = false;
  SP_DEVINFO_DATA device_data{};
  device_data.cbSize = sizeof(device_data);
  for (DWORD index = 0;
       !installed && SetupDiEnumDeviceInfo(device_info, index, &device_data);
       ++index) {
    installed = DeviceHasUsbmmiddHardwareId(device_info, &device_data);
  }
  SetupDiDestroyDeviceInfoList(device_info);
  return installed || !EnumerateUsbmmiddAdapters().empty();
}

UsbmmiddStatus QueryUsbmmiddStatus() {
  UsbmmiddStatus status;
  const UsbmmiddPackage package = LocateUsbmmiddPackage();
  status.package_available = package.Available();
  status.package_directory = Narrow(package.directory.wstring());
  status.driver_installed = IsUsbmmiddDriverInstalled();
  status.plugged_monitors = CountUsbmmiddMonitors();
  return status;
}

bool InstallUsbmmiddDriver(const UsbmmiddPackage& package, std::string* error) {
  if (IsUsbmmiddDriverInstalled()) return true;
  if (package.inf.empty()) {
    SetError(error, "usbmmidd_inf_missing");
    return false;
  }
  LOG_INFO("usbmmidd: installing driver from '{}'",
           Narrow(package.directory.wstring()));
  const std::wstring arguments = L"install \"" + package.inf.wstring() +
                                 L"\" " + kUsbmmiddHardwareId;
  if (!RunUsbmmiddInstaller(package, arguments, kDriverInstallTimeoutMs,
                            error)) {
    return false;
  }
  if (!WaitUntil(5000, IsUsbmmiddDriverInstalled)) {
    SetError(error, "usbmmidd_driver_not_present_after_install");
    return false;
  }
  MarkUsbmmiddDriverInstalledByCrossDesk();
  return true;
}

bool PlugUsbmmiddMonitor(const UsbmmiddPackage& package, DWORD timeout_ms,
                         std::string* error) {
  const int before = CountUsbmmiddMonitors();
  if (before >= kUsbmmiddMaxMonitors) {
    SetError(error, "usbmmidd_monitor_limit");
    return false;
  }
  if (!RunUsbmmiddInstaller(package, L"enableidd 1",
                            kInstallerCommandTimeoutMs, error)) {
    return false;
  }
  if (!WaitForDisplayReadiness(
          timeout_ms, [before] { return CountUsbmmiddMonitors() > before; },
          [] { return false; }, [] { return GetTickCount64(); },
          [](uint32_t delay_ms) { Sleep(delay_ms); })) {
    SetError(error, "usbmmidd_monitor_not_attached");
    return false;
  }
  return true;
}

bool UnplugUsbmmiddMonitor(const UsbmmiddPackage& package, DWORD timeout_ms,
                           std::string* error) {
  const int before = CountPluggedUsbmmiddMonitors();
  if (before == 0) return true;
  if (!RunUsbmmiddInstaller(package, L"enableidd 0",
                            kInstallerCommandTimeoutMs, error)) {
    return false;
  }
  if (!WaitUntil(timeout_ms,
                 [before] { return CountPluggedUsbmmiddMonitors() < before; })) {
    SetError(error, "usbmmidd_monitor_still_attached");
    return false;
  }
  return true;
}

bool ApplyVirtualDisplayMode(const std::wstring& device,
                             super_screen_policy::Mode requested,
                             super_screen_policy::Mode* applied,
                             std::string* error,
                             bool require_exact) {
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  const bool have_current = EnumDisplaySettingsExW(
      device.c_str(), ENUM_CURRENT_SETTINGS, &current, 0) != FALSE;
  if (requested.refresh_hz <= 0)
    requested.refresh_hz = have_current && current.dmDisplayFrequency > 0
        ? static_cast<int>(current.dmDisplayFrequency) : 60;
  super_screen_policy::Mode chosen;
  const auto matches = [&](super_screen_policy::Mode mode) {
    return have_current && current.dmBitsPerPel == 32 &&
           current.dmPelsWidth == static_cast<DWORD>(mode.width) &&
           current.dmPelsHeight == static_cast<DWORD>(mode.height) &&
           current.dmDisplayFrequency == static_cast<DWORD>(mode.refresh_hz);
  };
  if (matches(requested)) {
    if (applied) *applied = requested;
    return true;
  }
  if (!super_screen_policy::ChooseMode(EnumerateTimedModes(device), requested, &chosen)) {
    SetError(error, "virtual_display_no_modes");
    return false;
  }
  if (require_exact && !(chosen == requested)) {
    SetError(error, "virtual_display_requested_timing_unavailable");
    return false;
  }
  if (matches(chosen)) {
    if (applied) *applied = chosen;
    return true;
  }
  DEVMODEW mode{};
  mode.dmSize = sizeof(mode);
  mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL |
                  DM_DISPLAYFREQUENCY;
  mode.dmPelsWidth = static_cast<DWORD>(chosen.width);
  mode.dmPelsHeight = static_cast<DWORD>(chosen.height);
  mode.dmBitsPerPel = 32;
  mode.dmDisplayFrequency = static_cast<DWORD>(chosen.refresh_hz);
  LONG result = ChangeDisplaySettingsExW(device.c_str(), &mode, nullptr,
                                          CDS_TEST, nullptr);
  if (result == DISP_CHANGE_SUCCESSFUL)
    result = ChangeDisplaySettingsExW(device.c_str(), &mode, nullptr, 0, nullptr);
  if (result != DISP_CHANGE_SUCCESSFUL) {
    SetError(error, "virtual_display_mode_change_failed:" + std::to_string(result));
    return false;
  }
  DEVMODEW actual{};
  actual.dmSize = sizeof(actual);
  if (!EnumDisplaySettingsExW(device.c_str(), ENUM_CURRENT_SETTINGS, &actual, 0) ||
      actual.dmPelsWidth != static_cast<DWORD>(chosen.width) ||
      actual.dmPelsHeight != static_cast<DWORD>(chosen.height) ||
      actual.dmDisplayFrequency != static_cast<DWORD>(chosen.refresh_hz)) {
    SetError(error, "virtual_display_mode_not_applied");
    return false;
  }
  if (applied) *applied = chosen;
  LOG_INFO("Virtual display '{}' set to {}x{}@{} (requested {}x{}@{})",
           Narrow(device), chosen.width, chosen.height, chosen.refresh_hz,
           requested.width, requested.height, requested.refresh_hz);
  return true;
}

bool ApplyUsbmmiddDisplayMode(VirtualDisplayMode requested,
                              std::string* error) {
  const auto device = FindUsbmmiddDisplayDeviceName();
  if (device.empty()) {
    SetError(error, "usbmmidd_monitor_not_attached");
    return false;
  }
  return ApplyVirtualDisplayMode(device,
      {requested.width, requested.height, requested.refresh_hz}, nullptr, error);
}

std::string BackupUsbmmiddModeRegistry() {
  using Json = nlohmann::json;
  Json backup = {{"version", 1}, {"key_existed", false},
                 {"entries", Json::array()}};
  HKEY key = nullptr;
  const LONG opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE,
      kUsbmmiddMonitorRegistryPath, 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key);
  if (opened == ERROR_FILE_NOT_FOUND) return backup.dump();
  if (opened != ERROR_SUCCESS) return {};
  backup["key_existed"] = true;
  DWORD index = 0;
  for (;;) {
    wchar_t name[256] = {};
    DWORD name_size = static_cast<DWORD>(std::size(name));
    DWORD type = 0, data_size = 0;
    LONG rc = RegEnumValueW(key, index, name, &name_size, nullptr, &type,
                            nullptr, &data_size);
    if (rc == ERROR_NO_MORE_ITEMS) break;
    if (rc != ERROR_SUCCESS || data_size > 1024 * 1024) {
      RegCloseKey(key);
      return {};
    }
    // These are the only values ConfigureUsbmmiddCustomResolution touches.
    if (name_size > 1 || (name_size == 1 && (name[0] < L'0' || name[0] > L'9'))) {
      ++index;
      continue;
    }
    std::vector<BYTE> data(data_size);
    name_size = static_cast<DWORD>(std::size(name));
    rc = RegEnumValueW(key, index, name, &name_size, nullptr, &type,
                       data.data(), &data_size);
    if (rc != ERROR_SUCCESS) {
      RegCloseKey(key);
      return {};
    }
    std::string ascii_name;
    for (DWORD i = 0; i < name_size; ++i) {
      if (name[i] > 0x7f) {
        RegCloseKey(key);
        return {};
      }
      ascii_name.push_back(static_cast<char>(name[i]));
    }
    backup["entries"].push_back({{"name", ascii_name}, {"type", type},
                                  {"data", EncodeBytes(data.data(), data.size())}});
    ++index;
  }
  RegCloseKey(key);
  return backup.dump();
}

bool ConfigureUsbmmiddCustomResolution(VirtualDisplayMode requested,
                                       std::string* error) {
  if (!ValidDisplayMode(requested)) {
    SetError(error, "usbmmidd_invalid_custom_resolution");
    return false;
  }
  HKEY key = nullptr;
  const LONG open = RegCreateKeyExW(HKEY_LOCAL_MACHINE,
      kUsbmmiddMonitorRegistryPath, 0, nullptr, 0,
      KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr);
  if (open != ERROR_SUCCESS) {
    SetError(error, open == ERROR_ACCESS_DENIED ?
        "super_screen_elevation_required" :
        "usbmmidd_custom_resolution_registry_failed:" + std::to_string(open));
    return false;
  }
  const std::wstring requested_value = std::to_wstring(requested.width) + L"," +
                                       std::to_wstring(requested.height);
  int free_slot = -1;
  bool already_listed = false;
  for (int index = 0; index < 10; ++index) {
    const std::wstring name = std::to_wstring(index);
    wchar_t value[64] = {};
    DWORD type = 0, bytes = sizeof(value);
    const LONG result = RegQueryValueExW(key, name.c_str(), nullptr, &type,
        reinterpret_cast<BYTE*>(value), &bytes);
    if (result == ERROR_FILE_NOT_FOUND) {
      if (free_slot < 0) free_slot = index;
      continue;
    }
    if (result == ERROR_SUCCESS && type == REG_SZ && value == requested_value)
      already_listed = true;
  }
  if (!already_listed) {
    const int slot = free_slot >= 0 ? free_slot : 9;
    const std::wstring name = std::to_wstring(slot);
    if (RegSetValueExW(key, name.c_str(), 0, REG_SZ,
        reinterpret_cast<const BYTE*>(requested_value.c_str()),
        static_cast<DWORD>((requested_value.size() + 1) * sizeof(wchar_t))) !=
        ERROR_SUCCESS) {
      RegCloseKey(key);
      SetError(error, "usbmmidd_custom_resolution_write_failed");
      return false;
    }
  }
  const LONG result = RegSetValueExW(key, nullptr, 0, REG_SZ,
      reinterpret_cast<const BYTE*>(requested_value.c_str()),
      static_cast<DWORD>((requested_value.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
  if (result != ERROR_SUCCESS) {
    SetError(error, "usbmmidd_custom_resolution_default_failed:" +
                         std::to_string(result));
    return false;
  }
  return true;
}

bool RestoreUsbmmiddModeRegistry(const std::string& backup,
                                  std::string* error) {
  using Json = nlohmann::json;
  const Json saved = Json::parse(backup, nullptr, false);
  if (saved.is_discarded() || !saved.is_object() ||
      saved.value("version", 0) != 1 || !saved.contains("entries") ||
      !saved["entries"].is_array() || saved["entries"].size() > 16) {
    SetError(error, "super_screen_driver_settings_backup_invalid");
    return false;
  }
  const bool key_existed = saved.value("key_existed", false);
  HKEY key = nullptr;
  if (!key_existed) {
    const LONG result = RegDeleteKeyExW(HKEY_LOCAL_MACHINE,
        kUsbmmiddMonitorRegistryPath, KEY_WOW64_64KEY, 0);
    if (result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND) return true;
    SetError(error, "usbmmidd_custom_resolution_restore_failed:" +
                        std::to_string(result));
    return false;
  }
  const LONG open = RegCreateKeyExW(HKEY_LOCAL_MACHINE,
      kUsbmmiddMonitorRegistryPath, 0, nullptr, 0,
      KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &key, nullptr);
  if (open != ERROR_SUCCESS) {
    SetError(error, "usbmmidd_custom_resolution_restore_failed:" +
                         std::to_string(open));
    return false;
  }
  for (int index = 0; index < 10; ++index) {
    const std::wstring name = std::to_wstring(index);
    RegDeleteValueW(key, name.c_str());
  }
  RegDeleteValueW(key, nullptr);
  for (const auto& entry : saved["entries"]) {
    if (!entry.is_object() || !entry.contains("name") ||
        !entry["name"].is_string() || !entry.contains("type") ||
        !entry["type"].is_number_unsigned() || !entry.contains("data") ||
        !entry["data"].is_string()) {
      RegCloseKey(key);
      SetError(error, "super_screen_driver_settings_backup_invalid");
      return false;
    }
    const std::string ascii_name = entry["name"].get<std::string>();
    if (ascii_name.size() > 255 || ascii_name.find_first_not_of("0123456789") !=
                                      std::string::npos) {
      if (!ascii_name.empty()) {
        RegCloseKey(key);
        SetError(error, "super_screen_driver_settings_backup_invalid");
        return false;
      }
    }
    const std::wstring name(ascii_name.begin(), ascii_name.end());
    const auto type = entry["type"].get<DWORD>();
    std::vector<BYTE> data;
    if (!DecodeBytes(entry["data"].get<std::string>(), &data)) {
      RegCloseKey(key);
      SetError(error, "super_screen_driver_settings_backup_invalid");
      return false;
    }
    const LONG rc = RegSetValueExW(key, ascii_name.empty() ? nullptr : name.c_str(),
        0, type, data.data(), static_cast<DWORD>(data.size()));
    if (rc != ERROR_SUCCESS) {
      RegCloseKey(key);
      SetError(error, "usbmmidd_custom_resolution_restore_failed:" +
                           std::to_string(rc));
      return false;
    }
  }
  RegCloseKey(key);
  return true;
}

bool ProvisionUsbmmiddDisplay(VirtualDisplayMode mode, int* plugged,
                              std::string* error) {
  if (plugged != nullptr) *plugged = 0;
  const UsbmmiddPackage package = LocateUsbmmiddPackage();
  if (!package.Available()) {
    SetError(error, "usbmmidd_package_missing");
    return false;
  }
  if (!InstallUsbmmiddDriver(package, error)) return false;
  std::string backup;
  bool ready = true;
  if (CountUsbmmiddMonitors() == 0) {
    // The elevated helper must also undo custom modes for a non-elevated
    // Super Screen owner. The driver reads them when the monitor is plugged.
    if (mode.refresh_hz > 0) {
      backup = BackupUsbmmiddModeRegistry();
      if (backup.empty()) {
        SetError(error, "super_screen_driver_settings_backup_failed");
        return false;
      }
    }
    ready = ConfigureUsbmmiddCustomResolution(mode, error) &&
            PlugUsbmmiddMonitor(package, 10 * 1000, error);
    if (ready && plugged) *plugged = 1;
  }
  const bool applied = ready && ApplyUsbmmiddDisplayMode(mode, error);
  if (!backup.empty() && BackupUsbmmiddModeRegistry() != backup &&
      !RestoreUsbmmiddModeRegistry(backup, error)) return false;
  return applied;
}

bool ReleaseUsbmmiddDisplays(int count, std::string* error) {
  if (count <= 0) return true;
  const int to_unplug = (std::min)(count, CountPluggedUsbmmiddMonitors());
  if (to_unplug <= 0) return true;
  const UsbmmiddPackage package = LocateUsbmmiddPackage();
  if (!package.Available()) {
    SetError(error, "usbmmidd_package_missing");
    return false;
  }
  for (int index = 0; index < to_unplug; ++index) {
    if (!UnplugUsbmmiddMonitor(package, 10 * 1000, error)) return false;
  }
  return true;
}

}  // namespace crossdesk

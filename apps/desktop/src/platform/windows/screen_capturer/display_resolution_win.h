/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_WIN_H_
#define _DISPLAY_RESOLUTION_WIN_H_

#include <Windows.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>


#include "display_info.h"
#include "windows_display_key.h"
#include "display_label.h"
#include "../virtual_display/usbmmidd_virtual_display.h"
#include <display_resolution.h>

namespace crossdesk {

// Injectable Win32 calls keep mode selection and failure handling testable
// without changing the developer's desktop.
struct WindowsResolutionApi {
  decltype(&EnumDisplaySettingsW) enumerate = &EnumDisplaySettingsW;
  decltype(&ChangeDisplaySettingsExW) change = &ChangeDisplaySettingsExW;
};

inline std::vector<DEVMODEW>
WindowsResolutionModes(const wchar_t *device, const DEVMODEW &current,
                       const WindowsResolutionApi &api = {}) {
  std::map<std::pair<int, int>, DEVMODEW> modes;
  for (DWORD index = 0; index < 16384; ++index) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!api.enumerate(device, index, &mode))
      break;
    if (mode.dmBitsPerPel != current.dmBitsPerPel ||
        (mode.dmDisplayFlags & DM_INTERLACED) || mode.dmPelsWidth > 32768 ||
        mode.dmPelsHeight > 32768 ||
        !ValidDisplayResolution(
            {int(mode.dmPelsWidth), int(mode.dmPelsHeight)}))
      continue;
    // Keep orientation, placement and scaling while choosing the nearest
    // supported refresh rate to the existing desktop mode.
    mode.dmPosition = current.dmPosition;
    mode.dmDisplayOrientation = current.dmDisplayOrientation;
    mode.dmDisplayFixedOutput = current.dmDisplayFixedOutput;
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL |
                    DM_DISPLAYFLAGS | DM_DISPLAYFREQUENCY |
                    (current.dmFields & (DM_POSITION | DM_DISPLAYORIENTATION |
                                         DM_DISPLAYFIXEDOUTPUT));
    const auto key =
        std::make_pair(int(mode.dmPelsWidth), int(mode.dmPelsHeight));
    const auto found = modes.find(key);
    if (found == modes.end() ||
        std::abs(double(mode.dmDisplayFrequency) - current.dmDisplayFrequency) <
            std::abs(double(found->second.dmDisplayFrequency) -
                     current.dmDisplayFrequency))
      modes[key] = mode;
  }
  std::vector<DEVMODEW> result;
  for (auto it = modes.rbegin(); it != modes.rend(); ++it) {
    result.push_back(it->second);
    if (result.size() == kMaxDisplayResolutionModes)
      break;
  }
  return result;
}

inline int NormalizeNominalRefreshHz(int raw_hz) {
  if (raw_hz <= 1) return 0;
  // Windows reports 59 for 59.94Hz, 119 for 119.88Hz, 143 for 143.85Hz, 159 for 159.84Hz.
  for (int nominal : {60, 75, 100, 120, 144, 160, 165, 180, 240, 360}) {
    if (raw_hz == nominal - 1) return nominal;
  }
  return raw_hz;
}

inline std::vector<int> WindowsRefreshRatesForResolution(
    const wchar_t *device, const DEVMODEW &current,
    const WindowsResolutionApi &api = {}) {
  std::vector<int> rates;
  for (DWORD index = 0; index < 16384; ++index) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!api.enumerate(device, index, &mode)) break;
    if (mode.dmBitsPerPel != current.dmBitsPerPel ||
        (mode.dmDisplayFlags & DM_INTERLACED) ||
        mode.dmPelsWidth != current.dmPelsWidth ||
        mode.dmPelsHeight != current.dmPelsHeight)
      continue;
    const int hz = NormalizeNominalRefreshHz(static_cast<int>(mode.dmDisplayFrequency));
    if (hz >= 24 && hz <= 1000 &&
        std::find(rates.begin(), rates.end(), hz) == rates.end()) {
      rates.push_back(hz);
    }
  }
  std::sort(rates.begin(), rates.end(), std::greater<int>());
  return rates;
}

inline bool ApplyWindowsRefreshRate(const wchar_t *device, int requested_hz,
                                    const WindowsResolutionApi &api = {}) {
  if (requested_hz < 24 || requested_hz > 1000) return false;
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  if (!api.enumerate(device, ENUM_CURRENT_SETTINGS, &current)) return false;
  if (NormalizeNominalRefreshHz(static_cast<int>(current.dmDisplayFrequency)) ==
      requested_hz) {
    return true;
  }
  std::optional<DEVMODEW> best;
  int best_diff = 10000;
  for (DWORD index = 0; index < 16384; ++index) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!api.enumerate(device, index, &mode)) break;
    if (mode.dmBitsPerPel != current.dmBitsPerPel ||
        (mode.dmDisplayFlags & DM_INTERLACED) ||
        mode.dmPelsWidth != current.dmPelsWidth ||
        mode.dmPelsHeight != current.dmPelsHeight)
      continue;
    const int norm = NormalizeNominalRefreshHz(static_cast<int>(mode.dmDisplayFrequency));
    if (norm != requested_hz) continue;
    const int diff = std::abs(static_cast<int>(mode.dmDisplayFrequency) - requested_hz);
    if (!best || diff < best_diff) {
      mode.dmPosition = current.dmPosition;
      mode.dmDisplayOrientation = current.dmDisplayOrientation;
      mode.dmDisplayFixedOutput = current.dmDisplayFixedOutput;
      mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL |
                      DM_DISPLAYFLAGS | DM_DISPLAYFREQUENCY |
                      (current.dmFields & (DM_POSITION | DM_DISPLAYORIENTATION |
                                           DM_DISPLAYFIXEDOUTPUT));
      best = mode;
      best_diff = diff;
    }
  }
  if (!best) return false;
  DEVMODEW target = *best;
  if (api.change(device, &target, nullptr, CDS_TEST, nullptr) != DISP_CHANGE_SUCCESSFUL ||
      api.change(device, &target, nullptr, 0, nullptr) != DISP_CHANGE_SUCCESSFUL) {
    return false;
  }
  DEVMODEW applied{};
  applied.dmSize = sizeof(applied);
  if (api.enumerate(device, ENUM_CURRENT_SETTINGS, &applied) &&
      NormalizeNominalRefreshHz(static_cast<int>(applied.dmDisplayFrequency)) == requested_hz) {
    return true;
  }
  api.change(device, &current, nullptr, 0, nullptr);
  return false;
}

inline bool ApplyWindowsResolutionMode(const wchar_t *device,
                                       DisplayResolution requested,
                                       const WindowsResolutionApi &api = {}) {
  if (!ValidDisplayResolution(requested))
    return false;
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  if (!api.enumerate(device, ENUM_CURRENT_SETTINGS, &current))
    return false;
  for (auto mode : WindowsResolutionModes(device, current, api)) {
    if (mode.dmPelsWidth != requested.width ||
        mode.dmPelsHeight != requested.height)
      continue;
    if (current.dmPelsWidth == requested.width &&
        current.dmPelsHeight == requested.height)
      return true;
    if (api.change(device, &mode, nullptr, CDS_TEST, nullptr) !=
        DISP_CHANGE_SUCCESSFUL)
      return false;
    // Dynamic change only; never persist remote choices in the user's registry.
    if (api.change(device, &mode, nullptr, 0, nullptr) !=
        DISP_CHANGE_SUCCESSFUL)
      return false;
    DEVMODEW applied{};
    applied.dmSize = sizeof(applied);
    if (api.enumerate(device, ENUM_CURRENT_SETTINGS, &applied) &&
        applied.dmPelsWidth == requested.width &&
        applied.dmPelsHeight == requested.height)
      return true;
    api.change(device, &current, nullptr, 0, nullptr);
    return false;
  }
  return false;
}


inline bool ResolveWindowsResolutionDisplay(const DisplayInfo &display,
                                            std::wstring &device,
                                            std::string &key) {
  if (display.width <= 0 || display.height <= 0)
    return false;
  MONITORINFOEXW monitor{};
  monitor.cbSize = sizeof(monitor);
  if (display.handle &&
      GetMonitorInfoW(static_cast<HMONITOR>(display.handle), &monitor)) {
    if (GetDisplayLabel(monitor.szDevice) != display.name)
      return false;
    device = monitor.szDevice;
  } else {
    // A mode change can invalidate HMONITOR before capture publishes its new
    // geometry. Resolve the same native output; the interface key below still
    // protects change requests against a different monitor occupying the slot.
    for (DWORD index = 0; index < 256; ++index) {
      DISPLAY_DEVICEW adapter{};
      adapter.cb = sizeof(adapter);
      if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0))
        break;
      if ((adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
          GetDisplayLabel(adapter.DeviceName) == display.name) {
        device = adapter.DeviceName;
        break;
      }
    }
    if (device.empty())
      return false;
  }
  return WindowsResolutionDeviceKey(device, key);
}

inline bool SameWindowsResolutionMode(const DEVMODEW &mode,
                                      const DEVMODEW &original) {
  return mode.dmPelsWidth == original.dmPelsWidth &&
         mode.dmPelsHeight == original.dmPelsHeight &&
         mode.dmBitsPerPel == original.dmBitsPerPel &&
         mode.dmDisplayFrequency == original.dmDisplayFrequency &&
         mode.dmDisplayFlags == original.dmDisplayFlags &&
         (!(original.dmFields & DM_DISPLAYORIENTATION) ||
          mode.dmDisplayOrientation == original.dmDisplayOrientation) &&
         (!(original.dmFields & DM_DISPLAYFIXEDOUTPUT) ||
          mode.dmDisplayFixedOutput == original.dmDisplayFixedOutput);
}

inline bool QueryWindowsDpiScale(const wchar_t *device, int *current_percent,
                                 std::vector<int> *available_scales);
inline bool ApplyWindowsDisplayScale(const wchar_t *device, int scale_percent);

inline std::function<bool()> CaptureWindowsDisplayResolution(

    const std::vector<DisplayInfo> &displays,
    const DisplayResolutionChange &change,
    const WindowsResolutionApi &api = {}) {
  if (change.display_id < 0 || change.display_id >= int(displays.size()))
    return {};
  std::wstring device;
  std::string key;
  if (!ResolveWindowsResolutionDisplay(displays[change.display_id], device, key) ||
      key != change.display_key)
    return {};
  DEVMODEW original{};
  original.dmSize = sizeof(original);
  if (!api.enumerate(device.c_str(), ENUM_CURRENT_SETTINGS, &original)) return {};
  int original_scale = 0;
  QueryWindowsDpiScale(device.c_str(), &original_scale, nullptr);
  return [device, key, original, original_scale, api] {
    std::string current_key;
    // Resolve the native output, not a capture slot or stale HMONITOR. Never
    // apply a saved mode to a different monitor plugged into the same output.
    if (!WindowsResolutionDeviceKey(device, current_key) || current_key != key)
      return false;
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    if (!api.enumerate(device.c_str(), ENUM_CURRENT_SETTINGS, &current)) return false;
    bool ok = true;
    if (!SameWindowsResolutionMode(current, original)) {
      auto mode = original;
      if (api.change(device.c_str(), &mode, nullptr, CDS_TEST, nullptr) !=
              DISP_CHANGE_SUCCESSFUL ||
          api.change(device.c_str(), &mode, nullptr, 0, nullptr) !=
              DISP_CHANGE_SUCCESSFUL)
        return false;
      ok = api.enumerate(device.c_str(), ENUM_CURRENT_SETTINGS, &current) &&
           SameWindowsResolutionMode(current, original);
    }
    if (ok && original_scale > 0) {
      int cur_scale = 0;
      if (QueryWindowsDpiScale(device.c_str(), &cur_scale, nullptr) &&
          cur_scale != original_scale) {
        ApplyWindowsDisplayScale(device.c_str(), original_scale);
      }
    }
    return ok;
  };
}

// Windows 10/11 per-monitor DPI scaling via DisplayConfig device info packets
// (the same mechanism used by Windows Settings -> System -> Display -> Scale).
constexpr int kWindowsDpiScaleTable[] = {
    100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500};

struct WindowsDisplayConfigDpiGet {
  DISPLAYCONFIG_DEVICE_INFO_HEADER header;
  INT32 min_scale_rel;
  INT32 cur_scale_rel;
  INT32 max_scale_rel;
};

struct WindowsDisplayConfigDpiSet {
  DISPLAYCONFIG_DEVICE_INFO_HEADER header;
  INT32 scale_rel;
};

inline bool ResolveWindowsDisplayConfigSource(const wchar_t *device,
                                              LUID *adapter_id,
                                              UINT32 *source_id) {
  if (!device || !device[0] || !adapter_id || !source_id) return false;
  UINT32 path_count = 0;
  UINT32 mode_count = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS ||
      path_count == 0)
    return false;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
  std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
  if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
                         &mode_count, modes.data(), nullptr) != ERROR_SUCCESS)
    return false;
  paths.resize(path_count);
  for (const auto &path : paths) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = path.sourceInfo.adapterId;
    source.header.id = path.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
    if (_wcsicmp(source.viewGdiDeviceName, device) == 0) {
      *adapter_id = path.sourceInfo.adapterId;
      *source_id = path.sourceInfo.id;
      return true;
    }
  }
  return false;
}

struct WindowsDpiScaleCacheEntry {
  int current_percent = 0;
  std::vector<int> available_scales;
  std::chrono::steady_clock::time_point expires;
};

inline std::mutex& WindowsDpiScaleCacheMutex() {
  static std::mutex mutex;
  return mutex;
}

inline std::unordered_map<std::wstring, WindowsDpiScaleCacheEntry>&
WindowsDpiScaleCacheMap() {
  static std::unordered_map<std::wstring, WindowsDpiScaleCacheEntry> entries;
  return entries;
}

inline void InvalidateWindowsDpiScaleCache(const wchar_t *device = nullptr) {
  std::lock_guard lock(WindowsDpiScaleCacheMutex());
  auto& entries = WindowsDpiScaleCacheMap();
  if (device && device[0]) entries.erase(device);
  else entries.clear();
}

inline bool QueryWindowsDpiScale(const wchar_t *device, int *current_percent,
                                 std::vector<int> *available_scales) {
  if (!device || !device[0]) return false;
  const auto now = std::chrono::steady_clock::now();
  {
    std::lock_guard lock(WindowsDpiScaleCacheMutex());
    auto& entries = WindowsDpiScaleCacheMap();
    const auto it = entries.find(device);
    if (it != entries.end() && now < it->second.expires) {
      if (current_percent) *current_percent = it->second.current_percent;
      if (available_scales) *available_scales = it->second.available_scales;
      return it->second.current_percent > 0;
    }
  }
  LUID adapter_id{};
  UINT32 source_id = 0;
  if (!ResolveWindowsDisplayConfigSource(device, &adapter_id, &source_id))
    return false;
  WindowsDisplayConfigDpiGet req{};
  req.header.type = static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-3);
  req.header.size = sizeof(req);
  req.header.adapterId = adapter_id;
  req.header.id = source_id;
  if (DisplayConfigGetDeviceInfo(&req.header) != ERROR_SUCCESS) return false;

  constexpr int kTableSize =
      static_cast<int>(sizeof(kWindowsDpiScaleTable) / sizeof(kWindowsDpiScaleTable[0]));
  const int rec_idx = -req.min_scale_rel;
  const int cur_idx = std::clamp(rec_idx + req.cur_scale_rel, 0, kTableSize - 1);
  const int max_idx = std::clamp(rec_idx + req.max_scale_rel, 0, kTableSize - 1);
  if (rec_idx < 0 || rec_idx >= kTableSize || max_idx < 0) return false;

  WindowsDpiScaleCacheEntry cached;
  cached.current_percent = kWindowsDpiScaleTable[cur_idx];
  for (int i = 0; i <= max_idx; ++i) {
    cached.available_scales.push_back(kWindowsDpiScaleTable[i]);
  }
  cached.expires = now + std::chrono::seconds(30);
  if (current_percent) *current_percent = cached.current_percent;
  if (available_scales) *available_scales = cached.available_scales;
  {
    std::lock_guard lock(WindowsDpiScaleCacheMutex());
    WindowsDpiScaleCacheMap()[device] = std::move(cached);
  }
  return true;
}

inline bool ApplyWindowsDisplayScale(const wchar_t *device, int target_percent) {
  LUID adapter_id{};
  UINT32 source_id = 0;
  if (!ResolveWindowsDisplayConfigSource(device, &adapter_id, &source_id))
    return false;
  WindowsDisplayConfigDpiGet get_req{};
  get_req.header.type = static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-3);
  get_req.header.size = sizeof(get_req);
  get_req.header.adapterId = adapter_id;
  get_req.header.id = source_id;
  if (DisplayConfigGetDeviceInfo(&get_req.header) != ERROR_SUCCESS) return false;

  constexpr int kTableSize =
      static_cast<int>(sizeof(kWindowsDpiScaleTable) / sizeof(kWindowsDpiScaleTable[0]));
  const int rec_idx = -get_req.min_scale_rel;
  const int max_idx = std::clamp(rec_idx + get_req.max_scale_rel, 0, kTableSize - 1);
  int target_idx = -1;
  for (int i = 0; i <= max_idx; ++i) {
    if (kWindowsDpiScaleTable[i] == target_percent) {
      target_idx = i;
      break;
    }
  }
  if (target_idx < 0) return false;
  const int target_rel = target_idx - rec_idx;
  if (target_rel == get_req.cur_scale_rel) return true;

  WindowsDisplayConfigDpiSet set_req{};
  set_req.header.type = static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(-4);
  set_req.header.size = sizeof(set_req);
  set_req.header.adapterId = adapter_id;
  set_req.header.id = source_id;
  set_req.scale_rel = target_rel;
  const bool ok = DisplayConfigSetDeviceInfo(&set_req.header) == ERROR_SUCCESS;
  if (ok) InvalidateWindowsDpiScaleCache(device);
  return ok;

}

inline int WindowsMonitorScale(HMONITOR monitor) {
  static const auto get_scale = []() -> decltype(&GetScaleFactorForMonitor) {
    const auto library = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return library ? reinterpret_cast<decltype(&GetScaleFactorForMonitor)>(
        GetProcAddress(library, "GetScaleFactorForMonitor")) : nullptr;
  }();
  DEVICE_SCALE_FACTOR scale{};
  return get_scale && SUCCEEDED(get_scale(monitor, &scale)) ? static_cast<int>(scale) : 0;
}

inline std::vector<DisplayResolutionInfo>
QueryWindowsDisplayResolutions(const std::vector<DisplayInfo> &displays) {
  std::vector<DisplayResolutionInfo> result;
  if (displays.empty()) return result;
  const auto kinds = QueryWindowsDisplayKinds();
  for (int index = 0;
       index < int(displays.size()) && index < kMaxResolutionDisplays;
       ++index) {
    DisplayResolutionInfo info;
    info.display_id = index;
    std::wstring device;
    if (!ResolveWindowsResolutionDisplay(displays[index], device,
                                         info.display_key))
      continue;
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    if (!EnumDisplaySettingsW(device.c_str(), ENUM_CURRENT_SETTINGS, &current))
      continue;
    info.current = {int(current.dmPelsWidth), int(current.dmPelsHeight)};
    if (!ValidDisplayResolution(info.current))
      continue;
    info.refresh_hz = NormalizeNominalRefreshHz(static_cast<int>(current.dmDisplayFrequency));
    auto rates = WindowsRefreshRatesForResolution(device.c_str(), current);
    if (info.refresh_hz > 0 &&
        std::find(rates.begin(), rates.end(), info.refresh_hz) == rates.end()) {
      rates.push_back(info.refresh_hz);
      std::sort(rates.begin(), rates.end(), std::greater<int>());
    }
    if (rates.size() > 1) info.refresh_rates = std::move(rates);
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof(monitor);
    if (displays[index].handle &&
        GetMonitorInfoW(static_cast<HMONITOR>(displays[index].handle), &monitor) &&
        _wcsicmp(device.c_str(), monitor.szDevice) == 0) {
      info.source_selectable = true;
      int dpi_scale = 0;
      std::vector<int> dpi_scales;
      if (QueryWindowsDpiScale(device.c_str(), &dpi_scale, &dpi_scales) && dpi_scale > 0) {
        info.scale_percent = dpi_scale;
        if (dpi_scales.size() > 1) info.scales = std::move(dpi_scales);
      } else {
        info.scale_percent = WindowsMonitorScale(static_cast<HMONITOR>(displays[index].handle));
      }
      for (const auto &[source, is_virtual] : kinds) {
        if (_wcsicmp(source.c_str(), monitor.szDevice) == 0) {
          info.is_virtual = is_virtual;
          break;
        }
      }
    }
    for (const auto &mode : WindowsResolutionModes(device.c_str(), current))
      info.modes.push_back({int(mode.dmPelsWidth), int(mode.dmPelsHeight)});
    result.push_back(std::move(info));
  }
  return result;
}

inline bool
ApplyWindowsDisplayResolution(const std::vector<DisplayInfo> &displays,
                              const DisplayResolutionChange &change) {
  if (change.display_id < 0 || change.display_id >= int(displays.size()))
    return false;
  std::wstring device;
  std::string key;
  if (!ResolveWindowsResolutionDisplay(displays[change.display_id], device,
                                       key) ||
      key != change.display_key)
    return false;
  if (change.scale_percent > 0) {
    return ApplyWindowsDisplayScale(device.c_str(), change.scale_percent);
  }
  if (change.refresh_hz > 0) {
    return ApplyWindowsRefreshRate(device.c_str(), change.refresh_hz);
  }
  return ApplyWindowsResolutionMode(device.c_str(), change.resolution);
}

} // namespace crossdesk

#endif

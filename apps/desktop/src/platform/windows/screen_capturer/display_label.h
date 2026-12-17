/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_DISPLAY_LABEL_H_
#define CROSSDESK_DISPLAY_LABEL_H_

#include <Windows.h>

#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace crossdesk {

inline std::string WideToUtf8(const std::wstring& wstr) {
  if (wstr.empty()) return {};
  const int size_needed =
      WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()),
                          nullptr, 0, nullptr, nullptr);
  if (size_needed <= 0) return {};
  std::string result(static_cast<size_t>(size_needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wstr.data(), static_cast<int>(wstr.size()),
                      result.data(), size_needed, nullptr, nullptr);
  return result;
}

// "\\.\DISPLAY1" -> "DISPLAY1": the label every Windows backend reports so
// the wrapper can alias older plugins that identify streams by name.
inline std::string GetDisplayLabel(const std::wstring& wide_name) {
  std::string name = WideToUtf8(wide_name);
  constexpr char kDevicePrefix[] = "\\\\.\\";
  if (name.rfind(kDevicePrefix, 0) == 0) {
    name.erase(0, sizeof(kDevicePrefix) - 1);
  }
  return name;
}

inline std::string TrimDisplayName(std::string s) {
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
    s.pop_back();
  size_t start = 0;
  while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) ++start;
  if (start > 0) s.erase(0, start);
  return s;
}

// Resolves the EDID/CCD friendly physical monitor name (e.g. "ROG PG32UCDM")
// for a GDI source label ("DISPLAY1" or "\\.\DISPLAY1"), falling back to the
// original label when no friendly name is reported (such as virtual outputs).
inline std::string GetFriendlyMonitorName(const std::string& display_label) {
  std::string normalized = display_label;
  constexpr char kDevicePrefix[] = "\\\\.\\";
  if (normalized.rfind(kDevicePrefix, 0) == 0) {
    normalized.erase(0, sizeof(kDevicePrefix) - 1);
  }
  if (normalized.empty()) return display_label;

  // Cache EDID/CCD friendly names for 30s so periodic polling never acquires
  // the WDDM display topology lock while a 3D game is running.
  struct CachedMonitorName {
    std::string friendly;
    std::chrono::steady_clock::time_point expires;
  };
  static std::mutex cache_mutex;
  static std::unordered_map<std::string, CachedMonitorName> cache;
  const auto now = std::chrono::steady_clock::now();
  {
    std::lock_guard lock(cache_mutex);
    auto it = cache.find(normalized);
    if (it != cache.end() && now < it->second.expires) {
      return it->second.friendly;
    }
  }
  const auto store_and_return = [&](std::string resolved) -> std::string {
    std::lock_guard lock(cache_mutex);
    cache[normalized] = {resolved, now + std::chrono::seconds(30)};
    return resolved;
  };

  UINT32 path_count = 0;
  UINT32 mode_count = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) == ERROR_SUCCESS &&
      path_count > 0) {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
                           &mode_count, modes.data(), nullptr) == ERROR_SUCCESS) {
      paths.resize(path_count);
      for (const auto& path : paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = path.sourceInfo.adapterId;
        source.header.id = path.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
        if (GetDisplayLabel(source.viewGdiDeviceName) != normalized) continue;

        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        target.header.size = sizeof(target);
        target.header.adapterId = path.targetInfo.adapterId;
        target.header.id = path.targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS &&
            target.monitorFriendlyDeviceName[0] != L'\0') {
          auto friendly = TrimDisplayName(WideToUtf8(target.monitorFriendlyDeviceName));
          if (!friendly.empty()) return store_and_return(std::move(friendly));
        }
      }
    }
  }

  std::wstring gdi_device = L"\\\\.\\" + std::wstring(normalized.begin(), normalized.end());
  DISPLAY_DEVICEW mon{};
  mon.cb = sizeof(mon);
  if (EnumDisplayDevicesW(gdi_device.c_str(), 0, &mon, 0) && mon.DeviceString[0] != L'\0') {
    auto fallback = TrimDisplayName(WideToUtf8(mon.DeviceString));
    if (!fallback.empty() && fallback != "Generic PnP Monitor" &&
        fallback != "Generic Non-PnP Monitor" &&
        fallback != "\xE9\x80\x9A\xE7\x94\xA8\xE5\x8D\xB3\xE6\x8F\x92\xE5\x8D\xB3\xE7\x94\xA8\xE7\x9B\x91\xE8\xA7\x86\xE5\x99\xA8") {
      return store_and_return(std::move(fallback));
    }
  }
  return store_and_return(display_label);

}

}  // namespace crossdesk

#endif  // CROSSDESK_DISPLAY_LABEL_H_

#pragma once

#include <Windows.h>
#include <string>
#include "../../../common/display_info.h"
#include "display_label.h"

namespace crossdesk {
inline bool WindowsResolutionDeviceKey(const std::wstring& device, std::string& key) {
  DISPLAY_DEVICEW target{};
  target.cb = sizeof(target);
  if (!EnumDisplayDevicesW(device.c_str(), 0, &target, EDD_GET_DEVICE_INTERFACE_NAME) ||
      !target.DeviceID[0]) return false;
  DISPLAY_DEVICEW other{};
  other.cb = sizeof(other);
  if (EnumDisplayDevicesW(device.c_str(), 1, &other, EDD_GET_DEVICE_INTERFACE_NAME))
    return false;  // A cloned source does not identify one target.
  key = WideToUtf8(device) + "|" + WideToUtf8(target.DeviceID);
  return true;
}

inline bool WindowsCaptureKeyMatches(const DisplayInfo& display, const std::string& expected) {
  MONITORINFOEXW monitor{};
  monitor.cbSize = sizeof(monitor);
  std::string key;
  return display.width > 0 && display.height > 0 && display.handle &&
         GetMonitorInfoW(static_cast<HMONITOR>(display.handle), &monitor) &&
         monitor.rcMonitor.left == display.left && monitor.rcMonitor.top == display.top &&
         monitor.rcMonitor.right == display.right && monitor.rcMonitor.bottom == display.bottom &&
         WindowsResolutionDeviceKey(monitor.szDevice, key) && key == expected;
}
}  // namespace crossdesk

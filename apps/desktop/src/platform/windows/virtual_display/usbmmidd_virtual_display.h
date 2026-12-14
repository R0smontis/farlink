/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-20
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_USBMMIDD_VIRTUAL_DISPLAY_H_
#define CROSSDESK_USBMMIDD_VIRTUAL_DISPLAY_H_

#include <Windows.h>

#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "super_screen_policy.h"
#include "usbmmidd_policy.h"

namespace crossdesk {

// Plug/unplug talks to the driver through Amyuni's installer and needs
// administrator rights inside the interactive session. An elevated GUI or
// SYSTEM host provisions locally with its own token.

struct UsbmmiddPackage {
  std::filesystem::path directory;
  std::filesystem::path installer;
  std::filesystem::path inf;  // empty when only the installer is present
  bool Available() const { return !installer.empty(); }
};

// Looks next to the running executable (usbmmidd_v2\, usbmmidd\,
// drivers\usbmmidd_v2\). Both the GUI and the helper live in the same folder.
UsbmmiddPackage LocateUsbmmiddPackage();

struct UsbmmiddStatus {
  bool package_available = false;
  bool driver_installed = false;
  int plugged_monitors = 0;
  std::string package_directory;
};
UsbmmiddStatus QueryUsbmmiddStatus();

// Active GDI source names with positive evidence; missing means unknown.
std::vector<std::pair<std::wstring, bool>> QueryWindowsDisplayKinds();

// Remember an attached display's current pixel mode for GUI/SYSTEM startup.
// Phantom targets and our own fallback monitor must not overwrite that mode.
VirtualDisplayMode ResolveVirtualDisplayMode(bool remember_attached = true);
// A real active monitor's current mode, or {0, 0} for headless/RDP desktops.
// This probe does not update the remembered mode or change display settings.
VirtualDisplayMode QueryAttachedPhysicalDisplayMode(
    std::wstring* device_name = nullptr);
// After a headless/virtual-display handoff, recover each real screen's native
// preferred pixel mode. Keep rotation and layout; never persist fallback modes.
// Returns false while topology/EDID is settling, so the owner can retry.
bool RestoreAttachedPhysicalDisplayModes(std::string* error = nullptr);

// Some IDDs report HDMI connectors, so the CCD connector alone cannot prove
// that the machine has a physical display.
const char* KnownVirtualDisplayDriver(const DISPLAY_DEVICEW& adapter);
// A plugged target can be detached from the desktop by SetDisplayConfig.
bool HasConnectedDisplayMonitor(const wchar_t* device);
// Only usbmmidd outputs currently attached to the desktop, for capture.
int CountUsbmmiddMonitors();
// GDI device name of an attached usbmmidd output, or empty while settling.
std::wstring FindUsbmmiddDisplayDeviceName();
bool IsUsbmmiddDisplayDevice(const std::wstring& device_name);
// True when |device_name| names any attached virtual display adapter supported
// by Super Screen. This is intentionally broader than the usbmmidd-specific
// helper because cursor embedding and capture must handle every IDD backend.
bool IsAnyVirtualDisplayDevice(const std::wstring& device_name);
// Enumerate valid timed modes advertised by a GDI display source.
std::vector<super_screen_policy::Mode> EnumerateVirtualDisplayModes(
    const std::wstring& device_name);
// Find the active or free GDI source for one newly arrived virtual target.
// QDC_ALL_PATHS can also list sources already driving another target.
bool ResolveVirtualDisplaySource(
    const std::function<bool(const DISPLAYCONFIG_PATH_TARGET_INFO&)>& matches,
    super_screen_policy::Mode requested, std::wstring* device_name);
// Root-enumerated device node present, plugged or not.
bool IsUsbmmiddDriverInstalled();

// Each step is idempotent so a retry after a partial failure converges.
bool InstallUsbmmiddDriver(const UsbmmiddPackage& package, std::string* error);
bool PlugUsbmmiddMonitor(const UsbmmiddPackage& package, DWORD timeout_ms,
                         std::string* error);
bool UnplugUsbmmiddMonitor(const UsbmmiddPackage& package, DWORD timeout_ms,
                           std::string* error);
// Applies a temporary mode without changing the persisted Windows layout.
bool ApplyUsbmmiddDisplayMode(VirtualDisplayMode requested, std::string* error);
bool ApplyVirtualDisplayMode(const std::wstring& device,
                             super_screen_policy::Mode requested,
                             super_screen_policy::Mode* applied,
                             std::string* error,
                             bool require_exact = false);
std::string BackupUsbmmiddModeRegistry();
bool ConfigureUsbmmiddCustomResolution(VirtualDisplayMode requested,
                                       std::string* error);
bool RestoreUsbmmiddModeRegistry(const std::string& backup,
                                  std::string* error);

// Installs the driver on first use, plugs one monitor when none is attached
// and applies |mode|. A mode failure is logged but keeps the display.
// |plugged| receives how many monitors this call plugged (0 when an existing
// usbmmidd monitor was reused) so the caller can release exactly those.
bool ProvisionUsbmmiddDisplay(VirtualDisplayMode mode, int* plugged,
                              std::string* error);
// Release only the caller's plug count, including detached targets.
bool ReleaseUsbmmiddDisplays(int count, std::string* error);

}  // namespace crossdesk

#endif  // CROSSDESK_USBMMIDD_VIRTUAL_DISPLAY_H_

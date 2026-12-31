#include "mttvdd_display.h"

#include <SetupAPI.h>
#include <bcrypt.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <swdevice.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <system_error>
#include <utility>
#include <vector>

#include "../screen_capturer/display_refresh.h"
#include "../screen_capturer/windows_display_key.h"
#include "../service/named_pipe_deadline.h"
#include "../service/service_host.h"
#include "display_readiness_poll.h"
#include "usbmmidd_virtual_display.h"

namespace crossdesk {
namespace {

using super_screen_policy::Mode;
using pipe_deadline_detail::Handle;
constexpr wchar_t kSettingsKey[] = L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver";
constexpr wchar_t kXml[] = L"vdd_settings.xml";
constexpr wchar_t kHelper[] = L"farlink_session_helper.exe";
constexpr wchar_t kPipePrefix[] = L"\\\\.\\pipe\\Farlink-SuperScreen-";
constexpr DWORD kCommandTimeout = 120000;
constexpr int kFirstSessionSlot = 2;
constexpr int kMaxSessionSlots = SessionVirtualDisplayWin::kMaxSessionVirtualDisplays;
constexpr const wchar_t* kInstanceIds[] = {
    L"SuperScreen0", L"SuperScreen1",
    L"SessionDisplay0", L"SessionDisplay1", L"SessionDisplay2", L"SessionDisplay3"};

struct CommandData {
  int slot;
  Mode mode;  // All zeros close the superseded software device.
};
struct CommandResult {
  DWORD error = ERROR_SUCCESS;
  wchar_t device[CCHDEVICENAME]{};
};

std::filesystem::path ExecutableDirectory() {
  wchar_t module[MAX_PATH];
  const DWORD size = GetModuleFileNameW(nullptr, module, MAX_PATH);
  if (!size || size >= MAX_PATH) return {};
  return std::filesystem::path(module).parent_path();
}

std::filesystem::path Package() {
  const auto base = ExecutableDirectory();
  if (base.empty()) return {};
  return base / L"usbmmidd_v2" / L"mttvdd";
}

// Pin the individual release files even for a portable copy. SetupAPI also
// validates the signed catalog. Never install a root or publisher certificate.
bool StagePackage(const std::filesystem::path& package,
                  const std::filesystem::path& directory, std::string* settings) {
  struct File {
    const wchar_t* name;
    const char* digest;
  };
  constexpr File files[] = {
      {L"MttVDD.inf", "2cb2bbf71a3174bc37e5e12be245eb8b767b6b3aac0ab2b36da55ccc61f943b9"},
      {L"MttVDD.cat", "ee3501e3120210e16cf198b57cac55b23f4ad41a58f597199d99c47d6a5f5ac8"},
      {L"MttVDD.dll", "b0e39e6ea01171f1dca7b047d09100400f40883ce6a4fe1b37eb80ac095d7828"},
      {kXml, "f2d9d56cb62ab7f406b47b0c351aebe8b22486e7567953d591f69d439e03a535"}};
  constexpr char hex[] = "0123456789abcdef";
  for (const auto& file : files) {
    std::ifstream in(package / file.name, std::ios::binary | std::ios::ate);
    const auto size = in.tellg();
    if (size <= 0 || size > 16 * 1024 * 1024) return false;
    std::string bytes(static_cast<size_t>(size), '\0');
    if (!in.seekg(0).read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return false;
    UCHAR hash[32];
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                   reinterpret_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()),
                   hash, sizeof(hash)) != 0) return false;
    for (size_t i = 0; i < std::size(hash); ++i) {
      if (file.digest[i * 2] != hex[hash[i] >> 4] ||
          file.digest[i * 2 + 1] != hex[hash[i] & 15]) return false;
    }
    if (file.name == kXml) {
      *settings = std::move(bytes);
    } else {
      // Do not ask SetupAPI to reopen a portable, user-writable bundle after
      // verification. Stage exactly the checked bytes in our private folder.
      std::ofstream out(directory / file.name, std::ios::binary | std::ios::trunc);
      out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      out.close();
      if (!out) return false;
    }
  }
  return true;
}

// The UMDF host reads VDDPATH on driver entry, then vdd_settings.xml on
// each device arrival. Keep one private directory for the helper's lifetime,
// but point VDDPATH there only while PnP brings up a device. Never
// write through another application's path or edit its XML.
class SettingsPath {
 public:
  ~SettingsPath() {
    if (!key_) return;
    if (changed_) {
      wchar_t current[MAX_PATH]{};
      DWORD size = sizeof(current);
      if (RegGetValueW(key_, nullptr, L"VDDPATH", RRF_RT_REG_SZ, nullptr, current,
                       &size) == ERROR_SUCCESS && path_ == current) {
        if (previous_size_)
          RegSetValueExW(key_, L"VDDPATH", 0, REG_SZ,
                         reinterpret_cast<const BYTE*>(previous_), previous_size_);
        else
          RegDeleteValueW(key_, L"VDDPATH");
      }
    }
    RegCloseKey(key_);
  }
  bool Set(const std::filesystem::path& directory) {
    path_ = directory.wstring();
    if (path_.size() >= MAX_PATH ||
        RegCreateKeyExW(HKEY_LOCAL_MACHINE, kSettingsKey, 0, nullptr, 0,
                        KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_WOW64_64KEY,
                        nullptr, &key_, nullptr) != ERROR_SUCCESS) return false;
    previous_size_ = sizeof(previous_);
    const LONG rc = RegGetValueW(key_, nullptr, L"VDDPATH", RRF_RT_REG_SZ,
                                 nullptr, previous_, &previous_size_);
    if (rc == ERROR_FILE_NOT_FOUND) previous_size_ = 0;
    else if (rc != ERROR_SUCCESS) return false;
    changed_ = RegSetValueExW(key_, L"VDDPATH", 0, REG_SZ,
        reinterpret_cast<const BYTE*>(path_.c_str()),
        static_cast<DWORD>((path_.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    return changed_;
  }
 private:
  HKEY key_ = nullptr;
  std::wstring path_;
  wchar_t previous_[MAX_PATH]{};
  DWORD previous_size_ = 0;
  bool changed_ = false;
};

struct Arrival {
  Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  HRESULT result = E_PENDING;
  wchar_t instance[MAX_PATH]{};
};

void WINAPI DeviceCreated(HSWDEVICE, HRESULT result, void* context, PCWSTR instance) {
  auto& arrival = *static_cast<Arrival*>(context);
  arrival.result = result;
  if (SUCCEEDED(result) && (!instance || wcscpy_s(arrival.instance, instance)))
    arrival.result = E_INVALIDARG;
  SetEvent(arrival.event.value);
}

// Device paths are opaque. Resolve the CCD interface to the PnP instance
// reported by SwDeviceCreate instead of parsing its symbolic link or matching
// a friendly name that could belong to another application's virtual monitor.
bool IsAdapterInstance(PCWSTR path, PCWSTR instance) {
  HDEVINFO devices = SetupDiCreateDeviceInfoList(nullptr, nullptr);
  if (devices == INVALID_HANDLE_VALUE) return false;
  const std::unique_ptr<void, decltype(&SetupDiDestroyDeviceInfoList)>
      close_devices(devices, &SetupDiDestroyDeviceInfoList);
  SP_DEVICE_INTERFACE_DATA adapter{};
  adapter.cbSize = sizeof(adapter);
  if (!SetupDiOpenDeviceInterfaceW(devices, path, 0, &adapter)) return false;
  SP_DEVINFO_DATA data{};
  data.cbSize = sizeof(data);
  DWORD required = 0;
  // The size query also fills DeviceInfoData, even on insufficient buffer.
  SetupDiGetDeviceInterfaceDetailW(devices, &adapter, nullptr, 0, &required, &data);
  wchar_t id[MAX_PATH];
  return required && SetupDiGetDeviceInstanceIdW(devices, &data, id, MAX_PATH, nullptr) &&
         _wcsicmp(id, instance) == 0;
}

bool ResolveSource(PCWSTR instance, Mode mode, CommandResult* result) {
  std::wstring device;
  const bool found = ResolveVirtualDisplaySource([&](const auto& output) {
    DISPLAYCONFIG_ADAPTER_NAME adapter{};
    adapter.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(adapter),
                      output.adapterId, 0};
    return DisplayConfigGetDeviceInfo(&adapter.header) == ERROR_SUCCESS &&
           IsAdapterInstance(adapter.adapterDevicePath, instance);
  }, mode, &device);
  return found && wcscpy_s(result->device, device.c_str()) == 0;
}

struct DeviceSlots {
  std::filesystem::path directory;
  std::string settings;
  HSWDEVICE devices[std::size(kInstanceIds)]{};
  Mode modes[std::size(kInstanceIds)]{};

  ~DeviceSlots() {
    for (auto device : devices) if (device) SwDeviceClose(device);
    if (!directory.empty()) {
      for (const auto* name : {kXml, L"MttVDD.inf", L"MttVDD.cat", L"MttVDD.dll"})
        DeleteFileW((directory / name).c_str());
      RemoveDirectoryW(directory.c_str());
    }
  }

  DWORD Prepare(const std::wstring& channel) {
    const auto package = Package();
    if (package.empty()) return ERROR_PATH_NOT_FOUND;
    wchar_t program_files[MAX_PATH];
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PROGRAM_FILES, nullptr,
                                SHGFP_TYPE_CURRENT, program_files))) return ERROR_PATH_NOT_FOUND;
    auto path = std::filesystem::path(program_files) / (L"Farlink-MttVDD-" + channel);
    if (!CreateDirectoryW(path.c_str(), nullptr)) return GetLastError();
    directory = std::move(path);
    if (!StagePackage(package, directory, &settings)) return ERROR_INVALID_DATA;
    if (!SetupCopyOEMInfW((directory / L"MttVDD.inf").c_str(), nullptr, SPOST_PATH, 0,
                          nullptr, 0, nullptr, nullptr)) return GetLastError();
    return ERROR_SUCCESS;
  }

  DWORD Apply(const CommandData& command, CommandResult* result) {
    if (command.slot < 0 || command.slot >= static_cast<int>(std::size(devices)))
      return ERROR_INVALID_PARAMETER;
    auto& device = devices[command.slot];
    if (command.mode == Mode{}) {
      if (device) SwDeviceClose(device);
      device = nullptr;
      modes[command.slot] = {};
      return ERROR_SUCCESS;
    }
    if (device) return ERROR_BUSY;
    std::string xml = settings;
    std::vector<Mode> siblings;
    for (size_t i = kFirstSessionSlot; i < std::size(devices); ++i)
      if (devices[i]) siblings.push_back(modes[i]);
    if (!super_screen_policy::RegisterMttVddMode(command.mode, &xml, siblings))
      return ERROR_INVALID_PARAMETER;
    std::ofstream output(directory / kXml, std::ios::binary | std::ios::trunc);
    output.write(xml.data(), static_cast<std::streamsize>(xml.size()));
    output.close();
    if (!output) return ERROR_WRITE_FAULT;
    SettingsPath config;
    if (!config.Set(directory)) return ERROR_ACCESS_DENIED;
    Arrival arrival;
    if (!arrival.event.value) return GetLastError();
    SW_DEVICE_CREATE_INFO info{};
    info.cbSize = sizeof(info);
    info.pszInstanceId = kInstanceIds[command.slot];
    info.pszzHardwareIds = L"MttVDD\0";  // The INF's software-device hardware ID.
    info.pszDeviceDescription = command.slot >= kFirstSessionSlot
        ? L"Farlink Session Display" : L"Farlink Super Screen";
    info.CapabilityFlags = SWDeviceCapabilitiesRemovable | SWDeviceCapabilitiesDriverRequired;
    const HRESULT hr = SwDeviceCreate(L"FarlinkMttVDD", L"HTREE\\ROOT\\0", &info,
                                      0, nullptr, DeviceCreated, &arrival, &device);
    if (FAILED(hr)) return static_cast<DWORD>(hr);
    if (WaitForSingleObject(arrival.event.value, 15000) != WAIT_OBJECT_0 ||
        FAILED(arrival.result)) {
      // SwDeviceClose drains a late creation callback before its context dies.
      SwDeviceClose(device);
      device = nullptr;
      return SUCCEEDED(arrival.result) || arrival.result == E_PENDING
          ? ERROR_TIMEOUT : static_cast<DWORD>(arrival.result);
    }
    if (!WaitForDisplayReadiness(10000,
            [&] { return ResolveSource(arrival.instance, command.mode, result); },
            [] { return false; }, [] { return GetTickCount64(); }, [](DWORD ms) { Sleep(ms); })) {
      SwDeviceClose(device);
      device = nullptr;
      return ERROR_NOT_READY;
    }
    modes[command.slot] = command.mode;
    return ERROR_SUCCESS;
  }
};

struct DesktopSource {
  std::wstring name;
  POINTL position;
  DWORD width;
  DWORD height;
  bool primary;
  DWORD refresh = 0;
  DWORD orientation = DMDO_DEFAULT;
  std::string key{};
};

// Capture the pre-plug layout in physical pixels. Align with the top of the
// rightmost screen, even if that screen is entirely above/below the primary.
bool ReadDesktopLayout(std::vector<DesktopSource>* sources, POINTL* origin) {
  int64_t right = 0;
  bool have_primary = false;
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW adapter{};
    adapter.cb = sizeof(adapter);
    if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) break;
    if (!(adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
        (adapter.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER)) continue;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsExW(adapter.DeviceName, ENUM_CURRENT_SETTINGS, &mode, 0))
      return false;
    const bool primary = (adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
    have_primary = have_primary || primary;
    sources->push_back({adapter.DeviceName, mode.dmPosition, mode.dmPelsWidth,
                        mode.dmPelsHeight, primary, mode.dmDisplayFrequency, mode.dmDisplayOrientation});
    const int64_t edge = static_cast<int64_t>(mode.dmPosition.x) + mode.dmPelsWidth;
    if (edge > right) {
      right = edge;
      origin->y = mode.dmPosition.y;
    }
  }
  if (!have_primary || right <= 0 || right > (std::numeric_limits<LONG>::max)())
    return false;
  origin->x = static_cast<LONG>(right);
  return true;
}

// Only retain modes for virtual targets still leased to this process.
// Save what the user actually set, not the rate originally requested.
template <typename Entries>
std::vector<DesktopSource> SnapshotSiblings(const std::vector<DesktopSource>& desktop,
                                             const Entries& entries, int skip = -1) {
  std::vector<DesktopSource> result;
  for (const auto& entry : entries) {
    if (entry.slot == skip) continue;
    for (const auto& source : desktop) {
      if (source.primary || _wcsicmp(entry.device.c_str(), source.name.c_str())) continue;
      std::string key;
      if (!WindowsResolutionDeviceKey(source.name, key) || key != entry.key) continue;
      result.push_back(source);
      result.back().key = std::move(key);
    }
  }
  return result;
}

// A new indirect monitor may cause CCD to choose fresh timings for *every*
// path. Correct only the affected target after its binding stabilizes. Never
// commit a global registry change or continuously override manual changes.
bool ReconcileSessionModes(const std::vector<DesktopSource>& saved) {
  if (saved.empty()) return true;
  // The first CCD snapshot after unplug often predates the last modeset.
  ULONGLONG stable_since = 0;
  std::vector<ULONGLONG> retry_at(saved.size());
  const auto check = [&] {
    bool matched = true;
    for (size_t i = 0; i < saved.size(); ++i) {
      const auto& source = saved[i];
      std::string key;
      DEVMODEW mode{};
      mode.dmSize = sizeof(mode);
      if (!WindowsResolutionDeviceKey(source.name, key) || key != source.key ||
          !IsAnyVirtualDisplayDevice(source.name) ||
          !EnumDisplaySettingsExW(source.name.c_str(), ENUM_CURRENT_SETTINGS, &mode, 0) ||
          (mode.dmPosition.x == 0 && mode.dmPosition.y == 0)) {
        matched = false;
        continue;
      }
      if (mode.dmPelsWidth == source.width && mode.dmPelsHeight == source.height &&
          mode.dmDisplayOrientation == source.orientation &&
          MatchesSessionRate(mode.dmDisplayFrequency, source.refresh)) continue;
      matched = false;
      if (GetTickCount64() < retry_at[i]) continue;
      // Use the current origin. Windows may have closed a gap on unplug or
      // the user may have repositioned the panel during the transaction.
      mode.dmPelsWidth = source.width;
      mode.dmPelsHeight = source.height;
      mode.dmDisplayOrientation = source.orientation;
      mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_POSITION | DM_DISPLAYORIENTATION;
      if (source.refresh > 1) {
        mode.dmDisplayFrequency = source.refresh;
        mode.dmFields |= DM_DISPLAYFREQUENCY;
      }
      if (ChangeDisplaySettingsExW(source.name.c_str(), &mode, nullptr, CDS_TEST, nullptr) ==
              DISP_CHANGE_SUCCESSFUL &&
          WindowsResolutionDeviceKey(source.name, key) && key == source.key)
        ChangeDisplaySettingsExW(source.name.c_str(), &mode, nullptr, 0, nullptr);
      retry_at[i] = GetTickCount64() + 200;
    }
    if (!matched) stable_since = 0;
    else if (!stable_since) stable_since = GetTickCount64();
    return matched && GetTickCount64() - stable_since >= 500;
  };
  return WaitForDisplayReadiness(2500, check, [] { return false; },
      [] { return GetTickCount64(); }, [](DWORD ms) { Sleep(ms); });
}

bool SessionLayoutReady(const std::vector<DesktopSource>& desktop,
                        const DesktopSource& session, bool require_size, DWORD refresh = 0) {
  // Distinguish a missing attachment from a recalled (wrong) desktop size.
  // Changing only the virtual raster must not reapply the physical topology.
  // Windows may adjust position and refresh on an indirect display.
  size_t matched = 0;
  bool extended = false;
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW adapter{};
    adapter.cb = sizeof(adapter);
    if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) break;
    if (!(adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
    const bool primary = (adapter.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
    if (_wcsicmp(adapter.DeviceName, session.name.c_str()) == 0) {
      DEVMODEW cur{};
      cur.dmSize = sizeof(cur);
      if (primary ||
          !EnumDisplaySettingsExW(session.name.c_str(), ENUM_CURRENT_SETTINGS, &cur, 0) ||
          cur.dmPelsWidth == 0 || cur.dmPelsHeight == 0 ||
          (require_size && (cur.dmPelsWidth != session.width ||
                            cur.dmPelsHeight != session.height)) ||
          !MatchesSessionRate(cur.dmDisplayFrequency, refresh)) {
        return false;
      }
      extended = true;
      continue;
    }
    const auto original = std::find_if(desktop.begin(), desktop.end(), [&](const auto& source) {
      return _wcsicmp(source.name.c_str(), adapter.DeviceName) == 0;
    });
    if (original == desktop.end()) continue;
    if (primary != original->primary) return false;
    ++matched;
  }
  return extended && matched == desktop.size();
}

bool ExtendSessionDisplay(const std::vector<DesktopSource>& desktop,
                          DesktopSource& session, DWORD refresh,
                          std::string* key, std::string* error) {
  // An occupied source may be driving an existing monitor in clone mode.
  // Only the new software device may be the subject of a mode change.
  if (std::any_of(desktop.begin(), desktop.end(), [&](const auto& source) {
        return _wcsicmp(source.name.c_str(), session.name.c_str()) == 0;
      })) {
    if (error) *error = "session_virtual_source_in_use";
    return false;
  }
  if (!SessionLayoutReady(desktop, session, false)) {
    // On Windows 11, plugging in an MttVDD target can cause CCD to recall a
    // single-display topology and temporarily turn OFF the pre-existing
    // physical monitor (DISPLAY1). Explicitly restore ALL pre-existing desktop
    // monitors alongside the new virtual monitor via SDC_TOPOLOGY_EXTEND /
    // QDC_ALL_PATHS so physical + virtual coexist in Extend mode (05-06).
    auto is_desired_source = [&](const wchar_t* gdi_name) -> bool {
      if (_wcsicmp(gdi_name, session.name.c_str()) == 0) return true;
      return std::any_of(desktop.begin(), desktop.end(), [&](const auto& d) {
        return _wcsicmp(d.name.c_str(), gdi_name) == 0;
      });
    };
    UINT32 path_count = 0, mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ALL_PATHS, &path_count, &mode_count) ==
        ERROR_SUCCESS) {
      std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
      std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
      if (QueryDisplayConfig(QDC_ALL_PATHS, &path_count, paths.data(),
                             &mode_count, modes.data(), nullptr) == ERROR_SUCCESS) {
        paths.resize(path_count);
        modes.resize(mode_count);
        std::vector<DISPLAYCONFIG_PATH_INFO> next_paths;
        std::vector<std::wstring> covered_names;
        auto already_covered = [&](const wchar_t* name) {
          return std::any_of(covered_names.begin(), covered_names.end(),
                             [&](const std::wstring& s) {
                               return _wcsicmp(s.c_str(), name) == 0;
                             });
        };
        auto source_taken = [&](const DISPLAYCONFIG_PATH_INFO& p) {
          return std::any_of(
              next_paths.begin(), next_paths.end(),
              [&](const DISPLAYCONFIG_PATH_INFO& o) {
                return o.sourceInfo.id == p.sourceInfo.id &&
                       o.sourceInfo.adapterId.LowPart == p.sourceInfo.adapterId.LowPart &&
                       o.sourceInfo.adapterId.HighPart == p.sourceInfo.adapterId.HighPart;
              });
        };
        for (const auto& p : paths) {
          if (!(p.flags & DISPLAYCONFIG_PATH_ACTIVE)) continue;
          DISPLAYCONFIG_SOURCE_DEVICE_NAME src_name{};
          src_name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
                             sizeof(src_name), p.sourceInfo.adapterId,
                             p.sourceInfo.id};
          if (DisplayConfigGetDeviceInfo(&src_name.header) == ERROR_SUCCESS) {
            // Keep only paths belonging to the pre-existing desktop or the new
            // session output so disabled physical monitors stay off under Super Screen.
            if (!is_desired_source(src_name.viewGdiDeviceName)) continue;
            covered_names.emplace_back(src_name.viewGdiDeviceName);
          }
          DISPLAYCONFIG_PATH_INFO kept = p;
          kept.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
          kept.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
          next_paths.push_back(kept);
        }
        bool added_any = false;
        for (const auto& p : paths) {
          if ((p.flags & DISPLAYCONFIG_PATH_ACTIVE) || !p.targetInfo.targetAvailable) {
            continue;
          }
          DISPLAYCONFIG_SOURCE_DEVICE_NAME src_name{};
          src_name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
                             sizeof(src_name), p.sourceInfo.adapterId,
                             p.sourceInfo.id};
          if (DisplayConfigGetDeviceInfo(&src_name.header) != ERROR_SUCCESS ||
              !is_desired_source(src_name.viewGdiDeviceName) ||
              already_covered(src_name.viewGdiDeviceName) ||
              source_taken(p)) {
            continue;
          }
          DISPLAYCONFIG_PATH_INFO activate = p;
          activate.flags |= DISPLAYCONFIG_PATH_ACTIVE;
          activate.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
          activate.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
          next_paths.push_back(activate);
          covered_names.emplace_back(src_name.viewGdiDeviceName);
          added_any = true;
        }
        if (added_any) {
          // Pass 0/nullptr for modes with INVALID mode indices so Windows CCD
          // allocates fresh modes for ALL supplied paths instead of failing
          // with ERROR_INVALID_PARAMETER on mixed valid/INVALID mode indices.
          SetDisplayConfig(static_cast<UINT32>(next_paths.size()),
                           next_paths.data(), 0, nullptr,
                           SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG |
                               SDC_ALLOW_CHANGES);
        }
      }
    }
    bool desktop_has_physical = false;
    for (DWORD index = 0;; ++index) {
      DISPLAY_DEVICEW adapter{};
      adapter.cb = sizeof(adapter);
      if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) break;
      const bool in_desktop = std::any_of(
          desktop.begin(), desktop.end(), [&](const auto& d) {
            return _wcsicmp(d.name.c_str(), adapter.DeviceName) == 0;
          });
      if (in_desktop && KnownVirtualDisplayDriver(adapter) == nullptr) {
        desktop_has_physical = true;
        break;
      }
    }
    if (desktop_has_physical && !SessionLayoutReady(desktop, session, false)) {
      // Fallback ONLY when physical displays were already active (never when
      // Super Screen intentionally turned physical monitors off).
      SetDisplayConfig(0, nullptr, 0, nullptr,
                       SDC_APPLY | SDC_TOPOLOGY_EXTEND);
    }
  }
  if (!SessionLayoutReady(desktop, session, true, refresh)) {
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    mode.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT |
                    DM_BITSPERPEL | DM_DISPLAYFREQUENCY;
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    const bool attached = SessionLayoutReady(desktop, session, false);
    mode.dmPosition = attached && EnumDisplaySettingsExW(
                         session.name.c_str(), ENUM_CURRENT_SETTINGS, &current, 0)
                         ? current.dmPosition : session.position;
    mode.dmPelsWidth = session.width;
    mode.dmPelsHeight = session.height;
    mode.dmBitsPerPel = 32;
    mode.dmDisplayFrequency = refresh;
    LONG result = ChangeDisplaySettingsExW(session.name.c_str(), &mode, nullptr, CDS_TEST, nullptr);
    if (result != DISP_CHANGE_SUCCESSFUL) {
      std::vector<int> rates;
      for (DWORD index = 0;; ++index) {
        DEVMODEW available{};
        available.dmSize = sizeof(available);
        if (!EnumDisplaySettingsExW(session.name.c_str(), index, &available, 0)) break;
        if (available.dmPelsWidth == session.width && available.dmPelsHeight == session.height &&
            available.dmBitsPerPel == 32 && !(available.dmDisplayFlags & DM_INTERLACED))
          rates.push_back(static_cast<int>(available.dmDisplayFrequency));
      }
      RankSessionRates(rates, static_cast<int>(refresh));
      for (int hz : rates) {
        mode.dmDisplayFrequency = static_cast<DWORD>(hz);
        result = ChangeDisplaySettingsExW(session.name.c_str(), &mode, nullptr, CDS_TEST, nullptr);
        if (result == DISP_CHANGE_SUCCESSFUL) {
          refresh = mode.dmDisplayFrequency;
          break;
        }
      }
      mode.dmDisplayFrequency = refresh;
    }
    if (result == DISP_CHANGE_SUCCESSFUL) {
      result = ChangeDisplaySettingsExW(session.name.c_str(), &mode, nullptr, 0, nullptr);
    }
    if (result != DISP_CHANGE_SUCCESSFUL && !attached) {
      // Attaching a 2nd+ detached virtual monitor on Windows 11 often requires
      // staging with CDS_UPDATEREGISTRY | CDS_NORESET then committing globally.
      result = ChangeDisplaySettingsExW(session.name.c_str(), &mode, nullptr,
                                        CDS_UPDATEREGISTRY | CDS_NORESET, nullptr);
      if (result == DISP_CHANGE_SUCCESSFUL) {
        result = ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr);
      }
    }
    if (result != DISP_CHANGE_SUCCESSFUL && !SessionLayoutReady(desktop, session, true, refresh)) {
      if (error) *error = "session_virtual_extend_failed:" + std::to_string(result);
      return false;
    }
  }

  session.refresh = refresh;
  const auto ready = [&] {
    // Obtain the identity as soon as the output is attached. Windows can
    // acknowledge the exact test but silently apply another mode. The
    // identity-checked reconciliation below retries the actual modeset.
    return SessionLayoutReady(desktop, session, false) &&
           WindowsResolutionDeviceKey(session.name, *key);
  };
  if (WaitForDisplayReadiness(5000, ready, [] { return false; },
          [] { return GetTickCount64(); }, [](DWORD ms) { Sleep(ms); })) return true;
  if (error) *error = "session_virtual_layout_unavailable";
  return false;
}

bool Failure(std::string* error, DWORD code) {
  if (error) *error = (code == ERROR_ACCESS_DENIED || code == ERROR_CANCELLED ||
                       code == ERROR_ELEVATION_REQUIRED || code == static_cast<DWORD>(E_ACCESSDENIED))
      ? "super_screen_elevation_required" : "super_screen_mttvdd_failed:" + std::to_string(code);
  return false;
}

}  // namespace

int RunMttVddHelper(const std::string& channel, bool (*trusted_parent)(DWORD)) {
  if (channel.size() != 38 || channel.front() != '{' || channel.back() != '}') return 1;
  std::wstring token(channel.begin(), channel.end());
  GUID guid{};
  if (FAILED(IIDFromString(token.c_str(), &guid))) return 1;
  Handle pipe{CreateFileW((kPipePrefix + token).c_str(), GENERIC_READ | GENERIC_WRITE,
      0, nullptr, OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr)};
  ULONG pid = 0, session = 0;
  DWORD own_session = 0;
  if (pipe.value == INVALID_HANDLE_VALUE || !GetNamedPipeServerProcessId(pipe.value, &pid) ||
      !GetNamedPipeServerSessionId(pipe.value, &session) ||
      !ProcessIdToSessionId(GetCurrentProcessId(), &own_session) ||
      session != own_session || !trusted_parent(pid)) return 1;
  // A process-scoped device survives controller disconnect, but cannot be
  // stranded when the host is killed and Windows closes the server handle.
  DeviceSlots slots;
  CommandData command{};
  DWORD bytes = 0;
  while (ReadFile(pipe.value, &command, sizeof(command), &bytes, nullptr) && bytes == sizeof(command)) {
    CommandResult result;
    if (slots.directory.empty()) result.error = slots.Prepare(token);
    if (!result.error) result.error = slots.Apply(command, &result);
    if (!WriteFile(pipe.value, &result, sizeof(result), &bytes, nullptr) ||
        bytes != sizeof(result)) break;
  }
  return 0;
}

bool MttVddDisplay::Available() {
  const auto package = Package();
  std::error_code ec;
  return !package.empty() && std::filesystem::is_regular_file(ExecutableDirectory() / kHelper, ec) &&
         std::filesystem::is_regular_file(package / L"MttVDD.inf", ec);
}

bool MttVddDisplay::Start(Mode mode, std::string* error) {
  GUID id{};
  wchar_t token[39]{};
  if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, token, 39))
    return Failure(error, ERROR_INVALID_DATA);
  const auto name = std::wstring(kPipePrefix) + token;
  pipe_ = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
      FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE |
      PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0, nullptr);
  if (pipe_ == INVALID_HANDLE_VALUE) return Failure(error, GetLastError());
  DWORD expected_pid = 0;
  if (IsCrossDeskServiceAvailable()) {
    // The service validates the sibling package and starts the same helper
    // in this session. Only the pipe GUID crosses IPC; the elevated helper
    // stages the pinned XML itself. Never retry a service rejection via UAC.
    const auto package = Package().u8string();
    std::string channel;
    channel.reserve(38);
    for (int i = 0; i < 38 && token[i] != L'\0'; ++i) {
      channel.push_back(static_cast<char>(token[i]));
    }
    if (!ProvisionMttVddViaService(std::string(package.begin(), package.end()),
            channel, mode.width, mode.height, mode.refresh_hz, error)) return false;
    expected_pid = ProvisionedMttVddHelperPid(channel);
  } else {
    // This runs on the provisioning worker, without holding any input or
    // capture locks. The host continues processing input during consent.
    const auto helper = ExecutableDirectory() / kHelper;
    const std::wstring args = std::wstring(kMttVddHelperArgument,
        kMttVddHelperArgument + sizeof(kMttVddHelperArgument) - 1) + L" " + token;
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    launch.lpVerb = L"runas";
    launch.lpFile = helper.c_str();
    launch.lpParameters = args.c_str();
    launch.nShow = SW_HIDE;
    if (!ShellExecuteExW(&launch)) return Failure(error, GetLastError());
    process_ = launch.hProcess;
    expected_pid = GetProcessId(process_);
  }
  if (!expected_pid) return Failure(error, ERROR_ACCESS_DENIED);
  Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  if (!event.value) return Failure(error, GetLastError());
  OVERLAPPED pending{};
  pending.hEvent = event.value;
  if (!ConnectNamedPipe(pipe_, &pending)) {
    const DWORD code = GetLastError();
    if (code == ERROR_IO_PENDING) {
      DWORD bytes = 0;
      HANDLE waits[] = {event.value, process_};
      if (WaitForMultipleObjects(process_ ? 2 : 1, waits, FALSE, 10000) != WAIT_OBJECT_0) {
        CancelIoEx(pipe_, &pending);
        GetOverlappedResult(pipe_, &pending, &bytes, TRUE);
        return Failure(error, ERROR_TIMEOUT);
      }
      if (!GetOverlappedResult(pipe_, &pending, &bytes, FALSE)) return Failure(error, GetLastError());
    } else if (code != ERROR_PIPE_CONNECTED) return Failure(error, code);
  }
  ULONG pid = 0;
  if (!GetNamedPipeClientProcessId(pipe_, &pid) || pid != expected_pid)
    return Failure(error, ERROR_ACCESS_DENIED);
  return true;
}

bool MttVddDisplay::Command(int slot, Mode mode, std::wstring* device, std::string* error) {
  Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  if (!event.value) return Failure(error, GetLastError());
  const auto deadline = GetTickCount64() + kCommandTimeout;
  CommandData command{slot, mode};
  CommandResult result;
  DWORD bytes = 0, code = 0;
  if (!pipe_deadline_detail::Transfer(pipe_, event.value, true, &command, sizeof(command),
                                     deadline, &bytes, &code) || bytes != sizeof(command) ||
      !pipe_deadline_detail::Transfer(pipe_, event.value, false, &result, sizeof(result),
                                     deadline, &bytes, &code) || bytes != sizeof(result))
    return Failure(error, code ? code : ERROR_INVALID_DATA);
  if (result.error) return Failure(error, result.error);
  if (device) *device = result.device;
  return true;
}

bool MttVddDisplay::Add(Mode mode, std::wstring* device, std::string* error) {
  return AddSlot(active_slot_ == 0 ? 1 : 0, mode, device, error);
}

bool MttVddDisplay::AddSlot(int slot, Mode mode, std::wstring* device, std::string* error) {
  if (pipe_ == INVALID_HANDLE_VALUE && !Start(mode, error)) {
    Close();
    return false;
  }
  if (!Command(slot, mode, device, error)) {
    if (active_slot_ < 0) Close();
    return false;
  }
  previous_slot_ = active_slot_;
  active_slot_ = slot;
  return true;
}

bool MttVddDisplay::RetirePrevious(std::string* error) {
  if (previous_slot_ < 0) return true;
  if (!Command(previous_slot_, {}, nullptr, error)) return false;
  previous_slot_ = -1;
  return true;
}

void MttVddDisplay::Close() {
  if (pipe_ != INVALID_HANDLE_VALUE) {
    CloseHandle(pipe_);
    pipe_ = INVALID_HANDLE_VALUE;
  }
  if (process_) {
    WaitForSingleObject(process_, 5000);
    CloseHandle(process_);
    process_ = nullptr;
  }
  active_slot_ = previous_slot_ = -1;
}

bool SessionVirtualDisplayWin::IsSupported() {
  return MttVddDisplay::Available();
}

bool SessionVirtualDisplayWin::Create(std::string* out_display_device,
                                      std::string* out_display_key,
                                      std::string* out_error, Mode mode) {
  if (out_error) out_error->clear();
  if (!super_screen_policy::ValidSessionTiming(mode)) {
    if (out_error) *out_error = "session_virtual_invalid_mode";
    return false;
  }
  if (!IsSupported()) {
    if (out_error) *out_error = "session_virtual_driver_unavailable";
    return false;
  }
  int chosen_slot = -1;
  for (int s = kFirstSessionSlot; s < kFirstSessionSlot + kMaxSessionSlots; ++s) {
    const bool in_use = std::any_of(entries_.begin(), entries_.end(),
                                    [s](const Entry& e) { return e.slot == s; });
    if (!in_use) {
      chosen_slot = s;
      break;
    }
  }
  if (chosen_slot < 0) {
    if (out_error) *out_error = "session_virtual_limit_reached";
    return false;
  }
  std::vector<DesktopSource> desktop;
  POINTL origin{};
  if (!ReadDesktopLayout(&desktop, &origin)) {
    if (out_error) *out_error = "session_virtual_desktop_unavailable";
    return false;
  }
  DesktopSource session{{}, origin, static_cast<DWORD>(mode.width),
                        static_cast<DWORD>(mode.height), false};
  auto siblings = SnapshotSiblings(desktop, entries_);
  if (siblings.size() != entries_.size()) {
    if (out_error) *out_error = "session_virtual_topology_changing";
    return false;
  }
  if (!display_.AddSlot(chosen_slot, mode, &session.name, out_error)) {
    ReconcileSessionModes(siblings);
    return false;
  }
  std::string new_key;
  bool attached = ExtendSessionDisplay(desktop, session, static_cast<DWORD>(mode.refresh_hz),
                                       &new_key, out_error);
  if (attached) {
    session.key = new_key;
    siblings.push_back(session);
    attached = ReconcileSessionModes(siblings);
    siblings.pop_back();
    if (!attached && out_error) *out_error = "session_virtual_timing_unstable";
  }
  if (!attached) {
    std::string ignore_err;
    if (entries_.empty()) {
      display_.Close();
    } else {
      display_.Command(chosen_slot, Mode{}, nullptr, &ignore_err);
      ReconcileSessionModes(siblings);
    }
    return false;
  }
  entries_.push_back({chosen_slot, session.name, new_key});
  if (out_display_device) *out_display_device = WideToUtf8(session.name);
  if (out_display_key) *out_display_key = new_key;
  return true;
}

bool SessionVirtualDisplayWin::ReleaseKey(const std::string& display_key,
                                          std::string* out_error) {
  if (out_error) out_error->clear();
  if (display_key.empty()) return Release(out_error);
  auto it = std::find_if(entries_.begin(), entries_.end(),
                         [&](const Entry& e) { return e.key == display_key; });
  if (it == entries_.end()) return true;
  const Entry target = *it;
  std::vector<DesktopSource> desktop;
  POINTL origin{};
  if (entries_.size() > 1) ReadDesktopLayout(&desktop, &origin);
  const auto siblings = SnapshotSiblings(desktop, entries_, target.slot);
  if (entries_.size() == 1) {
    display_.Close();
  } else {
    std::string cmd_err;
    if (!display_.Command(target.slot, Mode{}, nullptr, &cmd_err)) {
      if (out_error) *out_error = cmd_err;
      return false;
    }
  }
  const auto removed = [&] {
    if (!IsAnyVirtualDisplayDevice(target.device)) return true;
    std::string current;
    return WindowsResolutionDeviceKey(target.device, current) && current != target.key;
  };
  if (!WaitForDisplayReadiness(5000, removed, [] { return false; },
          [] { return GetTickCount64(); }, [](DWORD ms) { Sleep(ms); })) {
    if (out_error) *out_error = "session_virtual_removal_pending";
    return false;
  }
  entries_.erase(it);
  // The removed lease is gone even if a sibling was unplugged concurrently.
  if ((!ReconcileSessionModes(siblings) || siblings.size() != entries_.size()) && out_error)
    *out_error = "session_virtual_sibling_timing_unstable";
  return true;
}

bool SessionVirtualDisplayWin::Release(std::string* out_error) {
  if (out_error) out_error->clear();
  if (entries_.empty()) return true;
  const auto snapshot = entries_;
  // Dropping our private helper pipe closes all HSWDEVICEs owned by this helper.
  display_.Close();
  const auto all_removed = [&] {
    for (const auto& entry : snapshot) {
      if (!IsAnyVirtualDisplayDevice(entry.device)) continue;
      std::string current;
      if (!WindowsResolutionDeviceKey(entry.device, current) || current == entry.key) {
        return false;
      }
    }
    return true;
  };
  if (!WaitForDisplayReadiness(5000, all_removed, [] { return false; },
          [] { return GetTickCount64(); }, [](DWORD ms) { Sleep(ms); })) {
    if (out_error) *out_error = "session_virtual_removal_pending";
    return false;
  }
  entries_.clear();
  return true;
}

}  // namespace crossdesk

#include "super_screen_manager.h"

#include <Windows.h>
#include <SetupAPI.h>
#include <objbase.h>
#include <winioctl.h>

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <cwchar>
#include <exception>
#include <iterator>
#include <limits>
#include <memory>
#include <system_error>
#include <utility>

#include "display_readiness_poll.h"
#include "rd_log.h"
#include "usbmmidd_virtual_display.h"

namespace crossdesk {
namespace {

using super_screen_policy::Mode;
using super_screen_policy::RecoveryRecord;
constexpr uint64_t kCaptureTimeoutMs = 8000;
constexpr char kDriverMissing[] = "super_screen_driver_missing";
constexpr char kVirtualFailed[] = "super_screen_virtual_display_failed";
constexpr char kTopologyFailed[] = "super_screen_topology_switch_failed";
constexpr char kRestoreFailed[] = "super_screen_restore_failed";
constexpr char kCancelled[] = "super_screen_cancelled";
constexpr char kBusy[] = "super_screen_busy";
constexpr char kSudoVda[] = "sudovda";
constexpr char kMttVdd[] = "mttvdd";
constexpr char kUsbmmidd[] = "usbmmidd";

bool Fail(std::string* error, std::string message) {
  if (error) *error = std::move(message);
  return false;
}

std::string Ascii(const std::wstring& value) {
  // GDI source names (\\.\DISPLAYn) and GUIDs are always ASCII.
  std::string result;
  result.reserve(value.size());
  for (wchar_t c : value) result.push_back(static_cast<char>(c));
  return result;
}

bool CurrentMode(const std::wstring& device, Mode expected) {
  DEVMODEW current{};
  current.dmSize = sizeof(current);
  return EnumDisplaySettingsExW(device.c_str(), ENUM_CURRENT_SETTINGS, &current, 0) &&
         current.dmPelsWidth == static_cast<DWORD>(expected.width) &&
         current.dmPelsHeight == static_cast<DWORD>(expected.height) &&
         current.dmDisplayFrequency == static_cast<DWORD>(expected.refresh_hz);
}

// SudoVDA's published v0.2 device interface. Refresh is in millihertz.
// https://github.com/ClassicOldSong/Apollo/blob/master/third-party/sudovda/sudovda-ioctl.h
constexpr GUID kSudoInterface{0xe5bcc234, 0x1e0c, 0x418a,
    {0xa0, 0xd4, 0xef, 0x8b, 0x75, 0x01, 0x41, 0x4d}};
constexpr DWORD SudoControl(DWORD function) {
  return CTL_CODE(FILE_DEVICE_UNKNOWN, function, METHOD_BUFFERED, FILE_ANY_ACCESS);
}
struct SudoAdd {
  UINT width, height, millihertz;
  GUID id;
  char name[14], serial[14];
};
struct SudoTarget {
  LUID adapter;
  UINT id;
};
static_assert(sizeof(SudoAdd) == 56 && sizeof(SudoTarget) == 12);

HANDLE OpenSudoVda() {
  HDEVINFO devices = SetupDiGetClassDevsW(&kSudoInterface, nullptr, nullptr,
      DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
  if (devices == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
  const std::unique_ptr<void, decltype(&SetupDiDestroyDeviceInfoList)>
      close_devices(devices, &SetupDiDestroyDeviceInfoList);
  SP_DEVICE_INTERFACE_DATA interface_data{};
  interface_data.cbSize = sizeof(interface_data);
  for (DWORD index = 0; SetupDiEnumDeviceInterfaces(devices, nullptr,
           &kSudoInterface, index, &interface_data); ++index) {
    DWORD bytes = 0;
    SetupDiGetDeviceInterfaceDetailW(devices, &interface_data, nullptr, 0,
                                     &bytes, nullptr);
    if (bytes < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
    std::unique_ptr<BYTE[]> storage(new BYTE[bytes]);
    auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.get());
    detail->cbSize = sizeof(*detail);
    if (!SetupDiGetDeviceInterfaceDetailW(devices, &interface_data, detail,
                                         bytes, nullptr, nullptr)) continue;
    HANDLE handle = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) continue;
    BYTE version[4]{};
    DWORD received = 0;
    if (DeviceIoControl(handle, SudoControl(0x8ff), nullptr, 0, version,
                        sizeof(version), &received, nullptr) &&
        received == sizeof(version) && version[0] == 0 && version[1] >= 2)
      return handle;
    CloseHandle(handle);
  }
  return INVALID_HANDLE_VALUE;
}

bool SudoAvailable() {
  HANDLE handle = OpenSudoVda();
  if (handle == INVALID_HANDLE_VALUE) return false;
  CloseHandle(handle);
  return true;
}

bool PingSudoVda(HANDLE handle, uint64_t interval, uint64_t* next) {
  const auto now = GetTickCount64();
  if (interval == 0 || now < *next) return true;
  DWORD received = 0;
  if (!DeviceIoControl(handle, SudoControl(0x888), nullptr, 0, nullptr, 0,
                       &received, nullptr)) return false;
  *next = now + interval;
  return true;
}

}  // namespace

SuperScreenManager::~SuperScreenManager() {
  Shutdown({});
}

void SuperScreenManager::SetRecoveryPath(std::filesystem::path path) {
  std::lock_guard lock(mutex_);
  if (phase_ == Phase::idle) recovery_path_ = std::move(path);
}

bool SuperScreenManager::Recover(std::string* error) {
  std::lock_guard lock(mutex_);
  // Only controller disconnect can retain a virtual-only desktop. Startup
  // recovery and explicit shutdown always restore the journaled topology.
  if (worker_running_ || (phase_ != Phase::idle && phase_ != Phase::failed))
    return Fail(error, kBusy);
  if (recovery_path_.empty()) return Fail(error, "super_screen_recovery_path_missing");
  std::error_code ec;
  const bool present = std::filesystem::exists(recovery_path_, ec);
  if (ec || (present &&
      (!LoadSuperScreenRecovery(recovery_path_, &recovery_record_, error) ||
       !ParseRecoveryRecord(recovery_record_, &original_topology_, error) ||
       !RestoreAndRelease(false, error)))) {
    if (ec) Fail(error, "super_screen_recovery_record_unavailable");
    // Do not replace an unreadable or unresolved backup on the next request.
    phase_ = Phase::failed;
    rollback_error_ = kRestoreFailed;
    supported_ = false;
    return false;
  }
  phase_ = Phase::idle;
  rollback_error_.clear();
  supported_ = !GetSystemMetrics(SM_REMOTESESSION) && HasActivePhysicalDisplay() &&
      (MttVddDisplay::Available() || LocateUsbmmiddPackage().Available() ||
       FindExistingVirtualDisplay(nullptr) || SudoAvailable());
  return true;
}

bool SuperScreenManager::Supported() const {
  std::lock_guard lock(mutex_);
  return supported_;
}

void SuperScreenManager::Request(std::string remote_id,
                                 const SuperScreenCommand& command) {
  std::lock_guard lock(mutex_);
  requests_.push_back({std::move(remote_id), command});
}

bool SuperScreenManager::SetKeepOnDisconnect(const std::string& remote_id, bool keep) {
  std::lock_guard lock(mutex_);
  return phase_ == Phase::active && !cancel_requested_ && owner_.SetKeep(remote_id, keep);
}

void SuperScreenManager::OnOwnerDisconnected(const std::string& remote_id) {
  std::lock_guard lock(mutex_);
  if (owner_.id.empty() || owner_.id != remote_id) return;
  if (phase_ == Phase::active && owner_.Detach(remote_id)) {
    cancel_requested_ = false;
    return;
  }
  // Do not lose a real disconnect to a fast reconnect under the same ID.
  cancel_requested_ = true;
}

bool SuperScreenManager::NeedsOwner() const {
  std::lock_guard lock(mutex_);
  return phase_ == Phase::active && owner_.id.empty();
}

bool SuperScreenManager::Adopt(const std::string& remote_id) {
  std::lock_guard lock(mutex_);
  if (phase_ != Phase::active || !owner_.id.empty() || !owner_.Claim(remote_id)) return false;
  // A zero-ID snapshot cannot supersede an in-flight controller request.
  SuperScreenCommand snapshot;
  snapshot.enabled = snapshot.accepted = true;
  snapshot.width = snapshot.applied_width = applied_mode_.width;
  snapshot.height = snapshot.applied_height = applied_mode_.height;
  snapshot.fps = snapshot.applied_fps = applied_mode_.refresh_hz;
  snapshot.driver = driver_;
  completions_.push_back({remote_id, std::move(snapshot)});
  return true;
}

std::vector<SuperScreenManager::Completion> SuperScreenManager::TakeCompletions() {
  std::lock_guard lock(mutex_);
  std::vector<Completion> results;
  results.reserve(completions_.size());
  while (!completions_.empty()) {
    results.push_back(std::move(completions_.front()));
    completions_.pop_front();
  }
  return results;
}

SuperScreenManager::Status SuperScreenManager::GetStatus() const {
  std::lock_guard lock(mutex_);
  Status status;
  status.supported = supported_;
  status.enabled = phase_ == Phase::active;
  status.recovery_pending = phase_ == Phase::failed && !original_topology_.paths.empty();
  status.pending = !requests_.empty() ||
      (phase_ != Phase::idle && phase_ != Phase::active && phase_ != Phase::failed);
  // The provisioning worker exclusively owns the device and mode until joined.
  if (phase_ != Phase::provisioning) {
    status.driver = driver_;
    status.width = applied_mode_.width;
    status.height = applied_mode_.height;
    status.fps = applied_mode_.refresh_hz;
  }
  status.error = rollback_error_;
  return status;
}

// The device thread drives phases and capture hooks. Only the worker runs CCD,
// driver and journal operations. Its results become visible after join().
bool SuperScreenManager::LaunchWorker(std::function<void()> work) {
  worker_error_.clear();
  worker_done_ = false;
  try {
    worker_ = std::thread([this, work = std::move(work)] {
      try {
        work();
      } catch (const std::exception& ex) {
        LOG_ERROR("Super Screen worker failed: {}", ex.what());
        SetWorkerResult("super_screen_worker_failed");
      }
    });
    worker_running_ = true;
    return true;
  } catch (const std::system_error& ex) {
    LOG_ERROR("Super Screen could not start a worker: {}", ex.what());
    worker_error_ = "super_screen_worker_start_failed";
    worker_done_ = false;
    return false;
  }
}

void SuperScreenManager::SetWorkerResult(std::string error) {
  std::lock_guard lock(mutex_);
  worker_error_ = std::move(error);
  worker_done_ = true;
}

void SuperScreenManager::JoinFinishedWorker() {
  if (!worker_done_) return;
  if (worker_.joinable()) worker_.join();
  worker_done_ = worker_running_ = false;
}

std::optional<std::wstring> SuperScreenManager::FindExistingVirtualDisplay(
    std::string* driver) const {
  constexpr const char* kPriority[] = {kMttVdd, kSudoVda, "parsec", kUsbmmidd};
  std::array<std::optional<std::wstring>, std::size(kPriority)> found;
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW adapter{};
    adapter.cb = sizeof(adapter);
    if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) break;
    const char* name = KnownVirtualDisplayDriver(adapter);
    const auto priority = std::find_if(std::begin(kPriority), std::end(kPriority),
        [&](const char* candidate) {
          return name && std::string_view(candidate) == name;
        });
    if (priority == std::end(kPriority)) continue;
    auto& device = found[static_cast<size_t>(priority - std::begin(kPriority))];
    if (!device && (adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP ||
                    HasConnectedDisplayMonitor(adapter.DeviceName)))
      device = adapter.DeviceName;
  }
  for (size_t index = 0; index < found.size(); ++index) {
    if (!found[index]) continue;
    if (driver) *driver = kPriority[index];
    return std::move(found[index]);
  }
  return std::nullopt;
}

bool SuperScreenManager::AddSudoVdaDisplay(const Mode& requested,
                                            std::wstring* device,
                                            std::string* guid,
                                            std::string* error) {
  GUID id{};
  wchar_t text[39]{};
  if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, text, 39))
    return Fail(error, "super_screen_sudovda_guid_failed");
  *guid = Ascii(text);
  UINT watchdog[2]{};
  DWORD received = 0;
  if (!DeviceIoControl(sudo_vda_handle_, SudoControl(0x803), nullptr, 0,
                       watchdog, sizeof(watchdog), &received, nullptr) ||
      received != sizeof(watchdog))
    return Fail(error, "super_screen_sudovda_watchdog_failed");
  sudo_vda_ping_interval_ms_ = static_cast<uint64_t>(watchdog[0]) * 1000 / 3;
  sudo_vda_next_ping_ = 0;
  // The GUID is our removal token even if Windows never publishes a source.
  // Never journal a borrowed adapter's DISPLAYn as an owned removal token.
  if (recovery_record_.virtual_device_owned)
    recovery_record_.previous_driver_id = recovery_record_.driver_id;
  recovery_record_.driver_id = *guid;
  recovery_record_.virtual_device_owned = true;
  if (!SaveSuperScreenRecovery(recovery_path_, recovery_record_, error)) return false;
  SudoAdd input{static_cast<UINT>(requested.width), static_cast<UINT>(requested.height),
                static_cast<UINT>(requested.refresh_hz) * 1000u, id,
                "Farlink", "SuperScreen"};
  SudoTarget target{};
  if (!DeviceIoControl(sudo_vda_handle_, SudoControl(0x800), &input, sizeof(input),
                       &target, sizeof(target), &received, nullptr)) {
    const DWORD code = GetLastError();
    recovery_record_.driver_id = std::move(recovery_record_.previous_driver_id);
    recovery_record_.previous_driver_id.clear();
    recovery_record_.virtual_device_owned = !recovery_record_.driver_id.empty();
    const bool journaled = SaveSuperScreenRecovery(recovery_path_, recovery_record_, error);
    if (!journaled) return false;
    return Fail(error, code == ERROR_ACCESS_DENIED ? "super_screen_elevation_required"
        : "super_screen_sudovda_add_failed:" + std::to_string(code));
  }
  virtual_device_owned_ = true;
  if (received != sizeof(target)) return Fail(error, "super_screen_sudovda_target_invalid");
  const bool ready = WaitForDisplayReadiness(5000,
      [&] {
        return ResolveVirtualDisplaySource([&](const auto& output) {
          return output.id == target.id && output.adapterId.HighPart == target.adapter.HighPart &&
                 output.adapterId.LowPart == target.adapter.LowPart;
        }, requested, device);
      },
      [this] {
        std::lock_guard lock(mutex_);
        return cancel_requested_ || !PingSudoVda(sudo_vda_handle_,
            sudo_vda_ping_interval_ms_, &sudo_vda_next_ping_);
      }, [] { return GetTickCount64(); }, [](uint32_t delay) { Sleep(delay); });
  return ready || Fail(error, "super_screen_sudovda_target_missing");
}

bool SuperScreenManager::RemoveSudoVdaDisplay(const std::string& guid,
                                               std::string* error) {
  GUID id{};
  if (guid.size() != 38 || guid.front() != '{' || guid.back() != '}' ||
      FAILED(IIDFromString(std::wstring(guid.begin(), guid.end()).c_str(), &id)))
    return Fail(error, "super_screen_sudovda_guid_invalid");
  if (sudo_vda_handle_ == INVALID_HANDLE_VALUE) sudo_vda_handle_ = OpenSudoVda();
  if (sudo_vda_handle_ == INVALID_HANDLE_VALUE)
    return Fail(error, "super_screen_sudovda_unavailable");
  DWORD received = 0;
  if (DeviceIoControl(sudo_vda_handle_, SudoControl(0x801), &id, sizeof(id),
                      nullptr, 0, &received, nullptr)) return true;
  const DWORD code = GetLastError();
  // The driver's watchdog can already have removed our target after a crash.
  return code == ERROR_NOT_FOUND || code == ERROR_FILE_NOT_FOUND ||
         code == ERROR_DEVICE_NOT_CONNECTED ||
         Fail(error, "super_screen_sudovda_remove_failed:" + std::to_string(code));
}

bool SuperScreenManager::ApplyDisplayMode(const std::wstring& device,
                                           Mode requested, Mode* applied,
                                           std::string* error) {
  // Recheck identity before changing a GDI source. Windows can renumber it
  // during hotplug, and a stale DISPLAYn must never resize a physical screen.
  bool attached = false;
  bool found = false;
  for (DWORD index = 0;; ++index) {
    DISPLAY_DEVICEW adapter{};
    adapter.cb = sizeof(adapter);
    if (!EnumDisplayDevicesW(nullptr, index, &adapter, 0)) break;
    if (_wcsicmp(adapter.DeviceName, device.c_str()) != 0) continue;
    const char* name = KnownVirtualDisplayDriver(adapter);
    found = name && driver_ == name;
    attached = (adapter.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0;
    break;
  }
  if (!found) return Fail(error, "super_screen_virtual_display_unavailable");
  if (!attached) {
    // A zero-sized DEVMODE with DM_POSITION detaches an output. Pick an
    // enumerated driver mode before explicitly attaching the output instead.
    Mode chosen;
    if (!super_screen_policy::ChooseMode(EnumerateVirtualDisplayModes(device), requested, &chosen))
      return Fail(error, "virtual_display_no_modes");
    if ((driver_ == kMttVdd || driver_ == kSudoVda) && !(chosen == requested))
      return Fail(error, "virtual_display_requested_timing_unavailable");
    DEVMODEW position{};
    position.dmSize = sizeof(position);
    position.dmFields = DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT |
                        DM_BITSPERPEL | DM_DISPLAYFREQUENCY;
    // The live desktop during handoff is the previous virtual raster. Its
    // right edge can differ from that of the saved physical desktop.
    DisplayTopologySnapshot live;
    if (!QueryActiveDisplayTopology(&live, error)) return false;
    int64_t right = 0;
    for (const auto& mode : live.modes) {
      if (mode.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) continue;
      const auto& source = mode.sourceMode;
      const int64_t edge = static_cast<int64_t>(source.position.x) + source.width;
      if (edge > right) {
        right = edge;
        position.dmPosition.y = source.position.y;
      }
    }
    if (right > (std::numeric_limits<LONG>::max)())
      return Fail(error, "super_screen_topology_position_overflow");
    position.dmPosition.x = static_cast<LONG>(right);
    position.dmPelsWidth = static_cast<DWORD>(chosen.width);
    position.dmPelsHeight = static_cast<DWORD>(chosen.height);
    position.dmBitsPerPel = 32;
    position.dmDisplayFrequency = static_cast<DWORD>(chosen.refresh_hz);
    LONG rc = ChangeDisplaySettingsExW(device.c_str(), &position, nullptr,
                                       CDS_TEST, nullptr);
    if (rc == DISP_CHANGE_SUCCESSFUL)
      rc = ChangeDisplaySettingsExW(device.c_str(), &position, nullptr, 0, nullptr);
    if (rc != DISP_CHANGE_SUCCESSFUL)
      return Fail(error, "super_screen_virtual_attach_failed:" + std::to_string(rc));
  }
  return ApplyVirtualDisplayMode(device, requested, applied, error,
                                 driver_ == kMttVdd || driver_ == kSudoVda);
}

void SuperScreenManager::StartEnable(const PendingRequest& request) {
  const bool reconfigure = phase_ == Phase::active;
  phase_ = Phase::provisioning;
  in_flight_ = request;
  owner_.Claim(request.remote_id);
  owner_.keep_on_disconnect = request.command.keep_on_disconnect;
  requested_mode_ = {request.command.width, request.command.height, request.command.fps};
  cancel_requested_ = physical_capture_selected_ = false;
  fallback_needs_elevation_ = false;
  rollback_error_.clear();
  usbmmidd_.PrepareAcquire();
  LaunchWorker([this, reconfigure] {
    std::string error;
    if (!reconfigure) {
      // Never overwrite the desktop snapshot when the owner changes FPS.
      DisplayTopologySnapshot original;
      if (!QueryActiveDisplayTopology(&original, &error) || !HasActivePhysicalDisplay())
        return SetWorkerResult(error.empty() ? "super_screen_physical_display_missing" : error);
      std::string existing_driver;
      auto existing = FindExistingVirtualDisplay(&existing_driver);
      // Reuse a virtual source only when the requested timing is present.
      // An already attached 60 Hz usbmmidd must not mask either dynamic IDD.
      const bool reuse = existing && (existing_driver == kMttVdd || existing_driver == kSudoVda) &&
          super_screen_policy::SupportsMode(EnumerateVirtualDisplayModes(*existing),
                                            requested_mode_);
      if (!reuse) sudo_vda_handle_ = OpenSudoVda();
      driver_ = reuse ? existing_driver :
          (sudo_vda_handle_ != INVALID_HANDLE_VALUE ? kSudoVda : kMttVdd);
      auto record = MakeRecoveryRecord(original, driver_, {}, requested_mode_, false);
      if (!SaveSuperScreenRecovery(recovery_path_, record, &error))
        return SetWorkerResult(std::move(error));
      original_topology_ = std::move(original);
      recovery_record_ = std::move(record);
      if (reuse) {
        display_device_ = std::move(*existing);
        driver_id_ = Ascii(display_device_);
      } else if (driver_ == kSudoVda &&
                 !AddSudoVdaDisplay(requested_mode_, &display_device_, &driver_id_, &error)) {
        // A target already created must go through journaled rollback. A
        // rejected add (e.g. incompatible existing installation) may fall back.
        if (recovery_record_.virtual_device_owned) return SetWorkerResult(std::move(error));
        LOG_WARN("Super Screen: SudoVDA unavailable: {}", error);
        CloseHandle(sudo_vda_handle_);
        sudo_vda_handle_ = INVALID_HANDLE_VALUE;
        sudo_vda_ping_interval_ms_ = sudo_vda_next_ping_ = 0;
        recovery_record_.driver = driver_ = kMttVdd;
        error.clear();
        if (!SaveSuperScreenRecovery(recovery_path_, recovery_record_, &error))
          return SetWorkerResult(std::move(error));
      }
      if (!reuse && driver_ == kMttVdd) {
        if (MttVddDisplay::Available() && mttvdd_.Add(requested_mode_, &display_device_, &error)) {
          virtual_device_owned_ = true;
          driver_id_ = Ascii(display_device_);
        } else {
          if (!error.empty()) LOG_WARN("Super Screen: MttVDD unavailable: {}", error);
          fallback_needs_elevation_ = super_screen_policy::RequiresElevation(error);
          // Prefer an existing usable fallback to installing another adapter.
          if (existing && (existing_driver == kUsbmmidd || existing_driver == "parsec")) {
            driver_ = existing_driver;
            display_device_ = std::move(*existing);
            driver_id_ = Ascii(display_device_);
          } else {
            if (!LocateUsbmmiddPackage().Available())
              return SetWorkerResult(error.empty() ? kDriverMissing : error);
            driver_ = kUsbmmidd;
          }
          error.clear();
          recovery_record_.driver = driver_;
          if (!SaveSuperScreenRecovery(recovery_path_, recovery_record_, &error))
            return SetWorkerResult(std::move(error));
        }
      }
      if (driver_ == kUsbmmidd && display_device_.empty()) {
        // ProvisionUsbmmiddDisplay registers the custom raster before plug,
        // in the correct token (the session helper for an unelevated host).
        const auto before_plug = [this](bool helper, std::string* failure) {
          driver_settings_backup_ = BackupUsbmmiddModeRegistry();
          if (driver_settings_backup_.empty() || driver_settings_backup_.size() > 4 * 1024 * 1024)
            return Fail(failure, "super_screen_driver_settings_backup_failed");
          recovery_record_.driver_settings_backup = driver_settings_backup_;
          recovery_record_.virtual_device_owned = true;
          recovery_record_.helper_owned = helper;
          recovery_record_.virtual_count = 1;
          return SaveSuperScreenRecovery(recovery_path_, recovery_record_, failure);
        };
        const bool acquired = usbmmidd_.Acquire({requested_mode_.width,
            requested_mode_.height, requested_mode_.refresh_hz}, &error, before_plug);
        recovery_record_.virtual_count = usbmmidd_.owned_count();
        recovery_record_.helper_owned = usbmmidd_.via_helper();
        virtual_device_owned_ = recovery_record_.virtual_count > 0;
        recovery_record_.virtual_device_owned = virtual_device_owned_;
        if (!acquired) return SetWorkerResult(error.empty() ? kVirtualFailed : error);
        display_device_ = FindUsbmmiddDisplayDeviceName();
        driver_id_ = Ascii(display_device_);
        // The plug operation restores its temporary settings. Do not replace
        // later edits to the registry when the session eventually closes.
        recovery_record_.driver_settings_backup.clear();
        driver_settings_backup_.clear();
      }
    } else if ((driver_ == kSudoVda || driver_ == kMttVdd) &&
               !super_screen_policy::SupportsMode(EnumerateVirtualDisplayModes(display_device_),
                                                 requested_mode_)) {
      // These drivers load their advertised modes on target arrival. Keep the
      // old display alive and captured until we have a frame from the new one.
      std::wstring replacement;
      std::string token;
      if (driver_ == kSudoVda) {
        if (sudo_vda_handle_ == INVALID_HANDLE_VALUE) sudo_vda_handle_ = OpenSudoVda();
        if (sudo_vda_handle_ == INVALID_HANDLE_VALUE ||
            !AddSudoVdaDisplay(requested_mode_, &replacement, &token, &error))
          return SetWorkerResult(error.empty() ? kVirtualFailed : error);
      } else {
        if (!mttvdd_.Add(requested_mode_, &replacement, &error))
          return SetWorkerResult(std::move(error));
        token = Ascii(replacement);
      }
      display_device_ = std::move(replacement);
      driver_id_ = std::move(token);
      virtual_device_owned_ = true;
    }
    {
      std::unique_lock lock(mutex_);
      if (cancel_requested_) {
        lock.unlock();
        return SetWorkerResult(kCancelled);
      }
    }
    // On Windows 11, plugging in MttVDD can immediately switch CCD into
    // virtual-only mode (turning off the physical monitor before
    // ConfigureVirtualPrimaryDisplay runs). Do not treat an already-disabled
    // physical monitor as a provisioning failure since original_topology_ is
    // already backed up and virtual-only is the target state (05-06).
    if (!ApplyDisplayMode(display_device_, requested_mode_, &applied_mode_, &error) ||
        !ConfigureVirtualPrimaryDisplay(display_device_, applied_mode_, &virtual_topology_, &error) ||
        !CurrentMode(display_device_, applied_mode_))
      return SetWorkerResult(error.empty() ? kVirtualFailed : error);
    recovery_record_.driver_id = driver_id_;
    recovery_record_.display_device = Ascii(display_device_);
    recovery_record_.applied = applied_mode_;
    recovery_record_.virtual_device_owned = virtual_device_owned_;
    if (!SaveSuperScreenRecovery(recovery_path_, recovery_record_, &error))
      return SetWorkerResult(std::move(error));
    SetWorkerResult({});
  });
}

bool SuperScreenManager::RestoreAndRelease(bool restoring_capture, std::string* error) {
  // No worker modified the desktop if it failed before the initial save.
  if (original_topology_.paths.empty()) return true;
  if (!RestorePhysicalDisplayTopology(original_topology_, error)) return false;
  if (!HasActivePhysicalDisplay()) return Fail(error, kRestoreFailed);
  // Capture can only be restarted on the device thread between these steps.
  return restoring_capture || ReleaseOwnedVirtualDisplay(recovery_record_, error);
}

bool SuperScreenManager::ReleaseOwnedVirtualDisplay(const RecoveryRecord& record,
                                                     std::string* error) {
  if (!HasActivePhysicalDisplay()) return Fail(error, kRestoreFailed);
  if (record.driver == kUsbmmidd) {
    if (usbmmidd_.NeedsRelease()) {
      if (!usbmmidd_.Release(error)) return false;
    } else if (record.virtual_device_owned) {
      // Fresh process: the provisioner's in-memory ownership was lost.
      if (record.helper_owned) {
        if (!ReleaseSessionHelperOwnedUsbmmiddDisplays(error)) return false;
      } else if (!ReleaseUsbmmiddDisplays(record.virtual_count, error)) {
        return false;
      }
    }
    recovery_record_.virtual_device_owned = false;
    if (!record.driver_settings_backup.empty() &&
        BackupUsbmmiddModeRegistry() != record.driver_settings_backup &&
        !RestoreUsbmmiddModeRegistry(record.driver_settings_backup, error)) return false;
  } else if (record.driver == kMttVdd) {
    // Software devices are scoped to the helper's pipe. An old process's
    // slots have already been released on crash. Never remove third-party IDs.
    mttvdd_.Close();
    recovery_record_.virtual_device_owned = false;
  } else if (record.virtual_device_owned) {
    if (record.driver != kSudoVda) return Fail(error, "super_screen_unknown_owner");
    if (!RemoveSudoVdaDisplay(record.driver_id, error)) return false;
    if (!record.previous_driver_id.empty() &&
        !RemoveSudoVdaDisplay(record.previous_driver_id, error)) return false;
    recovery_record_.virtual_device_owned = false;
  }
  if (!HasActivePhysicalDisplay()) return Fail(error, kRestoreFailed);
  if (sudo_vda_handle_ != INVALID_HANDLE_VALUE) {
    CloseHandle(sudo_vda_handle_);
    sudo_vda_handle_ = INVALID_HANDLE_VALUE;
    sudo_vda_ping_interval_ms_ = sudo_vda_next_ping_ = 0;
  }
  DeleteSuperScreenRecovery(recovery_path_);
  std::error_code ec;
  if (std::filesystem::exists(recovery_path_, ec) || ec)
    return Fail(error, "super_screen_recovery_delete_failed");
  original_topology_ = {};
  recovery_record_ = {};
  return true;
}

void SuperScreenManager::StartDisable(const PendingRequest& request) {
  disable_request_ = request;
  phase_ = Phase::restoring_topology;
  LaunchWorker([this] {
    std::string error;
    if (!RestoreAndRelease(true, &error) && error.empty()) error = kRestoreFailed;
    SetWorkerResult(std::move(error));
  });
}

void SuperScreenManager::StartRollback(std::string error, bool restore_capture) {
  LOG_WARN("Super Screen rolling back: {}", error);
  rollback_error_ = std::move(error);
  phase_ = Phase::rolling_back;
  virtual_capture_selected_ = restore_capture;
  LaunchWorker([this, restore_capture] {
    std::string failure;
    if (!RestoreAndRelease(restore_capture, &failure) && failure.empty())
      failure = kRestoreFailed;
    SetWorkerResult(std::move(failure));
  });
}

void SuperScreenManager::Complete(const PendingRequest& request, bool accepted,
                                  std::string error) {
  if (!request.command.request_id) return;
  completions_.push_back({request.remote_id, request.command});
  auto& reply = completions_.back().command;
  reply.accepted = accepted;
  reply.error = std::move(error);
  if (accepted && reply.enabled) {
    reply.driver = driver_;
    reply.applied_width = applied_mode_.width;
    reply.applied_height = applied_mode_.height;
    reply.applied_fps = applied_mode_.refresh_hz;
  }
}

void SuperScreenManager::FinishEnable() {
  phase_ = Phase::active;
  active_health_failures_ = 0;
  phase_started_tick_ = GetTickCount64();
  Complete(in_flight_, true);
  in_flight_ = {};
}

void SuperScreenManager::FinishDisable() {
  Complete(disable_request_, true);
  if (sudo_vda_handle_ != INVALID_HANDLE_VALUE) {
    CloseHandle(sudo_vda_handle_);
    sudo_vda_handle_ = INVALID_HANDLE_VALUE;
    sudo_vda_ping_interval_ms_ = sudo_vda_next_ping_ = 0;
  }
  phase_ = Phase::idle;
  owner_ = {};
  in_flight_ = disable_request_ = {};
  virtual_capture_selected_ = physical_capture_selected_ = false;
  cancel_requested_ = virtual_device_owned_ = false;
  driver_.clear();
  driver_id_.clear();
  display_device_.clear();
  driver_settings_backup_.clear();
  applied_mode_ = requested_mode_ = {};
  virtual_topology_ = {};
  rollback_error_.clear();
}

void SuperScreenManager::FinishRollback() {
  if (!worker_error_.empty()) {
    // Retain both ownership and the journal. A later disable or Shutdown can
    // retry after a physical hotplug or an unavailable interactive desktop.
    LOG_ERROR("Super Screen restoration failed: {}", worker_error_);
    phase_ = Phase::failed;
    rollback_error_ = kRestoreFailed;
    Complete(in_flight_, false, rollback_error_);
    Complete(disable_request_, false, rollback_error_);
    in_flight_ = disable_request_ = {};
    cancel_requested_ = false;
    return;
  }
  auto failure = std::move(rollback_error_);
  Complete(in_flight_, false, failure);
  FinishDisable();
  rollback_error_ = std::move(failure);
}

void SuperScreenManager::Update(
    const std::function<bool(const std::string&)>& owner_active,
    const CaptureHooks& capture) {
  std::unique_lock lock(mutex_);
  JoinFinishedWorker();
  if (phase_ == Phase::idle && requests_.empty()) return;
  // The detached display still needs the same watchdog and topology checks
  // as an attached one. Only the controller liveness test is suspended.
  const auto connected = [&](const std::string& id) {
    lock.unlock();
    const bool result = owner_active(id);
    lock.lock();
    return result;
  };
  while (!requests_.empty()) {
    auto request = std::move(requests_.front());
    requests_.pop_front();
    if (!connected(request.remote_id)) continue;
    if ((!owner_.id.empty() && owner_.id != request.remote_id) ||
        (phase_ == Phase::active && cancel_requested_)) {
      Complete(request, false, kBusy);
    } else if (request.command.enabled) {
      if (phase_ != Phase::idle && phase_ != Phase::active) {
        Complete(request, false, phase_ == Phase::failed ? kRestoreFailed : kBusy);
      } else if (!supported_) {
        Complete(request, false, kDriverMissing);
      } else if (phase_ == Phase::active && applied_mode_ ==
                     Mode{request.command.width, request.command.height, request.command.fps}) {
        owner_.Claim(request.remote_id);
        owner_.keep_on_disconnect = request.command.keep_on_disconnect;
        Complete(request, true);
      } else {
        StartEnable(request);
      }
    } else if (phase_ == Phase::idle) {
      Complete(request, true);
    } else if (phase_ == Phase::failed && original_topology_.paths.empty()) {
      Complete(request, false, kRestoreFailed);
    } else if (phase_ == Phase::active) {
      owner_.Claim(request.remote_id);
      StartDisable(request);
    } else if (phase_ == Phase::failed) {
      owner_.Claim(request.remote_id);
      disable_request_ = request;
      StartRollback(kRestoreFailed, virtual_capture_selected_);
    } else if (disable_request_.command.request_id) {
      Complete(request, false, kBusy);
    } else {
      disable_request_ = std::move(request);
      cancel_requested_ = true;
    }
  }
  if (phase_ == Phase::idle) return;
  // Detach can run on the transport thread while owner_active is unlocked.
  // Pass a stable ID to that callback, not a reference to mutable state.
  const auto owner_id = owner_.id;
  const bool online = !owner_id.empty() && connected(owner_id);
  if (phase_ == Phase::failed) {
    if (!owner_.id.empty() && !online)
      StartRollback(kCancelled, virtual_capture_selected_);
    return;
  }
  const bool enabling = phase_ == Phase::provisioning ||
      phase_ == Phase::capture_virtual_pending || phase_ == Phase::verify_virtual_capture ||
      phase_ == Phase::switching_virtual_only || phase_ == Phase::verify_virtual_only ||
      phase_ == Phase::active;
  if (enabling && !online) {
    if (phase_ == Phase::active) owner_.Detach(owner_id);
    if (phase_ != Phase::active || !owner_.id.empty()) cancel_requested_ = true;
  }
  if (worker_running_) {
    if (cancel_requested_ && phase_ == Phase::provisioning) usbmmidd_.RequestCancel();
    return;
  }
  if (enabling && cancel_requested_) {
    StartRollback(kCancelled, virtual_capture_selected_);
    return;
  }
  if (enabling && !PingSudoVda(sudo_vda_handle_, sudo_vda_ping_interval_ms_,
                               &sudo_vda_next_ping_)) {
    StartRollback(kVirtualFailed, virtual_capture_selected_);
    return;
  }
  const auto release = [&](bool rollback) {
    phase_ = rollback ? Phase::rollback_release : Phase::releasing_virtual;
    LaunchWorker([this] {
      std::string error;
      if (!ReleaseOwnedVirtualDisplay(recovery_record_, &error) && error.empty())
        error = kRestoreFailed;
      SetWorkerResult(std::move(error));
    });
  };
  switch (phase_) {
    case Phase::provisioning:
      if (!worker_error_.empty()) {
        LOG_WARN("Super Screen provisioning failed: {}", worker_error_);
        StartRollback(super_screen_policy::ProvisioningFailure(
            worker_error_, fallback_needs_elevation_), virtual_capture_selected_);
        return;
      }
      phase_ = Phase::capture_virtual_pending;
      [[fallthrough]];
    case Phase::capture_virtual_pending:
    case Phase::switching_virtual_only: {
      const bool final_topology = phase_ == Phase::switching_virtual_only;
      if (final_topology && !worker_error_.empty()) {
        LOG_WARN("Super Screen topology switch failed: {}", worker_error_);
        StartRollback(kTopologyFailed, true);
        return;
      }
      // Rebind after CCD and retirement of the prior target. This creates a
      // fresh backend generation, so cached or late frames from the extended
      // desktop cannot acknowledge a virtual-only switch at the same size.
      // Start may have stopped the previous source even when it returns false.
      virtual_capture_selected_ = true;
      lock.unlock();
      const bool selected = capture.capture_virtual &&
          capture.capture_virtual(display_device_, applied_mode_);
      lock.lock();
      if (!selected) {
        StartRollback(kVirtualFailed, true);
        return;
      }
      phase_ = final_topology ? Phase::verify_virtual_only : Phase::verify_virtual_capture;
      phase_started_tick_ = GetTickCount64();
      return;
    }
    case Phase::verify_virtual_capture:
    case Phase::verify_virtual_only: {
      lock.unlock();
      const bool captured = capture.captured_current_output && capture.captured_current_output();
      lock.lock();
      if (!captured) {
        if (GetTickCount64() - phase_started_tick_ >= kCaptureTimeoutMs)
          StartRollback(kVirtualFailed, true);
        return;
      }
      if (!connected(owner_id)) {
        StartRollback(kCancelled, true);
        return;
      }
      if (phase_ == Phase::verify_virtual_only) {
        FinishEnable();
        return;
      }
      phase_ = Phase::switching_virtual_only;
      LaunchWorker([this] {
        std::string error;
        if (!IsActivePrimaryDisplay(display_device_) || !CurrentMode(display_device_, applied_mode_))
          return SetWorkerResult(kTopologyFailed);
        if (HasActivePhysicalDisplay()) {
          if (!ConfigureVirtualOnlyTopology(virtual_topology_, &error) ||
              !CurrentMode(display_device_, applied_mode_) || HasActivePhysicalDisplay())
            return SetWorkerResult(error.empty() ? kTopologyFailed : error);
        }
        // At this point capture and CCD both refer to the replacement. The
        // original physical snapshot is unchanged across every reconfiguration.
        if (driver_ == kSudoVda && !recovery_record_.previous_driver_id.empty()) {
          if (!RemoveSudoVdaDisplay(recovery_record_.previous_driver_id, &error))
            return SetWorkerResult(std::move(error));
          recovery_record_.previous_driver_id.clear();
          if (!SaveSuperScreenRecovery(recovery_path_, recovery_record_, &error))
            return SetWorkerResult(std::move(error));
        }
        if (driver_ == kMttVdd && !mttvdd_.RetirePrevious(&error))
          return SetWorkerResult(std::move(error));
        SetWorkerResult({});
      });
      return;
    }
    case Phase::active:
      if (GetTickCount64() - phase_started_tick_ >= 1000) {
        phase_started_tick_ = GetTickCount64();
        if (!IsActivePrimaryDisplay(display_device_) || !CurrentMode(display_device_, applied_mode_)) {
          if (++active_health_failures_ >= 3) {
            active_health_failures_ = 0;
            StartRollback(kVirtualFailed, true);
          }
        } else {
          active_health_failures_ = 0;
        }
      }
      return;
    case Phase::restoring_topology:
    case Phase::rolling_back:
      if (!worker_error_.empty()) {
        FinishRollback();
        return;
      }
      if (phase_ == Phase::rolling_back && !virtual_capture_selected_) {
        // RestoreAndRelease(false) already released all journaled targets.
        FinishRollback();
        return;
      }
      phase_ = phase_ == Phase::rolling_back ? Phase::rollback_capture_pending
                                             : Phase::capture_physical_pending;
      [[fallthrough]];
    case Phase::capture_physical_pending:
    case Phase::rollback_capture_pending: {
      const bool rollback = phase_ == Phase::rollback_capture_pending;
      lock.unlock();
      const bool selected = capture.capture_physical && capture.capture_physical();
      lock.lock();
      if (!selected) {
        worker_error_ = "super_screen_physical_capture_failed";
        FinishRollback();
        return;
      }
      physical_capture_selected_ = true;
      virtual_capture_selected_ = false;
      // With no remaining viewer the session manager stops capture on this
      // same tick, so there will be no physical frame to wait for.
      if (rollback || !online || !capture.captured_current_output) {
        release(rollback);
        return;
      }
      phase_ = Phase::verify_physical_capture;
      phase_started_tick_ = GetTickCount64();
      return;
    }
    case Phase::verify_physical_capture: {
      lock.unlock();
      const bool captured = !online || capture.captured_current_output();
      lock.lock();
      if (captured) release(false);
      else if (GetTickCount64() - phase_started_tick_ >= kCaptureTimeoutMs)
        StartRollback("super_screen_physical_capture_failed", true);
      return;
    }
    case Phase::releasing_virtual:
      if (worker_error_.empty()) FinishDisable();
      else FinishRollback();
      return;
    case Phase::rollback_release:
      FinishRollback();
      return;
    case Phase::failed:
    case Phase::idle:
      return;
  }
}

void SuperScreenManager::Shutdown(const CaptureHooks& capture) {
  std::unique_lock lock(mutex_);
  requests_.clear();
  cancel_requested_ = true;
  usbmmidd_.RequestCancel();
  if (worker_.joinable()) {
    lock.unlock();
    worker_.join();
    lock.lock();
    worker_running_ = worker_done_ = false;
  }
  // A detached desktop is only kept while this host is alive. On clean exit
  // restore before releasing it. On crash Recover() replays the same journal.
  if (!original_topology_.paths.empty()) {
    const bool switch_capture = virtual_capture_selected_ && !physical_capture_selected_ &&
                                static_cast<bool>(capture.capture_physical);
    std::string error;
    bool restored = RestoreAndRelease(switch_capture, &error);
    if (restored && switch_capture) {
      lock.unlock();
      const bool selected = capture.capture_physical();
      lock.lock();
      restored = selected && ReleaseOwnedVirtualDisplay(recovery_record_, &error);
    }
    if (!restored) {
      LOG_ERROR("Super Screen shutdown left the recovery journal in place: {}",
                error.empty() ? kRestoreFailed : error);
      usbmmidd_.DeferReleaseToRecovery();
      supported_ = false;
    }
  }
  // A second Shutdown from the destructor must never attempt a second unplug.
  original_topology_ = {};
  disable_request_ = {};
  FinishDisable();
  completions_.clear();
}

}  // namespace crossdesk

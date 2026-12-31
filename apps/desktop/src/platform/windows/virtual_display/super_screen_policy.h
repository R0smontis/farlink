#ifndef FARLINK_SUPER_SCREEN_POLICY_H_
#define FARLINK_SUPER_SCREEN_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace crossdesk::super_screen_policy {

struct Mode {
  int width = 0;
  int height = 0;
  int refresh_hz = 0;

  bool operator==(const Mode& other) const {
    return width == other.width && height == other.height &&
           refresh_hz == other.refresh_hz;
  }
};

// Bounded landscape timings for session-local extended outputs. A phone
// requests physical pixels, not the desktop's current resolution or DPI.
inline constexpr bool ValidSessionTiming(Mode mode) {
  return mode.width >= 800 && mode.width <= 5120 && mode.height >= 600 &&
         mode.height <= 2880 && mode.width >= mode.height &&
         mode.width <= 3 * mode.height && !(mode.width & 1) && !(mode.height & 1) &&
         mode.refresh_hz >= 30 && mode.refresh_hz <= 144;
}

inline bool SupportsMode(const std::vector<Mode>& supported, Mode requested) {
  return std::find(supported.begin(), supported.end(), requested) != supported.end();
}

// MttVDD 26.12.3 loads the XML on device arrival. Put the requested timing
// first (the preferred mode), retain the package's defaults and advertise the
// other common rates on every raster for live, in-place changes.
inline bool RegisterMttVddMode(Mode requested, std::string* settings,
                               const std::vector<Mode>& siblings = {}) {
  if (requested.width < 2 || requested.width > 16384 || requested.height < 2 ||
      requested.height > 16384 || requested.refresh_hz < 1 || requested.refresh_hz > 1000)
    return false;
  constexpr char resolutions[] = "<resolutions>";
  const auto start = settings->find(resolutions);
  const auto global = settings->find("</global>");
  if (start == std::string::npos || global == std::string::npos || global >= start)
    return false;
  // The driver can re-read this shared file when an earlier adapter is
  // re-enumerated. Keep its non-standard phone/tablet raster selectable.
  std::string modes;
  std::vector<Mode> advertised;
  const auto add = [&](Mode m) {
    if (SupportsMode(advertised, m)) return;
    advertised.push_back(m);
    modes += "<resolution><width>" + std::to_string(m.width) + "</width><height>" +
             std::to_string(m.height) + "</height><refresh_rate>" +
             std::to_string(m.refresh_hz) + "</refresh_rate></resolution>";
  };
  add(requested);
  for (auto sibling : siblings)
    if (ValidSessionTiming(sibling)) add(sibling);
  settings->insert(start + sizeof(resolutions) - 1, modes);
  std::string rates;
  for (int hz : {30, 60, 75, 90, 100, 120, 144, 180, 200}) {
    auto rate = "<g_refresh_rate>" + std::to_string(hz) + "</g_refresh_rate>";
    if (settings->find(rate) >= global) rates += rate;
  }
  settings->insert(global, rates);
  return true;
}

// Keep is a lease for a single controller connection. The recovery journal
// belongs to the host and outlives the lease. A new owner defaults to restore.
struct Owner {
  std::string id;
  bool keep_on_disconnect = false;

  bool Claim(const std::string& remote_id) {
    if (remote_id.empty() || (!id.empty() && id != remote_id)) return false;
    if (id.empty()) {
      id = remote_id;
      keep_on_disconnect = false;
    }
    return true;
  }
  bool SetKeep(const std::string& remote_id, bool keep) {
    if (id.empty() || id != remote_id) return false;
    keep_on_disconnect = keep;
    return true;
  }
  bool Detach(const std::string& remote_id) {
    if (id.empty() || id != remote_id || !keep_on_disconnect) return false;
    id.clear();
    keep_on_disconnect = false;
    return true;
  }
};

// Rank raster errors before refresh errors. For refresh ties prefer the higher
// supported rate, which avoids falling back to 60 Hz when 120 Hz is available
// for a 144 Hz request.
inline bool ChooseMode(const std::vector<Mode>& supported, Mode requested,
                       Mode* selected) {
  if (!selected || requested.width <= 0 || requested.height <= 0 ||
      requested.refresh_hz <= 0) return false;
  const Mode* best = nullptr;
  long double best_raster = 0;
  int best_refresh_error = 0;
  for (const auto& mode : supported) {
    if (mode.width <= 0 || mode.height <= 0 || mode.refresh_hz <= 0) continue;
    if (mode == requested) {
      *selected = mode;
      return true;
    }
    const long double raster =
        std::abs(static_cast<long double>(mode.width) / requested.width - 1.0L) +
        std::abs(static_cast<long double>(mode.height) / requested.height - 1.0L) +
        2.0L * std::abs(static_cast<long double>(mode.width) * requested.height -
                        static_cast<long double>(mode.height) * requested.width) /
            (static_cast<long double>(requested.width) * requested.height);
    const int refresh_error = std::abs(mode.refresh_hz - requested.refresh_hz);
    if (!best || raster < best_raster ||
        (raster == best_raster && refresh_error < best_refresh_error) ||
        (raster == best_raster && refresh_error == best_refresh_error &&
         mode.refresh_hz > best->refresh_hz)) {
      best = &mode;
      best_raster = raster;
      best_refresh_error = refresh_error;
    }
  }
  if (!best) return false;
  *selected = *best;
  return true;
}

enum class State {
  idle,
  provisioning,
  configuring,
  capturing,
  topology_switching,
  verifying_virtual_only,
  active,
  restoring,
  physical_restored,
  failed,
};

enum class Event {
  enable,
  virtual_ready,
  virtual_configured,
  capture_ready,
  topology_applied,
  virtual_only_frame,
  topology_restored,
  release_complete,
  failure,
};

// Pure topology lifecycle used by the Win32 coordinator and deterministic
// tests. In particular, no transition can disable the old topology before the
// virtual output has been captured, and no virtual device is released before
// the old physical topology has been restored.
inline bool Transition(State& state, Event event) {
  switch (event) {
    case Event::enable:
      if (state != State::idle && state != State::failed) return false;
      state = State::provisioning;
      return true;
    case Event::virtual_ready:
      if (state != State::provisioning) return false;
      state = State::configuring;
      return true;
    case Event::virtual_configured:
      if (state != State::configuring) return false;
      state = State::capturing;
      return true;
    case Event::capture_ready:
      if (state != State::capturing) return false;
      state = State::topology_switching;
      return true;
    case Event::topology_applied:
      if (state != State::topology_switching) return false;
      state = State::verifying_virtual_only;
      return true;
    case Event::virtual_only_frame:
      if (state != State::verifying_virtual_only) return false;
      state = State::active;
      return true;
    case Event::failure:
      if (state == State::idle) return false;
      state = State::restoring;
      return true;
    case Event::topology_restored:
      if (state != State::restoring) return false;
      state = State::physical_restored;
      return true;
    case Event::release_complete:
      if (state != State::physical_restored) return false;
      state = State::idle;
      return true;
  }
  return false;
}

// A rejected driver authorization is actionable. A later USB fallback
// failure must not turn it into a generic device installation error.
inline bool RequiresElevation(const std::string& error) {
  return error == "super_screen_elevation_required" ||
         error == "usbmmidd_installer_launch_failed:740";
}

inline const char* ProvisioningFailure(const std::string& error,
                                       bool earlier_elevation_required) {
  if (earlier_elevation_required || RequiresElevation(error))
    return "super_screen_elevation_required";
  return error == "super_screen_driver_missing" ? "super_screen_driver_missing"
                                                 : "super_screen_virtual_display_failed";
}

// The recovery sidecar uses the same bounded tagged representation in tests
// and on Windows. Native CCD arrays are stored losslessly as base16 payloads
// by display_topology_win; they never contain pointers.
inline bool IsHex(const std::string& text) {
  return std::all_of(text.begin(), text.end(), [](unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
  });
}

inline constexpr int kRecoveryVersion = 1;
struct RecoveryRecord {
  std::string driver;
  std::string driver_id;
  // During a live SudoVDA reconfiguration, the new target is journaled before
  // the old target is removed so crash recovery can remove both.
  std::string previous_driver_id;
  std::string display_device;
  std::string paths_hex;
  std::string modes_hex;
  int path_count = 0;
  int mode_count = 0;
  Mode applied;
  bool virtual_device_owned = false;
  bool helper_owned = false;
  int virtual_count = 0;
  std::string driver_settings_backup;

  nlohmann::json ToJson() const {
    return {{"version", kRecoveryVersion},
            {"driver", driver}, {"driver_id", driver_id},
            {"previous_driver_id", previous_driver_id},
            {"display_device", display_device},
            {"paths", paths_hex}, {"modes", modes_hex},
            {"path_count", path_count}, {"mode_count", mode_count},
            {"applied", {{"width", applied.width}, {"height", applied.height},
                          {"fps", applied.refresh_hz}}},
            {"virtual_device_owned", virtual_device_owned},
            {"helper_owned", helper_owned}, {"virtual_count", virtual_count},
            {"driver_settings_backup", driver_settings_backup}};
  }
  static bool FromJson(const nlohmann::json& value, RecoveryRecord* out) {
    if (!out || !value.is_object() || value.value("version", 0) != kRecoveryVersion)
      return false;
    try {
      const auto& applied = value.at("applied");
      RecoveryRecord result;
      result.driver = value.at("driver").get<std::string>();
      result.driver_id = value.at("driver_id").get<std::string>();
      result.previous_driver_id = value.value("previous_driver_id", std::string());
      result.display_device = value.value("display_device", std::string());
      result.paths_hex = value.at("paths").get<std::string>();
      result.modes_hex = value.at("modes").get<std::string>();
      result.path_count = value.at("path_count").get<int>();
      result.mode_count = value.at("mode_count").get<int>();
      result.applied = {applied.at("width").get<int>(),
                        applied.at("height").get<int>(),
                        applied.at("fps").get<int>()};
      result.virtual_device_owned = value.at("virtual_device_owned").get<bool>();
      result.helper_owned = value.value("helper_owned", false);
      result.virtual_count = value.value("virtual_count", 0);
      result.driver_settings_backup = value.value("driver_settings_backup", std::string());
      if (result.driver.empty() || result.driver.size() > 64 ||
          result.driver_id.size() > 128 || result.previous_driver_id.size() > 128 ||
          result.display_device.size() > 64 ||
          result.path_count <= 0 || result.path_count > 256 ||
          result.mode_count < 0 || result.mode_count > 1024 ||
          result.paths_hex.size() > 256 * 4096 ||
          result.modes_hex.size() > 1024 * 4096 ||
          result.virtual_count < 0 || result.virtual_count > 4 ||
          result.driver_settings_backup.size() > 4 * 1024 * 1024 ||
          result.paths_hex.size() % (static_cast<size_t>(result.path_count) * 2) != 0 ||
          result.modes_hex.size() % (static_cast<size_t>((std::max)(result.mode_count, 1)) * 2) != 0 ||
          result.paths_hex.size() / (static_cast<size_t>(result.path_count) * 2) > 4096 ||
          result.modes_hex.size() / (static_cast<size_t>((std::max)(result.mode_count, 1)) * 2) > 4096 ||
          !IsHex(result.paths_hex) || !IsHex(result.modes_hex) ||
          result.applied.width <= 0 || result.applied.height <= 0 ||
          result.applied.width > 16384 || result.applied.height > 16384 ||
          result.applied.refresh_hz < 1 || result.applied.refresh_hz > 1000)
        return false;
      *out = std::move(result);
      return true;
    } catch (...) {
      return false;
    }
  }
};

}  // namespace crossdesk::super_screen_policy

#endif

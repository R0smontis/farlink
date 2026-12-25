/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_H_
#define _DISPLAY_RESOLUTION_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace crossdesk {

inline constexpr int kMaxResolutionDisplays = 32;
inline constexpr int kMaxDisplayResolutionModes = 256;
inline constexpr int kSessionVirtualDisplayLimit = 4;

// Creation modes are [desktop width, desktop height, refresh Hz]. The
// first entry in a host's inventory is the default for a legacy request.
using SessionVirtualMode = std::array<int, 3>;
inline constexpr bool ValidVirtualMode(const SessionVirtualMode& m) {
  return m[0] > 0 && m[0] <= 32768 && m[1] > 0 && m[1] <= 32768 &&
         m[2] > 0 && m[2] <= 1000;
}

struct DisplayResolution {
  int width = 0;
  int height = 0;
  bool operator==(const DisplayResolution &other) const {
    return width == other.width && height == other.height;
  }
  bool operator!=(const DisplayResolution &other) const {
    return !(*this == other);
  }
};

inline bool ValidDisplayResolution(const DisplayResolution &mode) {
  return mode.width > 0 && mode.height > 0 && mode.width <= 32768 &&
         mode.height <= 32768;
}

struct DisplayResolutionInfo {
  int display_id = 0;
  // Opaque native identity: reject requests for a replaced/hot-unplugged
  // screen.
  std::string display_key;
  DisplayResolution current;
  std::vector<DisplayResolution> modes;
  // Unset when the host cannot identify this native output or predates the field.
  std::optional<bool> is_virtual;
  // A stable native target can be selected even if its physical/virtual kind is unknown.
  bool source_selectable = false;
  // Effective desktop density, not physical panel DPI or video zoom. Zero
  // means the host cannot report it. Choices are real reversible OS modes.
  int scale_percent = 0;
  std::vector<int> scales;
  // Active refresh rate in Hz (rounded) and available refresh rates at the
  // current desktop resolution. Zero/empty when unreported by the host.
  int refresh_hz = 0;
  std::vector<int> refresh_rates;
  // Backing dimensions aligned with modes when they differ from desktop size.
  std::vector<DisplayResolution> pixel_modes;
  bool operator==(const DisplayResolutionInfo &other) const {
    return display_id == other.display_id && display_key == other.display_key &&
           current == other.current && modes == other.modes &&
           is_virtual == other.is_virtual && source_selectable == other.source_selectable &&
           scale_percent == other.scale_percent && scales == other.scales &&
           refresh_hz == other.refresh_hz && refresh_rates == other.refresh_rates &&
           pixel_modes == other.pixel_modes;
  }
};

inline DisplayResolution DisplayModePixels(const DisplayResolutionInfo& display, size_t index) {
  return display.pixel_modes.size() == display.modes.size()
      ? display.pixel_modes[index] : display.modes[index];
}

// Prefer an exact backing-pixel match. Otherwise choose the closest area
// among modes with the same aspect ratio, allowing 2% for rounding.
inline std::optional<size_t> ClosestDisplayMode(const DisplayResolutionInfo& display,
                                                DisplayResolution local) {
  if (!ValidDisplayResolution(local)) return std::nullopt;
  const int64_t area = int64_t(local.width) * local.height;
  std::tuple<bool, int64_t, bool> best_rank;
  std::optional<size_t> best;
  for (size_t i = 0; i < display.modes.size(); ++i) {
    const auto pixels = DisplayModePixels(display, i);
    const int64_t width = int64_t(pixels.width) * local.height;
    const int64_t height = int64_t(pixels.height) * local.width;
    if (std::abs(width - height) * 100 > height * 2) continue;
    const auto delta = std::abs(int64_t(pixels.width) * pixels.height - area);
    const auto rank = std::make_tuple(pixels != local, delta, display.modes[i] != display.current);
    if (best && rank >= best_rank) continue;
    best = i;
    best_rank = rank;
  }
  return best;
}

// A managed frontend cannot speak for a different process's capture backend.
inline void OmitDisplaySourceCapabilities(std::vector<DisplayResolutionInfo>& displays) {
  for (auto& display : displays) {
    display.source_selectable = false;
    display.is_virtual.reset();
    display.scale_percent = 0;
    display.scales.clear();
    display.refresh_hz = 0;
    display.refresh_rates.clear();
  }
}

struct DisplayResolutionChange {
  int display_id = 0;
  std::string display_key;
  DisplayResolution resolution;
  uint32_t request_id = 0;
  bool accepted = false;
  int scale_percent = 0; // Non-zero requests density at the current desktop mode.
  int refresh_hz = 0;    // Non-zero requests refresh rate at the current desktop mode.
  bool restore = false;
};

// Persist the native identity, never the display's position in a session.
struct DisplayResolutionPreference {
  std::string display_key;
  DisplayResolution resolution;
};

// JSON-free boundary for native bridges that do not expose the JSON library.
bool ParseDisplayResolutionPreferences(
    const std::string &text, std::vector<DisplayResolutionPreference> &result);

inline bool ValidDisplayResolutionPreference(
    const DisplayResolutionPreference &preference) {
  return !preference.display_key.empty() &&
         preference.display_key.size() <= 1024 &&
         preference.display_key.find('\0') == std::string::npos &&
         ValidDisplayResolution(preference.resolution);
}

inline bool SupportsDisplayResolution(const DisplayResolutionInfo &display,
                                      const DisplayResolutionChange &change) {
  if (display.display_id != change.display_id || display.display_key != change.display_key)
    return false;
  if (change.scale_percent)
    return display.current == change.resolution && display.scale_percent > 0 &&
           std::find(display.scales.begin(), display.scales.end(), change.scale_percent) != display.scales.end();
  if (change.refresh_hz)
    return display.current == change.resolution && change.refresh_hz > 0 &&
           std::find(display.refresh_rates.begin(), display.refresh_rates.end(), change.refresh_hz) != display.refresh_rates.end();
  return std::find(display.modes.begin(), display.modes.end(), change.resolution) != display.modes.end();
}

inline bool DisplayChangeApplied(const DisplayResolutionInfo& info, const DisplayResolutionChange& change) {
  if (info.display_id != change.display_id || info.display_key != change.display_key)
    return false;
  if (change.scale_percent) return info.scale_percent == change.scale_percent;
  if (change.refresh_hz) return std::abs(info.refresh_hz - change.refresh_hz) <= 1;
  return info.current == change.resolution;
}

} // namespace crossdesk

#endif

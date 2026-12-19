/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_MAC_H_
#define _DISPLAY_RESOLUTION_MAC_H_

#include <ColorSync/ColorSync.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/graphics/IOGraphicsTypes.h>

#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <tuple>

#include "display_info.h"
#include "../virtual_display/mac_virtual_display_policy.h"
#include <display_resolution.h>

namespace crossdesk {

inline DisplayResolution MacDisplayResolution(CGDisplayModeRef mode) {
  if (!mode)
    return {};
  // Desktop dimensions, matching macOS scaled resolutions. Pixel dimensions
  // can be twice these values on Retina displays and belong to capture only.
  const auto width = CGDisplayModeGetWidth(mode);
  const auto height = CGDisplayModeGetHeight(mode);
  if (width > 32768 || height > 32768)
    return {};
  return {int(width), int(height)};
}

inline bool ResolveMacResolutionDisplay(const DisplayInfo &display,
                                        CGDirectDisplayID &id,
                                        std::string &key) {
  id = static_cast<CGDirectDisplayID>(
      reinterpret_cast<uintptr_t>(display.handle));
  if (!id || !CGDisplayIsOnline(id) || !CGDisplayIsActive(id))
    return false;
  CFUUIDRef uuid = CGDisplayCreateUUIDFromDisplayID(id);
  if (!uuid)
    return false;
  CFStringRef uuid_string = CFUUIDCreateString(nullptr, uuid);
  CFRelease(uuid);
  if (!uuid_string)
    return false;
  char value[128]{};
  const bool valid = CFStringGetCString(uuid_string, value, sizeof(value),
                                        kCFStringEncodingUTF8);
  CFRelease(uuid_string);
  if (!valid)
    return false;
  key = std::to_string(id) + "|" + value;
  return true;
}

// Choices() borrows its mode references from this object.
class MacResolutionModes {
public:
  explicit MacResolutionModes(CGDirectDisplayID display)
      : current(CGDisplayCopyDisplayMode(display)) {
    // The default enumeration can omit the active Retina scaling modes.
    const void *key = kCGDisplayShowDuplicateLowResolutionModes;
    const void *value = kCFBooleanTrue;
    CFDictionaryRef options = CFDictionaryCreate(
        nullptr, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks,
        &kCFTypeDictionaryValueCallBacks);
    modes_ = CGDisplayCopyAllDisplayModes(display, options);
    if (options)
      CFRelease(options);
  }
  ~MacResolutionModes() {
    if (modes_)
      CFRelease(modes_);
    if (current)
      CGDisplayModeRelease(current);
  }
  MacResolutionModes(const MacResolutionModes &) = delete;
  MacResolutionModes &operator=(const MacResolutionModes &) = delete;

  static int Density(CGDisplayModeRef mode) {
    const auto size = MacDisplayResolution(mode);
    if (!ValidDisplayResolution(size)) return 0;
    const double x = double(CGDisplayModeGetPixelWidth(mode)) / size.width;
    const double y = double(CGDisplayModeGetPixelHeight(mode)) / size.height;
    if (x < 1 || x > 4 || std::abs(x - y) > 0.001) return 0;
    return int(std::lround(x * 100));
  }

  // Change logical points per backing pixel without changing the backing
  // framebuffer, orientation, or refresh rate. Offer only actual OS modes.
  std::map<int, CGDisplayModeRef> DensityChoices() const {
    std::map<int, CGDisplayModeRef> result;
    if (!modes_ || !Density(current)) return result;
    result.emplace(Density(current), current);
    for (CFIndex i = 0; i < CFArrayGetCount(modes_); ++i) {
      auto mode = static_cast<CGDisplayModeRef>(
          const_cast<void*>(CFArrayGetValueAtIndex(modes_, i)));
      if (CGDisplayModeGetPixelWidth(mode) != CGDisplayModeGetPixelWidth(current) ||
          CGDisplayModeGetPixelHeight(mode) != CGDisplayModeGetPixelHeight(current) ||
          CGDisplayModeGetRefreshRate(mode) != CGDisplayModeGetRefreshRate(current) ||
          !CGDisplayModeIsUsableForDesktopGUI(mode) ||
          (CGDisplayModeGetIOFlags(mode) & (kDisplayModeInterlacedFlag | kDisplayModeStretchedFlag))) continue;
      if (const int scale = Density(mode)) result.emplace(scale, mode);
    }
    return result;
  }

  static int NominalRefreshHz(CGDisplayModeRef mode) {
    if (!mode) return 0;
    const double hz = CGDisplayModeGetRefreshRate(mode);
    if (!(hz > 0.0) || hz > 1000.0) return 0;
    return static_cast<int>(std::lround(hz));
  }

  std::map<int, CGDisplayModeRef, std::greater<int>> RefreshChoices() const {
    std::map<int, CGDisplayModeRef, std::greater<int>> result;
    if (!modes_ || !current) return result;
    const auto cur_size = MacDisplayResolution(current);
    const size_t cur_pw = CGDisplayModeGetPixelWidth(current);
    const size_t cur_ph = CGDisplayModeGetPixelHeight(current);
    if (const int cur_hz = NominalRefreshHz(current)) result.emplace(cur_hz, current);
    for (CFIndex i = 0; i < CFArrayGetCount(modes_); ++i) {
      auto mode = static_cast<CGDisplayModeRef>(
          const_cast<void*>(CFArrayGetValueAtIndex(modes_, i)));
      if (!(MacDisplayResolution(mode) == cur_size) ||
          CGDisplayModeGetPixelWidth(mode) != cur_pw ||
          CGDisplayModeGetPixelHeight(mode) != cur_ph ||
          !CGDisplayModeIsUsableForDesktopGUI(mode) ||
          (CGDisplayModeGetIOFlags(mode) & (kDisplayModeInterlacedFlag | kDisplayModeStretchedFlag)))
        continue;
      if (const int hz = NominalRefreshHz(mode)) result.emplace(hz, mode);
    }
    return result;
  }

  std::vector<CGDisplayModeRef> Choices() const {
    std::vector<CGDisplayModeRef> result;
    const auto current_size = MacDisplayResolution(current);
    if (!modes_ || !ValidDisplayResolution(current_size))
      return result;
    const double scale = double(CGDisplayModeGetPixelWidth(current)) /
                         CGDisplayModeGetWidth(current);
    const double refresh = CGDisplayModeGetRefreshRate(current);
    const auto rank = [&](CGDisplayModeRef mode) {
      return std::make_tuple(
          std::abs(double(CGDisplayModeGetPixelWidth(mode)) /
                       CGDisplayModeGetWidth(mode) -
                   scale),
          std::abs(CGDisplayModeGetRefreshRate(mode) - refresh),
          CGDisplayModeGetIODisplayModeID(mode) !=
              CGDisplayModeGetIODisplayModeID(current));
    };
    std::map<std::pair<int, int>, CGDisplayModeRef> unique;
    const auto current_key = std::make_pair(current_size.width, current_size.height);
    unique.emplace(current_key, current);
    for (CFIndex index = 0; index < CFArrayGetCount(modes_); ++index) {
      auto mode = static_cast<CGDisplayModeRef>(
          const_cast<void *>(CFArrayGetValueAtIndex(modes_, index)));
      const auto size = MacDisplayResolution(mode);
      const auto flags = CGDisplayModeGetIOFlags(mode);
      if (!ValidDisplayResolution(size) ||
          !CGDisplayModeIsUsableForDesktopGUI(mode) ||
          (flags & (kDisplayModeInterlacedFlag | kDisplayModeStretchedFlag)))
        continue;
      const auto key = std::make_pair(size.width, size.height);
      auto found = unique.find(key);
      // Prefer the current Retina density and then the closest refresh rate.
      if (found == unique.end() || rank(mode) < rank(found->second))
        unique[key] = mode;
    }
    for (auto it = unique.rbegin(); it != unique.rend(); ++it) {
      result.push_back(it->second);
      if (result.size() == kMaxDisplayResolutionModes) {
        // Keep the active mode selectable even when the wire limit truncates the list.
        if (it->first > current_key)
          result.back() = current;
        break;
      }
    }
    return result;
  }

  CGDisplayModeRef current;

private:
  CFArrayRef modes_;
};

inline std::vector<DisplayResolutionInfo>
QueryMacDisplayResolutions(const std::vector<DisplayInfo> &displays) {
  std::vector<DisplayResolutionInfo> result;
  for (int index = 0;
       index < int(displays.size()) && index < kMaxResolutionDisplays;
       ++index) {
    DisplayResolutionInfo info;
    info.display_id = index;
    CGDirectDisplayID id = 0;
    if (!ResolveMacResolutionDisplay(displays[index], id, info.display_key))
      continue;
    MacResolutionModes modes(id);
    info.current = MacDisplayResolution(modes.current);
    if (!ValidDisplayResolution(info.current))
      continue;
    info.source_selectable = true;
    info.scale_percent = MacResolutionModes::Density(modes.current);
    const auto densities = modes.DensityChoices();
    if (densities.size() > 1)
      for (const auto& item : densities) info.scales.push_back(item.first);
    info.refresh_hz = MacResolutionModes::NominalRefreshHz(modes.current);
    const auto refresh_choices = modes.RefreshChoices();
    if (refresh_choices.size() > 1)
      for (const auto& item : refresh_choices) info.refresh_rates.push_back(item.first);
    if (CGDisplayIsBuiltin(id)) {
      info.is_virtual = false;
    } else if (CGDisplayVendorNumber(id) == mac_virtual_display_policy::kFarlinkVendorID &&
               CGDisplayModelNumber(id) == mac_virtual_display_policy::kFarlinkProductID) {
      info.is_virtual = true;
    }
    for (auto mode : modes.Choices()) {
      const auto logical = MacDisplayResolution(mode);
      const auto width = CGDisplayModeGetPixelWidth(mode);
      const auto height = CGDisplayModeGetPixelHeight(mode);
      const auto pixels = width > 32768 || height > 32768 || !width || !height
          ? logical : DisplayResolution{int(width), int(height)};
      if (pixels != logical && info.pixel_modes.empty()) info.pixel_modes = info.modes;
      if (pixels != logical || !info.pixel_modes.empty()) info.pixel_modes.push_back(pixels);
      info.modes.push_back(logical);
    }
    result.push_back(std::move(info));
  }
  return result;
}

inline bool ApplyMacDisplayResolution(const std::vector<DisplayInfo> &displays,
                                      const DisplayResolutionChange &change) {
  if (change.display_id < 0 || change.display_id >= int(displays.size()) ||
      !ValidDisplayResolution(change.resolution))
    return false;
  CGDirectDisplayID id = 0;
  std::string key;
  if (!ResolveMacResolutionDisplay(displays[change.display_id], id, key) ||
      key != change.display_key)
    return false;
  MacResolutionModes modes(id);
  if (change.scale_percent) {
    if (!(MacDisplayResolution(modes.current) == change.resolution)) return false;
    const auto densities = modes.DensityChoices();
    const auto found = densities.find(change.scale_percent);
    if (found == densities.end()) return false;
    if (MacResolutionModes::Density(modes.current) == change.scale_percent) return true;
    if (CGDisplaySetDisplayMode(id, found->second, nullptr) != kCGErrorSuccess) return false;
    auto applied = CGDisplayCopyDisplayMode(id);
    const bool ok = applied &&
        CGDisplayModeGetIODisplayModeID(applied) == CGDisplayModeGetIODisplayModeID(found->second) &&
        MacResolutionModes::Density(applied) == change.scale_percent;
    if (applied) CGDisplayModeRelease(applied);
    if (!ok) CGDisplaySetDisplayMode(id, modes.current, nullptr);
    return ok;
  }
  if (change.refresh_hz) {
    if (!(MacDisplayResolution(modes.current) == change.resolution)) return false;
    const auto refreshes = modes.RefreshChoices();
    const auto found = refreshes.find(change.refresh_hz);
    if (found == refreshes.end()) return false;
    if (MacResolutionModes::NominalRefreshHz(modes.current) == change.refresh_hz) return true;
    if (CGDisplaySetDisplayMode(id, found->second, nullptr) != kCGErrorSuccess) return false;
    auto applied = CGDisplayCopyDisplayMode(id);
    const bool ok = applied &&
        MacResolutionModes::NominalRefreshHz(applied) == change.refresh_hz;
    if (applied) CGDisplayModeRelease(applied);
    if (!ok) CGDisplaySetDisplayMode(id, modes.current, nullptr);
    return ok;
  }
  for (auto mode : modes.Choices()) {
    if (!(MacDisplayResolution(mode) == change.resolution))
      continue;
    if (MacDisplayResolution(modes.current) == change.resolution)
      return true;
    // A synchronous, application-lifetime change; never persist remote choices
    // in the user's permanent display configuration.
    if (CGDisplaySetDisplayMode(id, mode, nullptr) != kCGErrorSuccess)
      return false;
    CGDisplayModeRef applied = CGDisplayCopyDisplayMode(id);
    const bool accepted = MacDisplayResolution(applied) == change.resolution;
    if (applied)
      CGDisplayModeRelease(applied);
    if (!accepted)
      CGDisplaySetDisplayMode(id, modes.current, nullptr);
    return accepted;
  }
  return false;
}

inline bool SameMacResolutionMode(CGDisplayModeRef mode,
                                  CGDisplayModeRef original) {
  return mode && original &&
         MacDisplayResolution(mode) == MacDisplayResolution(original) &&
         CGDisplayModeGetPixelWidth(mode) ==
             CGDisplayModeGetPixelWidth(original) &&
         CGDisplayModeGetPixelHeight(mode) ==
             CGDisplayModeGetPixelHeight(original) &&
         CGDisplayModeGetRefreshRate(mode) ==
             CGDisplayModeGetRefreshRate(original);
}

inline std::function<bool()>
CaptureMacDisplayResolution(const std::vector<DisplayInfo> &displays,
                            const DisplayResolutionChange &change) {
  if (change.display_id < 0 || change.display_id >= int(displays.size()))
    return {};
  const auto display = displays[change.display_id];
  CGDirectDisplayID id = 0;
  std::string key;
  if (!ResolveMacResolutionDisplay(display, id, key) ||
      key != change.display_key)
    return {};
  // Retain the exact mode, including Retina pixel density and refresh rate.
  std::shared_ptr<CGDisplayMode> original(CGDisplayCopyDisplayMode(id),
                                          [](CGDisplayModeRef mode) {
                                            if (mode)
                                              CGDisplayModeRelease(mode);
                                          });
  if (!original)
    return {};
  return [display, key, original] {
    CGDirectDisplayID id = 0;
    std::string current_key;
    if (!ResolveMacResolutionDisplay(display, id, current_key) ||
        current_key != key)
      return false;
    CGDisplayModeRef current = CGDisplayCopyDisplayMode(id);
    const bool unchanged = SameMacResolutionMode(current, original.get());
    if (current)
      CGDisplayModeRelease(current);
    if (unchanged)
      return true;
    if (CGDisplaySetDisplayMode(id, original.get(), nullptr) != kCGErrorSuccess)
      return false;
    current = CGDisplayCopyDisplayMode(id);
    const bool restored = SameMacResolutionMode(current, original.get());
    if (current)
      CGDisplayModeRelease(current);
    return restored;
  };
}

} // namespace crossdesk

#endif

// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "mac_virtual_display.h"
#include "mac_virtual_display_policy.h"

namespace crossdesk {

// Owned by the capture management thread. Pending creations count against
// the limit before SCK discovers them. Parked handles also occupy a slot:
// dropping one to make room can leave a permanent desktop on newer macOS.
template <class Display>
class MacSessionDisplays {
 public:
  struct Output {
    Display display;
    mac_virtual_display_policy::SessionMode registered{};
    mac_virtual_display_policy::SessionMode requested{};
    bool parked = false;
    bool awaiting_offline = false;
    bool bound = false;
  };

  // A new create can arrive between deactivation and lease retirement.
  // Wait for the old owner to observe removal before reusing the ID.
  bool ConfirmOffline(uint32_t id) {
    auto* out = Find(id);
    if (!out) return true;  // Already destroyed on older systems.
    if (!out->parked) return false;
    out->awaiting_offline = false;
    return true;
  }

  Output* Find(uint32_t id) {
    if (id)
      for (auto& out : outputs_)
        if (out.display.display_id() == id) return &out;
    return nullptr;
  }

  bool OwnsAny() const {
    for (const auto& out : outputs_)
      if (out.display.active()) return true;
    return false;
  }

  template <class CanResume>
  uint32_t Create(mac_virtual_display_policy::SessionMode mode, size_t capacity,
                  CanResume can_resume, std::string& error) {
    if (!mac_virtual_display_policy::ValidSessionMode(mode)) return 0;
    size_t live = 0;
    Output* reusable = nullptr;
    Output* empty = nullptr;
    int best = 0;
    const auto same_size = [mode](mac_virtual_display_policy::SessionMode preset) {
      return preset.width == mode.width && preset.height == mode.height;
    };
    for (auto& out : outputs_) {
      if (!out.display.active()) {
        if (!empty) empty = &out;
      } else if (!out.parked) {
        ++live;
      } else if (!out.awaiting_offline && can_resume(out.display.display_id())) {
        // Refresh rates are registered at creation. A different raster
        // can only use a standard preset on a compatible retained output.
        const bool native = same_size(out.registered);
        if (!native) {
          if (mac_virtual_display_policy::PreferSessionHiDpi(mode) &&
              !mac_virtual_display_policy::PreferSessionHiDpi(out.registered)) continue;
          bool preset = false;
          for (const auto size : mac_virtual_display_policy::kSessionResolutions)
            if (same_size(size)) preset = true;
          if (!preset) continue;
        }
        const int score = (native ? 2 : 1) + (out.requested == mode ? 2 : 0);
        if (score > best) {
          reusable = &out;
          best = score;
        }
      }
    }
    if (live >= capacity) return 0;
    // Switching 120 -> 60 -> 120 must not consume more display slots.
    if (reusable && (best >= 2 || !empty)) {
      if (!reusable->display.SetSessionOutputEnabled(true)) {
        error = "could not resume parked output";
        return 0;
      }
      reusable->parked = false;
      reusable->requested = mode;
      return reusable->display.display_id();
    }
    if (!empty) return 0;
    MacVirtualDisplaySpec spec;
    spec.hi_dpi = mac_virtual_display_policy::PreferSessionHiDpi(mode);
    spec.width = mode.width / (spec.hi_dpi ? 2 : 1);
    spec.height = mode.height / (spec.hi_dpi ? 2 : 1);
    spec.refresh_rate = mode.refresh_rate;
    spec.session_modes = true;
    spec.name += " " + std::to_string(1 + (empty - outputs_.data()));
    if (!empty->display.Create(spec, &error)) return 0;
    empty->registered = empty->requested = mode;
    return empty->display.display_id();
  }

  // Only successful detachment permits unbinding. A failed park retains
  // both the lease and its stream for retry after a topology change.
  bool Release(uint32_t id, bool park) {
    auto* out = Find(id);
    if (!out) return false;
    if (park) {
      if (!out->display.SetSessionOutputEnabled(false)) return false;
      out->awaiting_offline = true;
      out->parked = true;
    } else {
      out->display.Destroy();
    }
    out->bound = false;
    return true;
  }

  template <class ReleaseOne>
  void ReleaseAll(ReleaseOne release) {
    for (auto& out : outputs_)
      if (out.display.active() && !out.parked)
        release(out.display.display_id());
  }

 private:
  std::array<Output, mac_virtual_display_policy::kMaxSessionVirtualDisplays> outputs_{};
};

}  // namespace crossdesk

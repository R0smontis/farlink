// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <array>
#include <nlohmann/json.hpp>

#include "common/display_info.h"
#include "runtime/display_resolution_state.h"
#include "runtime/received_video_stats.h"

namespace crossdesk::core_snapshot {

// A requested slot is not evidence of what the decoder received. A topology
// rebind also invalidates the previous image's association with that slot.
inline void AppendDisplaySources(nlohmann::json& out, bool live,
    const std::vector<DisplayInfo>& displays, const DisplayResolutionState& modes,
    const gui_detail::ReceivedVideoStats::Snapshot& received) {
  auto& sources = out["display_sources"] = nlohmann::json::array();
  out["received_display"] = nullptr;
  out["virtual_screen_active"] = nullptr;
  out["pending_display"] = nullptr;
  out["display_selection_error"] = "";
  out["virtual_display_pending"] = false;
  out["virtual_display_error"] = "";
  out["can_create_virtual_display"] = false;
  out["virtual_display_limit"] = nullptr;
  out["virtual_display_modes"] = nlohmann::json::array();
  out["owned_virtual_key"] = nullptr;
  out["owned_virtual_keys"] = nlohmann::json::array();
  out["display_binding"] = nullptr;
  out["display_mode_pending"] = false;
  out["display_revision"] = nullptr;
  out["follow_display"] = nullptr;
  out["display_follow_error"] = "";
  if (!live) return;

  out["display_binding"] = modes.binding;
  out["display_revision"] = modes.revision;
  out["can_create_virtual_display"] = modes.virtual_supported;
  if (modes.virtual_limit) out["virtual_display_limit"] = modes.virtual_limit;
  if (!modes.virtual_modes.empty()) out["virtual_display_modes"] = modes.virtual_modes;
  if (modes.follow) {
    out["follow_display"] = {{"display_id", modes.follow->display_id},
        {"display_key", modes.follow->display_key},
        {"mode", {modes.follow->resolution.width, modes.follow->resolution.height}},
        {"local_size", {modes.follow_local_size.width, modes.follow_local_size.height}}};
  }
  out["display_follow_error"] = modes.follow_error;
  if (!modes.virtual_key.empty()) out["owned_virtual_key"] = modes.virtual_key;
  for (const auto& vk : modes.virtual_keys) out["owned_virtual_keys"].push_back(vk);
  out["virtual_display_pending"] = modes.virtual_request.has_value();
  out["virtual_display_error"] = modes.virtual_error;
  out["display_mode_pending"] = modes.pending;
  if (modes.selecting) out["pending_display"] = modes.selecting->slot;
  out["display_selection_error"] = modes.source_error;
  std::array<const DisplayResolutionInfo*, kMaxResolutionDisplays> by_slot{};
  for (const auto& mode : modes.displays) {
    if (mode.display_id >= 0 && size_t(mode.display_id) < by_slot.size())
      by_slot[mode.display_id] = &mode;
  }
  const auto count = std::min(displays.size(), by_slot.size());
  for (size_t slot = 0; slot < count; ++slot) {
    if (displays[slot].width <= 0 || displays[slot].height <= 0) continue;
    const auto* mode = by_slot[slot];
    nlohmann::json item{{"display_id", slot}, {"name", displays[slot].name},
                        {"is_virtual", nullptr}};
    if (mode) {
      if (mode->source_selectable) item["display_key"] = mode->display_key;
      item["mode_key"] = mode->display_key;
      item["current_mode"] = {mode->current.width, mode->current.height};
      // macOS may expose a logical desktop smaller than its backing surface.
      if (!mode->pixel_modes.empty()) {
        for (size_t i = 0; i < mode->modes.size(); ++i) {
          if (mode->modes[i] != mode->current) continue;
          const auto pixels = DisplayModePixels(*mode, i);
          item["current_pixels"] = {pixels.width, pixels.height};
          break;
        }
      }
      if (mode->is_virtual.has_value()) item["is_virtual"] = *mode->is_virtual;
      if (mode->scale_percent > 0) item["scale_percent"] = mode->scale_percent;
      if (mode->refresh_hz > 0) item["refresh_hz"] = mode->refresh_hz;
    }
    if (received.display_index == slot && received.decoded_at >= modes.topology_changed_at) {
      out["received_display"] = slot;
      out["virtual_screen_active"] = item["is_virtual"];
    }
    sources.push_back(std::move(item));
  }
}

}  // namespace crossdesk::core_snapshot

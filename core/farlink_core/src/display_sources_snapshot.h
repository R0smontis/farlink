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
  if (!live) return;

  if (modes.selecting) out["pending_display"] = modes.selecting->slot;
  out["display_selection_error"] = modes.source_error;
  std::array<const DisplayResolutionInfo*, kMaxResolutionDisplays> by_slot{};
  for (const auto& mode : modes.displays) {
    if (mode.display_id >= 0 && size_t(mode.display_id) < by_slot.size())
      by_slot[mode.display_id] = &mode;
  }
  const auto count = std::min(displays.size(), by_slot.size());
  for (size_t slot = 0; slot < count; ++slot) {
    const auto* mode = by_slot[slot];
    nlohmann::json item{{"display_id", slot}, {"name", displays[slot].name},
                        {"is_virtual", nullptr}};
    if (mode && displays[slot].width > 0 && displays[slot].height > 0) {
      if (mode->source_selectable) item["display_key"] = mode->display_key;
      if (mode->is_virtual.has_value()) item["is_virtual"] = *mode->is_virtual;
    }
    if (received.display_index == slot && received.decoded_at >= modes.topology_changed_at) {
      out["received_display"] = slot;
      out["virtual_screen_active"] = item["is_virtual"];
    }
    sources.push_back(std::move(item));
  }
}

}  // namespace crossdesk::core_snapshot

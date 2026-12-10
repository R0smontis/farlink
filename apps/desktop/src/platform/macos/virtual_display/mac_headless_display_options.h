// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdlib>
#include <optional>
#include <string_view>

#include "mac_virtual_display.h"
#include "mac_virtual_display_policy.h"

namespace crossdesk {

// The explicit process override predates the local preference. Invalid
// overrides never opt in; neither mechanism creates a display on a live desktop.
struct MacHeadlessDisplayOptions {
  std::optional<bool> forced;
  bool valid_mode = true;
  MacVirtualDisplaySpec spec;

  bool Enabled(bool saved) const { return valid_mode && forced.value_or(saved); }

  static MacHeadlessDisplayOptions Parse(const char* enabled, const char* mode) {
    MacHeadlessDisplayOptions options;
    if (enabled) options.forced = std::string_view(enabled) == "1";
    if (mode)
      options.valid_mode = mac_virtual_display_policy::ParseLogicalMode(
          mode, options.spec.width, options.spec.height);
    return options;
  }

  static const MacHeadlessDisplayOptions& Process() {
    static const auto options = Parse(std::getenv("FARLINK_MAC_VIRTUAL_DISPLAY"),
                                     std::getenv("FARLINK_MAC_VIRTUAL_DISPLAY_MODE"));
    return options;
  }
};

}  // namespace crossdesk

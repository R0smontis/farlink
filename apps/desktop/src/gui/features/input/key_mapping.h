/*
 * @Author: Farlink contributors
 * @Date: 2026-11-29
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Ctrl <-> Command remapping for a Windows<->macOS stream. The wire always
 * carries Windows virtual-key codes, so the swap is a four-entry VK map:
 * left/right Ctrl (0xA2/0xA3, plus the generic 0x11) become left/right
 * Windows keys (0x5B/0x5C), and vice versa. Mapped keys also carry the
 * canonical scan code and extended flag the Windows host needs, because the
 * source layout's metadata describes the physical key, not its new role.
 *
 * The swap is opt-in per controlled device and is applied on the controller
 * just before the wire encode, per target session, for both key edges and the
 * keyboard_state heartbeat (binary and JSON). Local chord recognition runs on
 * the original action first, so StreamHotkeyMatcher never sees mapped keys.
 */

#ifndef CROSSDESK_GUI_KEY_MAPPING_H_
#define CROSSDESK_GUI_KEY_MAPPING_H_

#include <cstddef>
#include <cstdint>

#include <remote_action.h>

#include "features/input/keyboard_platform_support.h"

namespace crossdesk {

struct MappedKeyboardKey {
  int key_code;
  uint32_t scan_code;
  bool extended;
};

constexpr bool IsCtrlCommandSwapVk(int key_code) {
  return key_code == 0x11 ||  // VK_CONTROL (side-neutral)
         key_code == 0xA2 ||  // VK_LCONTROL
         key_code == 0xA3 ||  // VK_RCONTROL
         key_code == 0x5B ||  // VK_LWIN / left Command
         key_code == 0x5C;    // VK_RWIN / right Command
}

inline MappedKeyboardKey MapCtrlCommandKey(int key_code, uint32_t scan_code,
                                           bool extended) {
  switch (key_code) {
    case 0x11:  // VK_CONTROL
    case 0xA2:  // VK_LCONTROL
      return {0x5B, 0x5B, true};  // VK_LWIN
    case 0xA3:                    // VK_RCONTROL
      return {0x5C, 0x5C, true};  // VK_RWIN
    case 0x5B:                    // VK_LWIN
      return {0xA2, 0x1D, false};  // VK_LCONTROL
    case 0x5C:                     // VK_RWIN
      return {0xA3, 0x1D, true};   // VK_RCONTROL
    default:
      return {key_code, scan_code, extended};
  }
}

inline bool CtrlCommandSwapActive(bool requested, HostPlatform controller,
                                  HostPlatform controlled) {
  return requested && CrossPlatformKeyboardSupported(controller, controlled);
}

// Applies the swap to one outgoing action in place. Mouse/text/privacy actions
// are untouched; keyboard key edges keep their flag and keyboard_state keeps
// its sequence and pressed count.
inline void RemapCtrlCommandAction(RemoteAction& action) {
  if (action.type == ControlType::keyboard) {
    const auto mapped = MapCtrlCommandKey(
        static_cast<int>(action.k.key_value), action.k.scan_code,
        action.k.extended);
    action.k.key_value = static_cast<std::size_t>(mapped.key_code);
    action.k.scan_code = mapped.scan_code;
    action.k.extended = mapped.extended;
    return;
  }
  if (action.type != ControlType::keyboard_state) return;
  const std::size_t count =
      action.ks.pressed_count < kMaxKeyboardStateKeys
          ? action.ks.pressed_count
          : kMaxKeyboardStateKeys;
  for (std::size_t index = 0; index < count; ++index) {
    auto& key = action.ks.pressed_keys[index];
    const auto mapped =
        MapCtrlCommandKey(static_cast<int>(key.key_value), key.scan_code,
                          key.extended);
    key.key_value = static_cast<std::size_t>(mapped.key_code);
    key.scan_code = mapped.scan_code;
    key.extended = mapped.extended;
  }
}

}  // namespace crossdesk

#endif

/*
 * @Author: Farlink contributors
 * @Date: 2026-11-29
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * When a stream may offer keyboard controls that only make sense across
 * operating systems. The shortcut-passthrough preference changes how the
 * controller's keyboard is captured, and the wire key mapping is only
 * meaningful when the controller and the controlled desktop use different
 * key conventions. Offering it between two Windows machines (or two Macs)
 * adds a control that cannot change anything, and offering it to or from
 * Linux/mobile peers advertises cross-OS mapping that the backends do not
 * provide. Both cases must hide the whole section, not disable it.
 *
 * Secure attention (Ctrl+Alt+Del, Win+L) is part of the same cross-OS
 * keyboard section, so its rows follow the same pair gate (macOS controller,
 * Windows host). The wire handler and Windows service stay usable outside
 * these menu entries; only the menu rows are hidden.
 */

#ifndef CROSSDESK_GUI_KEYBOARD_PLATFORM_SUPPORT_H_
#define CROSSDESK_GUI_KEYBOARD_PLATFORM_SUPPORT_H_

#include <remote_action.h>

namespace crossdesk {

constexpr HostPlatform LocalHostPlatform() {
#if defined(_WIN32)
  return HostPlatform::Windows;
#elif defined(__APPLE__)
  return HostPlatform::MacOS;
#elif defined(__OHOS__)
  return HostPlatform::HarmonyOS;
#elif defined(__linux__)
  return HostPlatform::Linux;
#else
  return HostPlatform::Unknown;
#endif
}

// True only for a Windows/macOS pair in either direction. Same-platform,
// unknown, Linux and mobile peers must hide the cross-OS keyboard controls.
constexpr bool CrossPlatformKeyboardSupported(HostPlatform controller,
                                              HostPlatform controlled) {
  return (controller == HostPlatform::Windows &&
          controlled == HostPlatform::MacOS) ||
         (controller == HostPlatform::MacOS &&
          controlled == HostPlatform::Windows);
}

// Ctrl+Alt+Del and Win+L are executed by the Windows host service, but the
// control-center rows are part of the cross-OS keyboard section: offer them
// only when a macOS controller drives a Windows host. Same-platform, Linux
// and unknown pairs hide the rows; the wire/service path remains usable.
constexpr bool SecureAttentionSupported(HostPlatform controller,
                                        HostPlatform controlled) {
  return CrossPlatformKeyboardSupported(controller, controlled) &&
         controlled == HostPlatform::Windows;
}

}  // namespace crossdesk

#endif

/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "runtime/cursor_mode_host.h"

#if defined(_WIN32)

#include <windows.h>

#elif defined(__APPLE__)

#include <TargetConditionals.h>

#include <CoreGraphics/CGDirectDisplay.h>
#include <CoreGraphics/CGWindow.h>
#include <CoreGraphics/CoreGraphics.h>

#include <cstdint>

#endif

namespace crossdesk {

bool HostCursorModeCaptureSupported() {
#if defined(_WIN32)
  return true;
#elif defined(__APPLE__) && TARGET_OS_MAC
  return true;
#else
  return false;
#endif
}

#if defined(_WIN32)

bool HostForegroundAppIsFullscreen() {
  const HWND foreground = GetForegroundWindow();
  if (!foreground || !IsWindowVisible(foreground) || IsIconic(foreground)) {
    return false;
  }
  if (foreground == GetShellWindow() || foreground == GetDesktopWindow())
    return false;
  RECT window{};
  if (!GetWindowRect(foreground, &window)) return false;
  const HMONITOR monitor =
      MonitorFromWindow(foreground, MONITOR_DEFAULTTONEAREST);
  MONITORINFO info{};
  info.cbSize = sizeof(info);
  if (!GetMonitorInfoW(monitor, &info)) return false;
  // A maximized window covers only the work area; a full-screen window covers
  // the monitor bounds. Two pixels absorb window-manager shadow rounding.
  constexpr LONG kSlack = 2;
  const RECT& target = info.rcMonitor;
  return window.left <= target.left + kSlack &&
         window.top <= target.top + kSlack &&
         window.right >= target.right - kSlack &&
         window.bottom >= target.bottom - kSlack;
}

#elif defined(__APPLE__) && TARGET_OS_MAC

bool HostForegroundAppIsFullscreen() {
  // One bounded on-screen query in front-to-back order. The first normal
  // application window is the frontmost one; desktop elements and floating
  // panels (menu bar, Dock, overlays) have nonzero layers and are skipped.
  CFArrayRef windows = CGWindowListCopyWindowInfo(
      kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
      kCGNullWindowID);
  if (!windows) return false;

  bool fullscreen = false;
  const CFIndex count = CFArrayGetCount(windows);
  for (CFIndex index = 0; index < count; ++index) {
    CFDictionaryRef window =
        static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(windows, index));
    if (!window) continue;
    int layer = 0;
    CFNumberRef layer_number = static_cast<CFNumberRef>(
        CFDictionaryGetValue(window, kCGWindowLayer));
    if (!layer_number ||
        !CFNumberGetValue(layer_number, kCFNumberIntType, &layer))
      continue;
    if (layer != 0) continue;
    double alpha = 1.0;
    CFNumberRef alpha_number = static_cast<CFNumberRef>(
        CFDictionaryGetValue(window, kCGWindowAlpha));
    if (alpha_number)
      CFNumberGetValue(alpha_number, kCFNumberDoubleType, &alpha);
    if (alpha <= 0.01) continue;

    CGRect bounds{};
    CFDictionaryRef bounds_dictionary = static_cast<CFDictionaryRef>(
        CFDictionaryGetValue(window, kCGWindowBounds));
    if (!bounds_dictionary ||
        !CGRectMakeWithDictionaryRepresentation(bounds_dictionary, &bounds)) {
      continue;
    }

    constexpr CGFloat kSlack = 2;
    uint32_t display_count = 0;
    CGDirectDisplayID displays[16] = {};
    if (CGGetActiveDisplayList(16, displays, &display_count) !=
        kCGErrorSuccess) {
      break;
    }
    for (uint32_t display_index = 0; display_index < display_count;
         ++display_index) {
      const CGRect target = CGDisplayBounds(displays[display_index]);
      if (bounds.origin.x <= target.origin.x + kSlack &&
          bounds.origin.y <= target.origin.y + kSlack &&
          bounds.origin.x + bounds.size.width >=
              target.origin.x + target.size.width - kSlack &&
          bounds.origin.y + bounds.size.height >=
              target.origin.y + target.size.height - kSlack) {
        fullscreen = true;
        break;
      }
    }
    // Only the frontmost normal window decides; an older full-screen window
    // behind the user's current app must not change the policy.
    break;
  }

  CFRelease(windows);
  return fullscreen;
}

#else

bool HostForegroundAppIsFullscreen() { return false; }

#endif

}  // namespace crossdesk

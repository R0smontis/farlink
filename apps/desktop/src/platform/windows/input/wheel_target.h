#pragma once

#include <windows.h>
#include "features/input/trackpad_scroll_policy.h"

namespace crossdesk {

// Prefer the hovered child (e.g. Device Manager's tree) over the foreground
// window. Explorer's item view can be DirectUI or XAML, so check its
// CabinetWClass / ExploreWClass root, not generic child classes shared by
// other applications. Keep the actual child as the accumulator key.
inline uintptr_t WheelNotchTargetForWindow(HWND target) {
  if (!target) return 0;
  wchar_t name[64]{};
  for (HWND w : {target, GetAncestor(target, GA_ROOT)}) {
    if (w && GetClassNameW(w, name, 64) &&
        WindowsPixelWheelAccumulator::NeedsWholeNotches(name))
      return reinterpret_cast<uintptr_t>(target);
  }
  return 0;
}

inline uintptr_t WheelNotchTarget(POINT point) {
  return WheelNotchTargetForWindow(WindowFromPoint(point));
}

}  // namespace crossdesk

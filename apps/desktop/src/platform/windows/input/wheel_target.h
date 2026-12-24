#pragma once

#include <windows.h>
#include "features/input/trackpad_scroll_policy.h"

namespace crossdesk {

// Prefer the hovered child (e.g. Device Manager's tree) over the foreground
// window. No process names or window titles are needed for this decision.
inline uintptr_t WheelNotchTarget(POINT point) {
  HWND target = WindowFromPoint(point);
  if (!target) return 0;
  wchar_t name[64]{};
  for (HWND w : {target, GetAncestor(target, GA_ROOT)}) {
    if (w && GetClassNameW(w, name, 64) &&
        WindowsPixelWheelAccumulator::NeedsWholeNotches(name))
      return reinterpret_cast<uintptr_t>(target);
  }
  return 0;
}

}  // namespace crossdesk

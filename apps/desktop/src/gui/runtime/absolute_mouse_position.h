#ifndef CROSSDESK_ABSOLUTE_MOUSE_POSITION_H_
#define CROSSDESK_ABSOLUTE_MOUSE_POSITION_H_

#include <algorithm>
#include <vector>

#include "display_info.h"

namespace crossdesk {

// Convert normalized display coordinates to inclusive physical pixel points.
// The normalized endpoint 1.0 is the last pixel in the display, not the
// exclusive right/bottom edge used by the display rectangle.
inline bool BuildAbsoluteMousePosition(
    const std::vector<DisplayInfo>& displays, int display_index,
    float normalized_x, float normalized_y, int* absolute_x_out,
    int* absolute_y_out) {
  if (absolute_x_out == nullptr || absolute_y_out == nullptr ||
      display_index < 0 || display_index >= static_cast<int>(displays.size())) {
    return false;
  }

  const DisplayInfo& display = displays[display_index];
  if (display.width <= 0 || display.height <= 0) return false;

  const float clamped_x = std::clamp(normalized_x, 0.0f, 1.0f);
  const float clamped_y = std::clamp(normalized_y, 0.0f, 1.0f);
  *absolute_x_out = static_cast<int>(clamped_x * (display.width - 1)) +
                    display.left;
  *absolute_y_out = static_cast<int>(clamped_y * (display.height - 1)) +
                    display.top;
  return true;
}

}  // namespace crossdesk

#endif  // CROSSDESK_ABSOLUTE_MOUSE_POSITION_H_

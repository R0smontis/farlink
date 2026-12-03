/*
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_CURSOR_CAPTURE_RECT_H_
#define CROSSDESK_CURSOR_CAPTURE_RECT_H_

#include <cstdint>

namespace crossdesk {

// Pointer icon bounds in capture-local pixels. The origin can be negative
// when the pointer is clipped by the captured monitor edge.
struct CursorCaptureRect {
  int64_t x = 0;
  int64_t y = 0;
  int64_t width = 0;
  int64_t height = 0;
};

// Clips an icon rectangle to the capture surface. Returns false when the icon
// is completely outside or any size is empty. The CPU cursor compositor and
// the device-side overlay share this helper so both apply identical clipping,
// hotspot handling and edge behavior.
inline bool ClipCursorToCapture(int64_t icon_x, int64_t icon_y,
                                int64_t icon_width, int64_t icon_height,
                                int64_t capture_width, int64_t capture_height,
                                CursorCaptureRect* clipped) {
  if (!clipped || icon_width <= 0 || icon_height <= 0 ||
      capture_width <= 0 || capture_height <= 0) {
    return false;
  }
  const int64_t left = icon_x > 0 ? icon_x : 0;
  const int64_t top = icon_y > 0 ? icon_y : 0;
  const int64_t right =
      icon_x + icon_width < capture_width ? icon_x + icon_width : capture_width;
  const int64_t bottom = icon_y + icon_height < capture_height
                             ? icon_y + icon_height
                             : capture_height;
  if (right <= left || bottom <= top) return false;
  clipped->x = left;
  clipped->y = top;
  clipped->width = right - left;
  clipped->height = bottom - top;
  return true;
}

}  // namespace crossdesk

#endif  // CROSSDESK_CURSOR_CAPTURE_RECT_H_

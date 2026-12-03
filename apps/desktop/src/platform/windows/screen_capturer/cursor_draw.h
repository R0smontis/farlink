/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-16
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CURSOR_DRAW_H_
#define _CURSOR_DRAW_H_

#include <windows.h>

#include <cstdint>

#include "cursor_capture_rect.h"

namespace crossdesk {

struct CursorIconBounds {
  int width = 0;
  int height = 0;
  int hotspot_x = 0;
  int hotspot_y = 0;
};

// Reads the pointer bitmap metrics and hotspot. GetIconInfo returns owned
// copies of the color and mask bitmaps, so they are released immediately.
inline bool GetCursorIconBounds(const CURSORINFO& cursor,
                                CursorIconBounds* bounds) {
  if (!bounds || !(cursor.flags & CURSOR_SHOWING) || !cursor.hCursor)
    return false;
  struct CursorIconInfo : ICONINFO {
    CursorIconInfo() : ICONINFO{} {}
    ~CursorIconInfo() {
      if (hbmColor) DeleteObject(hbmColor);
      if (hbmMask) DeleteObject(hbmMask);
    }
  } icon;
  if (!GetIconInfo(cursor.hCursor, &icon)) return false;
  BITMAP bitmap{};
  if (!GetObject(icon.hbmColor ? icon.hbmColor : icon.hbmMask, sizeof(bitmap),
                 &bitmap)) {
    return false;
  }
  bounds->width = bitmap.bmWidth;
  bounds->height = icon.hbmColor ? bitmap.bmHeight : bitmap.bmHeight / 2;
  bounds->hotspot_x = static_cast<int>(icon.xHotspot);
  bounds->hotspot_y = static_cast<int>(icon.yHotspot);
  return bounds->width > 0 && bounds->height > 0;
}

// ptScreenPos is the input hotspot; DrawIconEx expects the bitmap's top-left.
// origin receives that bitmap origin in capture-local coordinates, which can
// be negative for a pointer clipped by a monitor edge.
inline bool CursorIntersectsCapture(const CURSORINFO& cursor, int left, int top,
                                    int width, int height,
                                    POINT* origin = nullptr) {
  CursorIconBounds bounds;
  if (!GetCursorIconBounds(cursor, &bounds)) return false;
  const int64_t x =
      static_cast<int64_t>(cursor.ptScreenPos.x) - left - bounds.hotspot_x;
  const int64_t y =
      static_cast<int64_t>(cursor.ptScreenPos.y) - top - bounds.hotspot_y;
  CursorCaptureRect clipped;
  if (!ClipCursorToCapture(x, y, bounds.width, bounds.height, width, height,
                           &clipped)) {
    return false;
  }
  if (origin) {
    *origin = {static_cast<LONG>(x), static_cast<LONG>(y)};
  }
  return true;
}

inline bool DrawCursorInCapture(HDC dc, const CURSORINFO& cursor, int left,
                                int top, int width, int height) {
  POINT origin{};
  return CursorIntersectsCapture(cursor, left, top, width, height, &origin) &&
         DrawIconEx(dc, origin.x, origin.y, cursor.hCursor, 0, 0, 0, nullptr,
                    DI_NORMAL) != FALSE;
}

}  // namespace crossdesk

#endif  // _CURSOR_DRAW_H_

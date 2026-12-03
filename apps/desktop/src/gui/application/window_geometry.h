/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-04
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOW_GEOMETRY_H_
#define _WINDOW_GEOMETRY_H_

#include <algorithm>

namespace crossdesk::window_geometry {

struct PhysicalRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

struct PhysicalSize {
  int width = 0;
  int height = 0;
};

struct PhysicalPosition {
  int x = 0;
  int y = 0;
};

constexpr PhysicalSize FitSize(const PhysicalSize& available,
                               const PhysicalSize& requested,
                               const PhysicalSize& minimum) {
  return {
      std::max(minimum.width, std::min(available.width, requested.width)),
      std::max(minimum.height, std::min(available.height, requested.height)),
  };
}

constexpr PhysicalPosition ClampPosition(const PhysicalRect& bounds,
                                         const PhysicalSize& size,
                                         const PhysicalPosition& position) {
  return {
      std::clamp(position.x, bounds.x,
                 bounds.x + std::max(0, bounds.width - size.width)),
      std::clamp(position.y, bounds.y,
                 bounds.y + std::max(0, bounds.height - size.height)),
  };
}

constexpr PhysicalPosition CenteredPosition(const PhysicalRect& bounds,
                                            const PhysicalSize& size) {
  return {
      bounds.x + (bounds.width - std::min(bounds.width, size.width)) / 2,
      bounds.y + (bounds.height - std::min(bounds.height, size.height)) / 2,
  };
}

constexpr PhysicalPosition BottomRightPosition(const PhysicalRect& bounds,
                                               const PhysicalSize& size) {
  return {
      bounds.x + std::max(0, bounds.width - size.width),
      bounds.y + std::max(0, bounds.height - size.height),
  };
}

}  // namespace crossdesk::window_geometry

#endif
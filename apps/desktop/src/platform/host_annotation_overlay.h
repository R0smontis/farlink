/*
 * @Author: Farlink contributors
 * @Date: 2026-12-16
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Host-side overlay for remote annotation strokes. Strokes received from an
 * authorized controller are rendered on the host's own display by a
 * click-through, non-activating overlay window. Implementations are
 * per-platform; the host runtime calls these functions from transport
 * callbacks, so every implementation must be thread-safe.
 */

#ifndef CROSSDESK_PLATFORM_HOST_ANNOTATION_OVERLAY_H_
#define CROSSDESK_PLATFORM_HOST_ANNOTATION_OVERLAY_H_

#include <cstdint>
#include <vector>

namespace crossdesk {

struct HostAnnotationPoint {
  double x = 0.0;
  double y = 0.0;
};

struct HostAnnotationStroke {
  uint32_t color_argb = 0xFFFF3B30u;
  float width = 3.5f;
  std::vector<HostAnnotationPoint> points;
};

// Adds one stroke mapped to the target display's bounds in desktop
// coordinates (left/top origin, width/height positive). Points are normalized
// to [0, 1] relative to those bounds.
void HostAnnotationAddStroke(int display_left, int display_top,
                             int display_width, int display_height,
                             const HostAnnotationStroke& stroke);
// Removes the most recently added stroke and repaints (or hides if empty).
void HostAnnotationUndo();
// Removes every stroke and hides the overlay window.
void HostAnnotationClear();

}  // namespace crossdesk

#endif  // CROSSDESK_PLATFORM_HOST_ANNOTATION_OVERLAY_H_

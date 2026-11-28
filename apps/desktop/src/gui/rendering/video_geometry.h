/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VIDEO_GEOMETRY_H_
#define _VIDEO_GEOMETRY_H_

#include <algorithm>
#include <cmath>
#include <optional>

namespace crossdesk {

struct VideoPoint {
  float x;
  float y;
};

// Letterboxed image in the same logical pixels as the incoming pointer.
struct VideoContentRect {
  double left, top, width, height;

  static std::optional<VideoContentRect> Fit(float width, float height,
                                             int video_width, int video_height) {
    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0 ||
        video_width <= 0 || video_height <= 0) return std::nullopt;
    const double scale = std::min(double(width) / video_width, double(height) / video_height);
    const double w = video_width * scale, h = video_height * scale;
    return VideoContentRect{(width - w) / 2, (height - h) / 2, w, h};
  }

  std::optional<VideoPoint> Normalize(float x, float y) const {
    if (!(x >= left && x <= left + width && y >= top && y <= top + height))
      return std::nullopt;
    return VideoPoint{float((x - left) / width), float((y - top) / height)};
  }

  VideoPoint Local(VideoPoint normalized) const {
    return {float(left + normalized.x * width), float(top + normalized.y * height)};
  }
};


}  // namespace crossdesk

#endif
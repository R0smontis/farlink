#ifndef _VIDEO_QUALITY_PRESET_H_
#define _VIDEO_QUALITY_PRESET_H_

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "remote_action.h"
#include "video_quality_limits.h"

namespace crossdesk {

// Combine an anchored quality preset bound with an optional adaptive long-edge
// ceiling. When adaptive_resolution is false, interactive_long_edge is ignored
// so the stream stays locked to the anchored preset ceiling.
inline std::pair<int, int> ResolveStreamResolutionBound(
    VideoQualityPreset preset, int source_width, int source_height,
    bool adaptive_resolution, int interactive_long_edge) {
  const auto anchored =
      VideoQualityPresetBound(preset, source_width, source_height);
  if (!adaptive_resolution || interactive_long_edge <= 0) {
    return anchored;
  }
  if (anchored.first <= 0 || anchored.second <= 0) {
    return {interactive_long_edge, interactive_long_edge};
  }
  return {std::min(anchored.first, interactive_long_edge),
          std::min(anchored.second, interactive_long_edge)};
}

// Find the host display's highest supported mode (falling back to current mode
// or received video dimensions).
inline DisplayResolution HighestSupportedDisplayResolution(
    const DisplayResolutionInfo& display, int fallback_width = 0,
    int fallback_height = 0) {
  DisplayResolution best{};
  int64_t best_area = 0;
  const auto consider = [&](int width, int height) {
    if (width < 2 || height < 2) return;
    const int64_t area = static_cast<int64_t>(width) * height;
    if (area > best_area) {
      best_area = area;
      best = {width, height};
    }
  };
  for (const auto& mode : display.modes) {
    consider(mode.width, mode.height);
  }
  consider(display.current.width, display.current.height);
  if (best_area == 0) {
    consider(fallback_width, fallback_height);
  }
  return best;
}

// Resolve the host display's active resolution for quality-ladder ceilings:
// prefer display.current, then actual received video dimensions, and only fall
// back to highest supported mode when neither is available.
inline DisplayResolution ActiveDisplayResolution(
    const DisplayResolutionInfo& display, int fallback_width = 0,
    int fallback_height = 0) {
  if (display.current.width >= 2 && display.current.height >= 2) {
    return display.current;
  }
  if (fallback_width >= 2 && fallback_height >= 2) {
    return {fallback_width, fallback_height};
  }
  return HighestSupportedDisplayResolution(display, 0, 0);
}

inline std::string FormatResolutionTierTag(int width, int height) {
  if (width < 2 || height < 2) return {};
  const int short_edge = std::min(width, height);
  const int long_edge = std::max(width, height);
  if (short_edge >= 4320 || long_edge >= 7680) return "8K";
  if (short_edge >= 3384 || long_edge >= 6016) return "6K";
  if (short_edge >= 2880 || long_edge >= 5120) return "5K";
  if (short_edge >= 2160 || long_edge >= 3840) return "4K";
  if (short_edge >= 1440 || long_edge >= 2560) return "2K";
  if (short_edge >= 1080) return "1080P";
  if (short_edge >= 720) return "720P";
  return std::to_string(short_edge) + "P";
}

inline std::string FormatOriginalQualityPresetLabel(
    const DisplayResolutionInfo& display, int fallback_width = 0,
    int fallback_height = 0) {
  const auto active =
      ActiveDisplayResolution(display, fallback_width, fallback_height);
  const auto tag = FormatResolutionTierTag(active.width, active.height);
  if (tag.empty()) return "原画";
  return "原画 (" + tag + ")";
}

struct VideoQualityPresetOption {
  VideoQualityPreset preset = VideoQualityPreset::kOriginal;
  std::string label;
};

// A preset has its own bitrate even when the source is smaller. Keep all
// five controls and apply the size limit independently, without upscaling.
inline std::vector<VideoQualityPresetOption> BuildAvailableVideoQualityPresets(
    const DisplayResolutionInfo& display, int fallback_width = 0,
    int fallback_height = 0) {
  const auto label = FormatOriginalQualityPresetLabel(display, fallback_width, fallback_height);
  return {{VideoQualityPreset::kOriginalPlus, "原画+" + label.substr(std::string("原画").size())},
          {VideoQualityPreset::kOriginal, label},
          {VideoQualityPreset::kUltraHd, "超清 (2K)"},
          {VideoQualityPreset::kHd, "高清 (1080P)"},
          {VideoQualityPreset::kSd, "标清 (720P)"}};
}

}  // namespace crossdesk

#endif

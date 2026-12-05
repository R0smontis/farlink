#ifndef _VIDEO_QUALITY_PRESET_H_
#define _VIDEO_QUALITY_PRESET_H_

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "remote_action.h"

namespace crossdesk {

// Anchored video quality presets. Each preset anchors the maximum encoded
// stream resolution to a concrete ceiling (or the host display's native
// resolution for kOriginal). When adaptive_resolution is disabled (default),
// neither low bitrate nor congestion nor bitrate caps downscale below this
// ceiling.
enum class VideoQualityPreset : int {
  kOriginal = 0,  // Host display's native / highest supported resolution
  kUltraHd = 1,   // 2K (2560x1440 on 16:9; 1440p short edge)
  kHd = 2,        // 1080p (1920x1080 on 16:9; 1080p short edge)
  kSd = 3,        // 720p (1280x720 on 16:9; 720p short edge)
  kSmooth = 4,    // 480p (854x480 on 16:9; 480p short edge)
};

inline constexpr int kVideoQualityPresetCount = 5;

inline VideoQualityPreset ClampVideoQualityPreset(int raw) {
  if (raw < static_cast<int>(VideoQualityPreset::kOriginal) ||
      raw >= kVideoQualityPresetCount) {
    return VideoQualityPreset::kOriginal;
  }
  return static_cast<VideoQualityPreset>(raw);
}

inline int VideoQualityPresetWireQuality(VideoQualityPreset preset) {
  switch (preset) {
    case VideoQualityPreset::kOriginal:
    case VideoQualityPreset::kUltraHd:
      return 2;  // High
    case VideoQualityPreset::kHd:
      return 1;  // Medium
    case VideoQualityPreset::kSd:
    case VideoQualityPreset::kSmooth:
      return 0;  // Low
  }
  return 2;
}

inline int VideoQualityPresetShortEdge(VideoQualityPreset preset) {
  switch (preset) {
    case VideoQualityPreset::kOriginal:
      return 0;
    case VideoQualityPreset::kUltraHd:
      return 1440;
    case VideoQualityPreset::kHd:
      return 1080;
    case VideoQualityPreset::kSd:
      return 720;
    case VideoQualityPreset::kSmooth:
      return 480;
  }
  return 0;
}

// Compute the orientation-aware (width, height) wire ceiling for an anchored
// quality preset. {0, 0} means no downscale ceiling (full native pixels).
// Never upscales a host display that is already at or below the preset ceiling.
inline std::pair<int, int> VideoQualityPresetBound(VideoQualityPreset preset,
                                                   int source_width,
                                                   int source_height) {
  const int target_short = VideoQualityPresetShortEdge(preset);
  if (target_short <= 0) return {0, 0};

  if (source_width < 2 || source_height < 2) {
    switch (preset) {
      case VideoQualityPreset::kUltraHd:
        return {2560, 1440};
      case VideoQualityPreset::kHd:
        return {1920, 1080};
      case VideoQualityPreset::kSd:
        return {1280, 720};
      case VideoQualityPreset::kSmooth:
        return {854, 480};
      case VideoQualityPreset::kOriginal:
        return {0, 0};
    }
  }

  const int source_short = std::min(source_width, source_height);
  if (source_short <= target_short) return {0, 0};

  const double scale =
      static_cast<double>(target_short) / static_cast<double>(source_short);
  const auto round_even = [](double value) {
    return std::max(2, static_cast<int>(std::lround(value / 2.0)) * 2);
  };
  return {round_even(source_width * scale), round_even(source_height * scale)};
}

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

// Map presets at or above the host's active short edge back to kOriginal so
// UI selection and wire quality stay consistent when switching hosts/modes.
inline VideoQualityPreset NormalizeVideoQualityPresetForSource(
    VideoQualityPreset preset, int source_width, int source_height) {
  const int target_short = VideoQualityPresetShortEdge(preset);
  if (target_short <= 0 || source_width < 2 || source_height < 2) {
    return preset;
  }
  if (std::min(source_width, source_height) <= target_short) {
    return VideoQualityPreset::kOriginal;
  }
  return preset;
}

// Build a strictly monotonic resolution ladder for the host's active display:
// always starts with 原画 (<active_tag>), followed only by downscale tiers
// strictly below the active short edge (or all tiers when dimensions are not
// yet known).
inline std::vector<VideoQualityPresetOption> BuildAvailableVideoQualityPresets(
    const DisplayResolutionInfo& display, int fallback_width = 0,
    int fallback_height = 0) {
  const auto active =
      ActiveDisplayResolution(display, fallback_width, fallback_height);
  const int source_short =
      (active.width >= 2 && active.height >= 2)
          ? std::min(active.width, active.height)
          : 0;
  std::vector<VideoQualityPresetOption> options;
  options.reserve(kVideoQualityPresetCount);
  options.push_back({VideoQualityPreset::kOriginal,
                     FormatOriginalQualityPresetLabel(display, fallback_width,
                                                      fallback_height)});
  struct FixedTier {
    VideoQualityPreset preset;
    const char* label;
  };
  static constexpr FixedTier kFixedTiers[] = {
      {VideoQualityPreset::kUltraHd, "超清 (2K)"},
      {VideoQualityPreset::kHd, "高清 (1080P)"},
      {VideoQualityPreset::kSd, "标清 (720P)"},
      {VideoQualityPreset::kSmooth, "流畅 (480P)"},
  };
  for (const auto& tier : kFixedTiers) {
    if (source_short == 0 ||
        VideoQualityPresetShortEdge(tier.preset) < source_short) {
      options.push_back({tier.preset, tier.label});
    }
  }
  return options;
}
}  // namespace crossdesk

#endif

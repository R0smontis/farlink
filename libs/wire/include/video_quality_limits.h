// Common limits for desktop and mobile video subscriptions.
#pragma once

#include <algorithm>
#include <cmath>
#include <utility>
#include <string>
#include <cstdint>

namespace crossdesk {

// Anchored video quality presets. Each preset anchors the maximum encoded
// stream resolution to a concrete ceiling (or the host display's native
// resolution for kOriginal). When adaptive_resolution is disabled (default),
// neither low bitrate nor congestion nor bitrate caps downscale below this
// ceiling.
enum class VideoQualityPreset : int {
  kOriginalPlus = 0,
  kOriginal = 1,
  kUltraHd = 2,
  kHd = 3,
  kSd = 4,
};

inline constexpr int kVideoQualityPresetCount = 5;

inline constexpr VideoQualityPreset ClampVideoQualityPreset(int raw) {
  return raw >= 0 && raw < kVideoQualityPresetCount
             ? static_cast<VideoQualityPreset>(raw)
             : VideoQualityPreset::kOriginalPlus;
}

inline constexpr int VideoQualityPresetBitrate(VideoQualityPreset preset) {
  constexpr int mbps[] = {60, 30, 14, 8, 1};
  return mbps[static_cast<int>(ClampVideoQualityPreset(static_cast<int>(preset)))] * 1'000'000;
}

inline constexpr int VideoQualityPresetWireQuality(VideoQualityPreset preset) {
  if (preset == VideoQualityPreset::kSd) return 0;
  if (preset == VideoQualityPreset::kHd) return 1;
  return 2;
}

inline constexpr int VideoQualityPresetShortEdge(VideoQualityPreset preset) {
  switch (preset) {
    case VideoQualityPreset::kUltraHd: return 1440;
    case VideoQualityPreset::kHd: return 1080;
    case VideoQualityPreset::kSd: return 720;
    default: return 0;
  }
}

// Compute the orientation-aware (width, height) wire ceiling for an anchored
// quality preset. {0, 0} means no downscale ceiling (full native pixels).
// Never upscales a host display that is already at or below the preset ceiling.
inline std::pair<int, int> VideoQualityPresetBound(VideoQualityPreset preset,
                                                   int source_width,
                                                   int source_height, bool mirrored_source = false) {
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
      case VideoQualityPreset::kOriginalPlus:
      case VideoQualityPreset::kOriginal:
        return {0, 0};
    }
  }

  const int source_short = std::min(source_width, source_height);
  // Android's surface geometry can describe the previous encoded stream.
  // Sending 0/0 on a step up would remove the ceiling altogether. Give the
  // mirror its actual bound and let it fit against the physical display.
  if (source_short <= target_short && !mirrored_source) return {0, 0};

  const double scale =
      std::min(static_cast<double>(target_short) / source_short,
               16384.0 / std::max(source_width, source_height));
  const auto round_even = [](double value) {
    return std::max(2, static_cast<int>(std::lround(value / 2.0)) * 2);
  };
  return {round_even(source_width * scale), round_even(source_height * scale)};
}

// Rotate a user-selected bounding box along with a portrait screen. The
// sender fits within this rectangle without stretching or enlarging it.
inline std::pair<int, int> VideoSubscriptionBound(VideoQualityPreset preset,
                                                  int source_width, int source_height,
                                                  int custom_width, int custom_height,
                                                  bool mirrored_source = false) {
  if (custom_width <= 0 || custom_height <= 0)
    return VideoQualityPresetBound(preset, source_width, source_height, mirrored_source);
  if (source_width > 0 && source_height > 0 &&
      (source_height > source_width) != (custom_height > custom_width))
    std::swap(custom_width, custom_height);
  return {custom_width, custom_height};
}

// Keep the wire JSON dependency inside the archive. The iOS Objective-C++
// bridge links this archive and only has the public headers on its path.
struct ViewerVideoLimits {
  int preset, frame_rate, bitrate_bps;
  int custom_width, custom_height;
  int source_width, source_height;
  bool high_rate, audio, watch_only;
};
std::string BuildViewerSubscription(const ViewerVideoLimits& limits, uint32_t request_id);

}  // namespace crossdesk

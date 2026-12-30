#include "video_quality_limits.h"

#include "preview_subscription.h"

namespace crossdesk {

std::string BuildViewerSubscription(const ViewerVideoLimits& v, uint32_t request_id) {
  if (v.preset < 0 || v.preset >= kVideoQualityPresetCount ||
      !IsValidCustomVideoFrameRate(v.frame_rate) || !request_id ||
      v.bitrate_bps < 0 || v.bitrate_bps > 500'000'000 ||
      !PreviewSubscription::ValidResolution(v.custom_width, v.custom_height) ||
      ((v.custom_width | v.custom_height) & 1) ||
      (!v.bitrate_bps && v.custom_width)) return {};
  const auto tier = ClampVideoQualityPreset(v.preset);
  const int fps = NegotiatedVideoFrameRate(NearestVideoFrameRateTier(v.frame_rate), v.high_rate);
  auto demand = PreviewSubscription::Interactive(
      v.bitrate_bps ? 2 : VideoQualityPresetWireQuality(tier), fps, 1, v.audio);
  demand.version = 2;
  demand.request_id = request_id;
  demand.adaptive_resolution = false;
  if (v.high_rate && v.frame_rate != fps) demand.custom_frame_rate = v.frame_rate;
  demand.max_bitrate_bps = v.bitrate_bps ? v.bitrate_bps : VideoQualityPresetBitrate(tier);
  const auto bound = VideoSubscriptionBound(v.bitrate_bps ? VideoQualityPreset::kOriginal : tier,
      v.source_width, v.source_height, v.custom_width, v.custom_height, true);
  demand.width = bound.first;
  demand.height = bound.second;
  auto fields = demand.ToJson();
  fields["watch_only"] = v.watch_only;
  return fields.dump();
}

}  // namespace crossdesk

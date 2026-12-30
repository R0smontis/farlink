#ifndef CROSSDESK_RUNTIME_RELAY_QUALITY_H_
#define CROSSDESK_RUNTIME_RELAY_QUALITY_H_

#include <algorithm>

#include "features/settings/video_quality_preset.h"
#include "runtime/remote_session.h"

namespace crossdesk {

// Bootstrap a metered relay while its per-device profile is loading.
struct RelayQuality {
  static constexpr VideoQualityPreset kPreset = VideoQualityPreset::kSd;
  static constexpr int kFrameRate = 30;
  static constexpr int kBitrateCapBps = VideoQualityPresetBitrate(kPreset);

  static bool Throttled(const gui_detail::RemoteSession& session) {
    return !session.relay_profile_applied_.load() &&
           session.traversal_mode_.load() == MiniRtcTraversalMode::MiniRtcTraversalRelay;
  }

  static int BitrateCapBps(int requested_bps) {
    return requested_bps > 0 ? std::min(requested_bps, kBitrateCapBps) : kBitrateCapBps;
  }
};

}  // namespace crossdesk

#endif

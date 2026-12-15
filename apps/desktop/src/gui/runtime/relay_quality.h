#ifndef CROSSDESK_RUNTIME_RELAY_QUALITY_H_
#define CROSSDESK_RUNTIME_RELAY_QUALITY_H_

#include <algorithm>

#include "features/settings/video_quality_preset.h"
#include "runtime/remote_session.h"

namespace crossdesk {

// Smart mode uses the metered relay only when no direct path exists. The
// controller then demands an economical stream from the host. The saved
// preset, frame rate and bitrate cap are never rewritten, so the next
// subscription on a direct path requests them again.
struct RelayQuality {
  static constexpr VideoQualityPreset kPreset = VideoQualityPreset::kSmooth;
  static constexpr int kFrameRate = 30;
  static constexpr int kBitrateCapBps = 3'000'000;

  static bool Throttled(const gui_detail::RemoteSession& session) {
    return session.requested_connection_mode_ == "auto" &&
           session.traversal_mode_.load() == MiniRtcTraversalMode::MiniRtcTraversalRelay;
  }

  static int BitrateCapBps(int requested_bps) {
    return requested_bps > 0 ? std::min(requested_bps, kBitrateCapBps) : kBitrateCapBps;
  }
};

}  // namespace crossdesk

#endif

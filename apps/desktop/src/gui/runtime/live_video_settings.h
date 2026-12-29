#pragma once

#include <cstdint>
#include <optional>
#include <remote_action.h>
#include <video_frame_rate.h>

namespace crossdesk {

// Hosts without deskhub_preview (notably Android) use video_settings for
// the whole session. Keep the last request separate from the host's result:
// a device may legitimately accept 120 at 60, without needing another resize.
class LiveVideoSettings {
 public:
  std::optional<VideoSettings> Next(int quality, int requested, bool high_fps,
                                    double refresh_hz, uint64_t now_ms) {
    const int tier = IsValidVideoFrameRate(requested)
                         ? requested : NearestVideoFrameRateTier(requested);
    const int fps = EffectiveVideoFrameRate(tier, high_fps, refresh_hz);
    if (last_.frame_rate == fps && last_.quality == quality) {
      if (!pending_ || now_ms - sent_at_ < 3000) return std::nullopt;
      if (retried_) {
        pending_ = false;
        return std::nullopt;
      }
      retried_ = true;
    } else {
      retried_ = false;
    }
    constexpr auto adaptive = static_cast<uint8_t>(VideoAdaptiveResolutionMode::kDisabled);
    if (!++sequence_) ++sequence_;
    last_ = {quality, fps, EffectiveDegradationPreference(fps, adaptive),
             sequence_, false, adaptive};
    pending_ = true;
    sent_at_ = now_ms;
    return last_;
  }

  bool Acknowledge(const VideoSettings& reply) {
    if (!pending_ || reply.request_id != last_.request_id) return false;
    pending_ = false;
    return true;
  }

  void Reset() {
    last_ = {};
    pending_ = retried_ = false;
    // Never reuse an outstanding id across reconnects.
  }

 private:
  VideoSettings last_{};
  uint32_t sequence_ = 0;
  uint64_t sent_at_ = 0;
  bool pending_ = false;
  bool retried_ = false;
};

}  // namespace crossdesk

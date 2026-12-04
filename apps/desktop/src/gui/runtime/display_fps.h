/*
 * Copyright (c) 2026 Farlink contributors
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

#ifndef _DISPLAY_FPS_H_
#define _DISPLAY_FPS_H_

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>

namespace crossdesk::gui_detail {

// Presentation-only output FPS estimator for the stream network status bar and
// HUD overlay. Raw wire/presentation diagnostics live in VideoLatencyStats and
// ReceivedVideoStats and are never altered by this estimator.
//
// Remote desktop pipelines aggressively suppress unchanged frames (host
// dirty-frame capture in DXGI/WGC/SCK and MiniRTC's ZeroHzFrameDetector, which
// drops static frames down to 2 Hz heartbeats or 0 Hz). Counting raw wire
// frames in a 1 s bucket makes a healthy, smooth 60/120 Hz desktop display
// ugly values like "0 fps", "2 fps", "14 fps", or "59 fps" (due to integer
// truncation against 16 ms UI timer jitter).
//
// This estimator reports effective output FPS instead:
//   1. Disconnected, no frame displayed, or link stalled -> 0.
//   2. Active video packet loss -> immediate raw delivered FPS (never hides
//      real network degradation).
//   3. Sustained continuous motion genuinely running below target cadence
//      (e.g. a 42 fps game on a 60 fps tier, or an 82 fps bottleneck on a
//      120 fps tier) -> smoothed actual delivered FPS after brief hysteresis.
//   4. Healthy full-speed motion, static/0 Hz throttling, DXGI 65 ms static
//      refresh, or intermittent desktop bursts -> stable effective output
//      cadence (min(applied stream tier, local display refresh, observed
//      host refresh cap when proven)).
class DisplayFpsEstimator {
 public:
  using Clock = std::chrono::steady_clock;

  struct Input {
    bool connected = false;
    bool has_frame = false;
    // Active negotiated stream FPS tier (e.g. 30, 60, 90, 120, 144).
    int target_fps = 60;
    // Local display refresh rate in Hz (<= 0 when unknown).
    double display_refresh_hz = 0.0;
    // Active remote display index; changes clear any learned host refresh cap.
    int selected_display = 0;
    // True once a recent transport report is present.
    bool has_net_report = false;
    // True while smoothed transport RTT is fresh (< 3 s).
    bool has_recent_rtt = false;
    // True while cumulative inbound RTP traffic grew recently (< 12 s).
    bool peer_traffic_live = false;
    // Latest reporting interval video loss fraction in [0, 1].
    float video_loss_rate = 0.0f;
    // Latest reporting interval inbound video bitrate (bps).
    uint32_t video_bitrate_bps = 0;
    // Cumulative inbound video RTP packet count.
    uint32_t video_rtp_packets = 0;
  };

  static int EffectiveOutputCeiling(int target_fps, double display_refresh_hz) {
    const int stream_fps = target_fps > 0 ? target_fps : 60;
    if (display_refresh_hz > 0.0 && std::isfinite(display_refresh_hz)) {
      const int display_hz =
          std::max(1, static_cast<int>(std::lround(display_refresh_hz)));
      return std::min(stream_fps, display_hz);
    }
    return stream_fps;
  }

  void RecordPresentedFrame(Clock::time_point now = Clock::now()) {
    if (!has_window_start_) {
      window_start_ = now;
      has_window_start_ = true;
    }
    if (has_last_frame_ && now >= last_frame_at_) {
      const double dt_ms =
          std::chrono::duration<double, std::milli>(now - last_frame_at_)
              .count();
      if (dt_ms <= kActiveGapMs) {
        active_interval_sum_ms_ += dt_ms;
        ++active_interval_count_;
      }
      // Track clean, non-catch-up motion bursts to distinguish e.g. a 60 Hz
      // host display from a 120 Hz host display on a 120 fps tier. Intervals
      // below kMinBurstDtMs indicate jitter-buffer/decoder flush clustering
      // rather than genuine capture cadence and reset the burst run.
      if (dt_ms >= kMinBurstDtMs && dt_ms <= kMaxBurstDtMs) {
        ++burst_run_;
        burst_sum_ms_ += dt_ms;
        if (burst_run_ >= kMinBurstFrames && burst_sum_ms_ >= kMinBurstSpanMs) {
          const double burst_fps =
              static_cast<double>(burst_run_) * 1000.0 / burst_sum_ms_;
          if (burst_fps > peak_burst_fps_) {
            peak_burst_fps_ = burst_fps;
          }
        }
      } else {
        burst_run_ = 0;
        burst_sum_ms_ = 0.0;
      }
    } else if (!has_last_frame_) {
      burst_run_ = 0;
      burst_sum_ms_ = 0.0;
    }
    last_frame_at_ = now;
    has_last_frame_ = true;
    ++window_frames_;
  }

  int Sample(const Input& in, Clock::time_point now = Clock::now()) {
    if (!in.connected || !in.has_frame) {
      Reset();
      return 0;
    }

    const int display_cap =
        (in.display_refresh_hz > 0.0 && std::isfinite(in.display_refresh_hz))
            ? std::max(1, static_cast<int>(std::lround(in.display_refresh_hz)))
            : 0;
    const int stream_fps = in.target_fps > 0 ? in.target_fps : 60;
    const int base_cap =
        display_cap > 0 ? std::min(stream_fps, display_cap) : stream_fps;

    const bool config_changed =
        last_target_fps_ != 0 &&
        (stream_fps != last_target_fps_ || display_cap != last_display_cap_ ||
         in.selected_display != last_selected_display_);
    last_target_fps_ = stream_fps;
    last_display_cap_ = display_cap;
    last_selected_display_ = in.selected_display;

    if (config_changed) {
      host_observed_cap_fps_ = 0;
      peak_burst_fps_ = 0.0;
      under_target_streak_ = 0;
      in_sustained_lower_motion_ = false;
      smoothed_active_fps_ = 0.0;
      burst_run_ = 0;
      burst_sum_ms_ = 0.0;
    }

    if (in.has_recent_rtt || in.peer_traffic_live) {
      has_seen_live_link_ = true;
    }

    // If a proven high-rate burst arrives (e.g. host switched refresh rate or
    // came out of a 60 fps V-Sync game on a 120 Hz screen), lift any learned
    // host refresh cap immediately.
    if (host_observed_cap_fps_ > 0 &&
        peak_burst_fps_ >= static_cast<double>(host_observed_cap_fps_) +
                               kHostCapClearMarginFps) {
      host_observed_cap_fps_ = 0;
    }

    const int nominal_cap =
        host_observed_cap_fps_ > 0
            ? std::min(base_cap, host_observed_cap_fps_)
            : base_cap;

    // Detect a genuine link stall: we previously observed live transport
    // telemetry, both RTT and inbound RTP traffic have now vanished, and no
    // video frame has arrived for at least kLinkStallNoFrameMs.
    const double since_last_frame_ms =
        has_last_frame_ && now >= last_frame_at_
            ? std::chrono::duration<double, std::milli>(now - last_frame_at_)
                  .count()
            : 0.0;
    const bool link_stalled =
        has_seen_live_link_ && !in.has_recent_rtt && !in.peer_traffic_live &&
        (!has_last_frame_ || since_last_frame_ms >= kLinkStallNoFrameMs);
    if (link_stalled) {
      displayed_fps_ = 0;
      in_sustained_lower_motion_ = false;
      under_target_streak_ = 0;
      smoothed_active_fps_ = 0.0;
      window_start_ = now;
      has_window_start_ = true;
      window_frames_ = 0;
      active_interval_sum_ms_ = 0.0;
      active_interval_count_ = 0;
      return 0;
    }

    // Warmup or tier/display change while healthy: reflect the active output
    // ceiling immediately instead of flashing 0 fps for the first second.
    if (!has_window_start_) {
      window_start_ = now;
      has_window_start_ = true;
      if (in.has_net_report) {
        prev_video_rtp_packets_ = in.video_rtp_packets;
        has_prev_video_rtp_packets_ = true;
      }
      displayed_fps_ = nominal_cap;
      return displayed_fps_;
    }
    if (displayed_fps_ == 0 || config_changed) {
      displayed_fps_ = nominal_cap;
    }

    const double elapsed_ms =
        std::chrono::duration<double, std::milli>(now - window_start_).count();
    if (elapsed_ms < kWindowMs) {
      if (in.has_net_report && !has_prev_video_rtp_packets_) {
        prev_video_rtp_packets_ = in.video_rtp_packets;
        has_prev_video_rtp_packets_ = true;
      }
      if (displayed_fps_ > nominal_cap) {
        displayed_fps_ = nominal_cap;
      }
      return displayed_fps_;
    }

    // Evaluate completed >= 1 s window.
    const double raw_fps =
        static_cast<double>(window_frames_) * 1000.0 / elapsed_ms;
    const double active_coverage =
        std::clamp(active_interval_sum_ms_ / elapsed_ms, 0.0, 1.0);
    const uint32_t video_packets_delta =
        !has_prev_video_rtp_packets_
            ? in.video_rtp_packets
            : (in.video_rtp_packets >= prev_video_rtp_packets_
                   ? (in.video_rtp_packets - prev_video_rtp_packets_)
                   : in.video_rtp_packets);
    if (in.has_net_report) {
      prev_video_rtp_packets_ = in.video_rtp_packets;
      has_prev_video_rtp_packets_ = true;
    }

    const bool loss_significant =
        in.has_net_report && std::isfinite(in.video_loss_rate) &&
        ((in.video_loss_rate >= 0.02f && video_packets_delta >= 12) ||
         (in.video_loss_rate >= 0.05f && video_packets_delta >= 4));

    // Snap threshold: minor timer/window-boundary variance within ~4% (or at
    // least 2.5 fps) of nominal_cap resolves cleanly to nominal_cap.
    const double snap_margin =
        std::max(2.5, static_cast<double>(nominal_cap) * 0.04);
    const double under_margin =
        std::max(3.5, static_cast<double>(nominal_cap) * 0.06);
    const double snap_floor = static_cast<double>(nominal_cap) - snap_margin;
    const double under_ceiling =
        static_cast<double>(nominal_cap) - under_margin;

    // Continuous active motion check: the stream must be delivering frames
    // across >= 80% of the window without stopping into a trailing static
    // pause, and must not be DXGI's 65 ms (~15.4 fps) low-bitrate static
    // refresh keepalive.
    const bool trailing_static =
        !has_last_frame_ || since_last_frame_ms > kTrailingStaticMs;
    const bool dxgi_static_refresh =
        raw_fps <= kStaticRefreshMaxFps && in.has_net_report &&
        in.video_bitrate_bps < kStaticRefreshMaxBitrateBps;
    const bool continuous_active_motion =
        window_frames_ >= kMinContinuousFrames &&
        active_interval_count_ >= kMinContinuousFrames - 1 &&
        active_coverage >= kContinuousCoverageMin && !trailing_static &&
        !dxgi_static_refresh;

    if (loss_significant) {
      // Regime 1: Active network packet loss — report honest delivered FPS.
      under_target_streak_ = 0;
      in_sustained_lower_motion_ = false;
      smoothed_active_fps_ = 0.0;
      displayed_fps_ = std::clamp(static_cast<int>(std::lround(raw_fps)), 0,
                                  nominal_cap);
    } else if (raw_fps >= snap_floor) {
      // Regime 2: Full-speed healthy output — snap cleanly to nominal_cap.
      under_target_streak_ = 0;
      in_sustained_lower_motion_ = false;
      smoothed_active_fps_ = 0.0;
      displayed_fps_ = nominal_cap;
    } else if (continuous_active_motion && raw_fps <= under_ceiling) {
      // Regime 3: Genuine sustained continuous motion running below target
      // (e.g. lower-fps game/video or host encode/network bottleneck). Require
      // 2 consecutive windows before dropping from nominal_cap so transient
      // scroll boundaries and DXGI's 1 s pre-idle arming phase never flicker.
      ++under_target_streak_;
      if (under_target_streak_ >= kUnderTargetHysteresisWindows) {
        // If we are on a high-fps tier (> 60) and sustained healthy motion
        // locks steadily onto a standard lower monitor refresh rate (e.g. a
        // 60 Hz host on a 120 Hz controller) with no higher bursts ever seen,
        // adopt that host refresh cap so static idle does not jump upward.
        if (base_cap > 60 && host_observed_cap_fps_ == 0) {
          const int matched_cap =
              MatchStandardHostRefreshCap(raw_fps, base_cap, peak_burst_fps_);
          if (matched_cap > 0) {
            host_observed_cap_fps_ = matched_cap;
          }
        }
        const int effective_cap =
            host_observed_cap_fps_ > 0
                ? std::min(base_cap, host_observed_cap_fps_)
                : base_cap;
        const double effective_snap_floor =
            static_cast<double>(effective_cap) -
            std::max(2.5, static_cast<double>(effective_cap) * 0.04);
        if (raw_fps >= effective_snap_floor) {
          in_sustained_lower_motion_ = false;
          smoothed_active_fps_ = 0.0;
          displayed_fps_ = effective_cap;
        } else {
          if (!in_sustained_lower_motion_) {
            smoothed_active_fps_ = raw_fps;
            in_sustained_lower_motion_ = true;
          } else {
            smoothed_active_fps_ =
                kActiveEmaAlpha * raw_fps +
                (1.0 - kActiveEmaAlpha) * smoothed_active_fps_;
          }
          displayed_fps_ = std::clamp(
              static_cast<int>(std::lround(smoothed_active_fps_)), 1,
              effective_cap);
        }
      } else if (displayed_fps_ > nominal_cap) {
        displayed_fps_ = nominal_cap;
      }
    } else if (continuous_active_motion && raw_fps > under_ceiling) {
      // Deadband between under_ceiling and snap_floor: keep current display
      // value to avoid +/-1 flicker around the snap boundary.
      if (displayed_fps_ <= 0 || displayed_fps_ > nominal_cap) {
        displayed_fps_ = nominal_cap;
      }
    } else {
      // Regime 4: Healthy static / 0 Hz / DXGI static refresh / intermittent
      // desktop interaction. The display is holding and refreshing the live
      // frame smoothly at nominal_cap without dropped frames.
      under_target_streak_ = 0;
      in_sustained_lower_motion_ = false;
      smoothed_active_fps_ = 0.0;
      displayed_fps_ = nominal_cap;
    }

    // Reset per-window accumulators for the next 1 s window.
    window_start_ = now;
    window_frames_ = 0;
    active_interval_sum_ms_ = 0.0;
    active_interval_count_ = 0;
    return displayed_fps_;
  }

  int Current() const { return displayed_fps_; }

  void Reset() {
    displayed_fps_ = 0;
    smoothed_active_fps_ = 0.0;
    in_sustained_lower_motion_ = false;
    under_target_streak_ = 0;
    host_observed_cap_fps_ = 0;
    peak_burst_fps_ = 0.0;
    last_target_fps_ = 0;
    last_display_cap_ = 0;
    last_selected_display_ = -1;
    has_seen_live_link_ = false;
    window_start_ = {};
    has_window_start_ = false;
    last_frame_at_ = {};
    has_last_frame_ = false;
    window_frames_ = 0;
    active_interval_sum_ms_ = 0.0;
    active_interval_count_ = 0;
    burst_run_ = 0;
    burst_sum_ms_ = 0.0;
    prev_video_rtp_packets_ = 0;
    has_prev_video_rtp_packets_ = false;
  }

 private:
  static int MatchStandardHostRefreshCap(double raw_fps, int base_cap,
                                         double peak_burst_fps) {
    static constexpr int kStandardHostRates[] = {60, 75, 90, 100, 120};
    for (const int rate : kStandardHostRates) {
      if (rate >= base_cap) break;
      if (std::abs(raw_fps - static_cast<double>(rate)) <= 3.0 &&
          peak_burst_fps < static_cast<double>(rate) + kHostCapClearMarginFps) {
        return rate;
      }
    }
    return 0;
  }

  static constexpr double kWindowMs = 1000.0;
  static constexpr double kActiveGapMs = 90.0;
  static constexpr double kTrailingStaticMs = 120.0;
  static constexpr double kContinuousCoverageMin = 0.80;
  static constexpr int kMinContinuousFrames = 12;
  static constexpr double kStaticRefreshMaxFps = 18.0;
  static constexpr uint32_t kStaticRefreshMaxBitrateBps = 1'200'000;
  static constexpr int kUnderTargetHysteresisWindows = 2;
  static constexpr double kActiveEmaAlpha = 0.65;
  static constexpr double kLinkStallNoFrameMs = 3000.0;

  static constexpr double kMinBurstDtMs = 5.0;
  static constexpr double kMaxBurstDtMs = 40.0;
  static constexpr int kMinBurstFrames = 12;
  static constexpr double kMinBurstSpanMs = 120.0;
  static constexpr double kHostCapClearMarginFps = 8.0;

  int displayed_fps_ = 0;
  double smoothed_active_fps_ = 0.0;
  bool in_sustained_lower_motion_ = false;
  int under_target_streak_ = 0;
  int host_observed_cap_fps_ = 0;
  double peak_burst_fps_ = 0.0;
  int last_target_fps_ = 0;
  int last_display_cap_ = 0;
  int last_selected_display_ = -1;
  bool has_seen_live_link_ = false;

  Clock::time_point window_start_{};
  bool has_window_start_ = false;
  Clock::time_point last_frame_at_{};
  bool has_last_frame_ = false;
  int window_frames_ = 0;
  double active_interval_sum_ms_ = 0.0;
  int active_interval_count_ = 0;
  int burst_run_ = 0;
  double burst_sum_ms_ = 0.0;
  uint32_t prev_video_rtp_packets_ = 0;
  bool has_prev_video_rtp_packets_ = false;
};

}  // namespace crossdesk::gui_detail

#endif

/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-26
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _NET_TRAFFIC_STATS_CACHE_H_
#define _NET_TRAFFIC_STATS_CACHE_H_

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>

#include "minirtc.h"
#include "runtime/connection_latency.h"

namespace crossdesk::gui_detail {

// Fields are independent observations and may come from different reports.
// Relaxed accesses keep scalar fields safe without publishing other state;
// codec names and the selected endpoint pair are copied under one mutex.
class NetTrafficStatsCache {
  static_assert(std::atomic<uint32_t>::is_always_lock_free &&
                    std::atomic<float>::is_always_lock_free &&
                    std::atomic<double>::is_always_lock_free &&
                    std::atomic<bool>::is_always_lock_free,
                "Network statistics require lock-free scalar atomics");

 public:
  using Clock = std::chrono::steady_clock;

  struct VideoCodecNames {
    std::string remote_encoder;
    std::string local_decoder;
  };

  void StoreRemoteVideoEncoder(const std::string& encoder) {
    std::lock_guard lock(text_mutex_);
    codecs_.remote_encoder = encoder;
  }

  VideoCodecNames LoadVideoCodecs() const {
    std::lock_guard lock(text_mutex_);
    return codecs_;
  }

  // `now` is the report's observation time. Production always samples the
  // clock; tests pass a fixed domain to drive freshness deterministically.
  void Store(const MiniRtcNetTrafficStats& stats,
             Clock::time_point now = Clock::now()) {
    {
      std::lock_guard lock(text_mutex_);
      UpdateInteractiveVideoLimit(stats.video_inbound_stats, stats.rtt_ms);
      local_endpoint_.assign(stats.local_endpoint,
          strnlen(stats.local_endpoint, sizeof(stats.local_endpoint)));
      remote_endpoint_.assign(stats.remote_endpoint,
          strnlen(stats.remote_endpoint, sizeof(stats.remote_endpoint)));
      local_encoder_.assign(
          stats.video_encoder,
          strnlen(stats.video_encoder, sizeof(stats.video_encoder)));
      codecs_.local_decoder.assign(
          stats.video_decoder,
          strnlen(stats.video_decoder, sizeof(stats.video_decoder)));
    }
    video_inbound_stats_.Store(stats.video_inbound_stats);
    received_fps_.store(stats.video_received_fps, std::memory_order_relaxed);
    video_outbound_stats_.Store(stats.video_outbound_stats);
    audio_inbound_stats_.Store(stats.audio_inbound_stats);
    audio_outbound_stats_.Store(stats.audio_outbound_stats);
    data_inbound_stats_.Store(stats.data_inbound_stats);
    data_outbound_stats_.Store(stats.data_outbound_stats);
    total_inbound_stats_.Store(stats.total_inbound_stats);
    total_outbound_stats_.Store(stats.total_outbound_stats);
    srtp_active_.store(stats.srtp_active, std::memory_order_relaxed);
    audio_data_srtp_active_.store(stats.audio_data_srtp_active, std::memory_order_relaxed);
    turn_transports_.store(stats.turn_transports, std::memory_order_relaxed);
    selected_forced_turn_.store(stats.selected_forced_turn, std::memory_order_relaxed);
    rtt_ms_.store(stats.rtt_ms, std::memory_order_relaxed);
    connection_latency_.Update(stats.rtt_ms);
    const auto now_ms = ToMilliseconds(now);
    last_report_ms_.store(now_ms, std::memory_order_relaxed);
    // Only growth of the peer's cumulative inbound RTP counters is genuine
    // peer activity. The transport increments them for packets that actually
    // arrived and passed authentication/validation (SRTP-unprotected when
    // negotiated), so repeated reports, RTT samples and outbound counters
    // cannot keep a silent peer looking live. A dropped counter (fresh
    // transport) rebases silently instead of refreshing.
    const uint32_t inbound_packets = stats.total_inbound_stats.rtp_packet_count;
    const uint32_t previous_inbound = last_inbound_packets_.exchange(
        inbound_packets, std::memory_order_relaxed);
    if (inbound_packets > previous_inbound)
      last_inbound_traffic_ms_.store(now_ms, std::memory_order_relaxed);
  }

  MiniRtcNetTrafficStats Load() const {
    MiniRtcNetTrafficStats stats{};
    {
      std::lock_guard lock(text_mutex_);
      local_endpoint_.copy(stats.local_endpoint, sizeof(stats.local_endpoint) - 1);
      remote_endpoint_.copy(stats.remote_endpoint, sizeof(stats.remote_endpoint) - 1);
      local_encoder_.copy(stats.video_encoder, sizeof(stats.video_encoder) - 1);
      codecs_.local_decoder.copy(stats.video_decoder, sizeof(stats.video_decoder) - 1);
    }
    stats.video_inbound_stats = video_inbound_stats_.Load();
    stats.video_received_fps = received_fps_.load(std::memory_order_relaxed);
    stats.video_outbound_stats = video_outbound_stats_.Load();
    stats.audio_inbound_stats = audio_inbound_stats_.Load();
    stats.audio_outbound_stats = audio_outbound_stats_.Load();
    stats.data_inbound_stats = data_inbound_stats_.Load();
    stats.data_outbound_stats = data_outbound_stats_.Load();
    stats.total_inbound_stats = total_inbound_stats_.Load();
    stats.total_outbound_stats = total_outbound_stats_.Load();
    stats.srtp_active = srtp_active_.load(std::memory_order_relaxed);
    stats.audio_data_srtp_active = AudioDataSrtpActive();
    stats.turn_transports = TurnTransports();
    stats.selected_forced_turn = SelectedForcedTurn();
    stats.rtt_ms = rtt_ms_.load(std::memory_order_relaxed);
    return stats;
  }

  bool SrtpActive() const { return srtp_active_.load(std::memory_order_relaxed); }
  bool AudioDataSrtpActive() const { return audio_data_srtp_active_.load(std::memory_order_relaxed); }
  uint8_t TurnTransports() const { return turn_transports_.load(std::memory_order_relaxed); }
  uint8_t SelectedForcedTurn() const { return selected_forced_turn_.load(std::memory_order_relaxed); }

  int InteractiveVideoLongEdge(int source_edge) const {
    const int level = interactive_video_reduction_.load(std::memory_order_relaxed);
    if (level == 0) return 0;
    if (source_edge <= 0) return level == 1 ? 1920 : 1280;
    if (source_edge <= 320) return 0;
    // Anchor both limits to the native screen. Reusing decoded dimensions
    // here would shrink the stream again each time a bound takes effect.
    const int edge = level == 1 ? (source_edge / 3) * 2 : (source_edge / 2) & ~1;
    return std::clamp(edge, 320, 16384);
  }

  uint32_t DataOutboundBitrate() const {
    return data_outbound_stats_.bitrate.load(std::memory_order_relaxed);
  }

  std::optional<double> SmoothedRttMs(
      ConnectionLatencyStats::Clock::time_point now =
          ConnectionLatencyStats::Clock::now()) const {
    return connection_latency_.Get(now);
  }

  // Jitter-buffer target delays in milliseconds, as reported by the media
  // pipeline. Negative means no report yet (or the backend does not expose
  // the metric); the HUD renders that as unavailable rather than zero, which
  // would falsely claim a perfectly tight buffer. Transport-agnostic: the
  // binding in the report path is two assignments once the transport stats
  // carry the fields.
  void StoreMediaTiming(double video_target_delay_ms, double audio_target_delay_ms) {
    video_target_delay_ms_.store(video_target_delay_ms, std::memory_order_relaxed);
    audio_target_delay_ms_.store(audio_target_delay_ms, std::memory_order_relaxed);
  }

  std::pair<double, double> LoadMediaTiming() const {
    return {video_target_delay_ms_.load(std::memory_order_relaxed),
            audio_target_delay_ms_.load(std::memory_order_relaxed)};
  }

  void ResetLatency() { connection_latency_.Reset(); }

  bool HasRecentReport(Clock::time_point now = Clock::now()) const {
    const auto last_report = last_report_ms_.load(std::memory_order_relaxed);
    const auto now_ms = ToMilliseconds(now);
    return last_report > 0 && now_ms - last_report < 3000;
  }

  // True while this session has observed genuine inbound packets from the
  // peer within the last ~12 s. Reports arrive about once per second, so the
  // window tolerates several missed reports but still fails closed when the
  // peer stops sending. A reset session starts unconfirmed.
  bool HasRecentPeerTraffic(Clock::time_point now = Clock::now()) const {
    const auto last_traffic =
        last_inbound_traffic_ms_.load(std::memory_order_relaxed);
    if (last_traffic <= 0) return false;
    return ToMilliseconds(now) - last_traffic < kRecentPeerTrafficMaxAgeMs;
  }

  void Reset() {
    Store(MiniRtcNetTrafficStats{});
    {
      std::lock_guard lock(text_mutex_);
      previous_video_packets_ = 0;
      lossy_reports_ = healthy_reports_ = 0;
      interactive_video_reduction_.store(0, std::memory_order_relaxed);
      codecs_ = {};
    }
    ResetLatency();
    StoreMediaTiming(-1, -1);
    last_report_ms_.store(0, std::memory_order_relaxed);
    last_inbound_packets_.store(0, std::memory_order_relaxed);
    last_inbound_traffic_ms_.store(0, std::memory_order_relaxed);
  }

 private:
  static int64_t ToMilliseconds(Clock::time_point time) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               time.time_since_epoch()).count();
  }

  // Reports arrive about once per second; allow several missed reports
  // before declaring that the peer is no longer responding.
  static constexpr int64_t kRecentPeerTrafficMaxAgeMs = 12'000;
  // A downgrade needs a substantial sample so a single missing packet
  // cannot punish an idle desktop. Recovery still requires new video packets,
  // but those reports can be sparse after the stream is bounded or still.
  // A square wire bound caps the long edge on landscape and portrait hosts.
  void UpdateInteractiveVideoLimit(const MiniRtcInboundStats& video, double rtt_ms) {
    const uint32_t packets = video.rtp_packet_count - previous_video_packets_;
    previous_video_packets_ = video.rtp_packet_count;
    const float loss = video.loss_rate;
    const bool delivered = video.bitrate > 0 && packets > 0;
    const bool lossy = delivered && packets >= 16 && loss >= 0 && loss <= 1 &&
                       (loss >= 0.05f || (loss >= 0.02f && rtt_ms >= 150));
    lossy_reports_ = lossy ? lossy_reports_ + 1 : 0;
    healthy_reports_ = delivered && loss >= 0 && loss < 0.01f
                           ? healthy_reports_ + 1 : 0;
    if (lossy_reports_ == 3) {
      const int level = interactive_video_reduction_.load(std::memory_order_relaxed);
      interactive_video_reduction_.store(std::min(level + 1, 2), std::memory_order_relaxed);
      lossy_reports_ = 0;
    } else if (healthy_reports_ == 15) {
      const int level = interactive_video_reduction_.load(std::memory_order_relaxed);
      interactive_video_reduction_.store(std::max(level - 1, 0), std::memory_order_relaxed);
      healthy_reports_ = 0;
    }
  }

  uint32_t previous_video_packets_ = 0;  // report state under text_mutex_
  int lossy_reports_ = 0;
  int healthy_reports_ = 0;
  std::atomic<int> interactive_video_reduction_{0};

  struct InboundStats {
    void Store(const MiniRtcInboundStats& stats) {
      bitrate.store(stats.bitrate, std::memory_order_relaxed);
      rtp_packet_count.store(stats.rtp_packet_count, std::memory_order_relaxed);
      loss_rate.store(stats.loss_rate, std::memory_order_relaxed);
    }

    MiniRtcInboundStats Load() const {
      return {bitrate.load(std::memory_order_relaxed),
              rtp_packet_count.load(std::memory_order_relaxed),
              loss_rate.load(std::memory_order_relaxed)};
    }

    std::atomic<uint32_t> bitrate{0};
    std::atomic<uint32_t> rtp_packet_count{0};
    std::atomic<float> loss_rate{0};
  };

  struct OutboundStats {
    void Store(const MiniRtcOutboundStats& stats) {
      bitrate.store(stats.bitrate, std::memory_order_relaxed);
      rtp_packet_count.store(stats.rtp_packet_count, std::memory_order_relaxed);
    }

    MiniRtcOutboundStats Load() const {
      return {bitrate.load(std::memory_order_relaxed),
              rtp_packet_count.load(std::memory_order_relaxed)};
    }

    std::atomic<uint32_t> bitrate{0};
    std::atomic<uint32_t> rtp_packet_count{0};
  };

  InboundStats video_inbound_stats_;
  OutboundStats video_outbound_stats_;
  InboundStats audio_inbound_stats_;
  OutboundStats audio_outbound_stats_;
  InboundStats data_inbound_stats_;
  OutboundStats data_outbound_stats_;
  InboundStats total_inbound_stats_;
  OutboundStats total_outbound_stats_;
  std::atomic<bool> srtp_active_{false};
  std::atomic<bool> audio_data_srtp_active_{false};
  std::atomic<uint8_t> turn_transports_{0}, selected_forced_turn_{0};
  std::atomic<double> rtt_ms_{-1};
  std::atomic<int32_t> received_fps_{-1};
  std::atomic<int64_t> last_report_ms_{0};
  std::atomic<uint32_t> last_inbound_packets_{0};
  std::atomic<int64_t> last_inbound_traffic_ms_{0};
  std::atomic<double> video_target_delay_ms_{-1};
  std::atomic<double> audio_target_delay_ms_{-1};
  ConnectionLatencyStats connection_latency_;
  mutable std::mutex text_mutex_;
  std::string local_encoder_;
  std::string local_endpoint_;
  std::string remote_endpoint_;
  VideoCodecNames codecs_;
};

}  // namespace crossdesk::gui_detail

#endif

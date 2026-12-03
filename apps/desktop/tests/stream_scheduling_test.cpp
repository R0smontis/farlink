/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include <chrono>
#include <cstdio>

#include "alr_detector.h"
#include "probe_controller.h"
#include "runtime/connection_latency.h"
#include "runtime/net_traffic_stats_cache.h"
#include "video_encoder_rate_control.h"

namespace {
using crossdesk::gui_detail::ConnectionLatencyStats;
using minirtc::ShouldApplyEncoderBitrate;
using namespace minirtc::webrtc;
using namespace std::chrono_literals;

int failures = 0;
void Expect(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

void TestCodecWrites() {
  constexpr int rate = 10'000'000;
  for (int ms = 25; ms <= 1000; ms += 25) {
    const int noise = ms % 50 == 0 ? 1 : -1;
    Expect(!ShouldApplyEncoderBitrate(rate + noise, rate, ms, false),
           "estimator rounding must not reconfigure the codec");
  }
  Expect(!ShouldApplyEncoderBitrate(11'000'000, rate, 25, false),
         "a brief recovery cannot immediately undo the previous reduction");
  Expect(ShouldApplyEncoderBitrate(11'000'000, rate, 250, false),
         "an increased allocation can reach the codec after the hold");
  Expect(ShouldApplyEncoderBitrate(9'000'000, rate, 25, false),
         "congestion reduction bypasses the hold");
  Expect(ShouldApplyEncoderBitrate(rate - 1, rate, 25, true),
         "an explicit lower cap bypasses the deadband");
  Expect(!ShouldApplyEncoderBitrate(0, rate, 500, true),
         "exhausted budget pauses admission instead of writing zero");
}

void TestDirectProbe() {
  AlrDetector alr;
  alr.SetEstimatedBitrate(8'000'000);
  alr.OnBytesSent(1200, 1000);
  alr.OnBytesSent(1200, 1500);
  Expect(alr.GetApplicationLimitedRegionStartTime() == 1500,
         "ALR timers must use the transport's timestamp domain");

  ProbeController probe(false);
  const auto estimate = DataRate::BitsPerSec(8'000'000);
  const auto at = [](int ms) { return Timestamp::Millis(ms); };
  const auto cause = BandwidthLimitedCause::kDelayBasedLimited;
  (void)probe.SetBitrates(DataRate::BitsPerSec(300'000), estimate,
                         DataRate::BitsPerSec(80'000'000), at(1000));
  const auto startup = probe.OnNetworkAvailability({at(1100), true});
  Expect(!startup.empty(), "steady-state policy must not disable direct startup probing");
  if (startup.empty()) return;
  probe.OnProbeAborted(startup.back().id);
  probe.EnablePeriodicAlrProbing(true);
  probe.SetAlrStartTime(at(1500));
  probe.OnTransportFeedback(at(6500), TimeDelta::Millis(10));
  probe.SetTransportLossSample(100, 12);
  Expect(probe.Process(at(6500)).empty(),
         "fresh settled losses must block direct probing");
  probe.SetTransportLossSample(100, 0);
  const auto step = probe.Process(at(6525));
  Expect(step.size() == 1, "direct ALR emits just one probe cluster");
  if (step.size() != 1) return;
  Expect(step.front().target_data_rate.bps() == 10'000'000,
         "direct ALR probes only 25 percent above the current estimate");
  probe.OnProbeSent(step.front().id, at(6530));
  probe.OnProbeResult(step.front().id, 1.0);
  Expect(probe.SetEstimatedBitrate(step.front().target_data_rate, cause,
                                   at(6550)).empty(),
         "a successful direct ALR probe must not start an exponential chain");
}

void TestRttDisplay() {
  ConnectionLatencyStats rtt;
  const auto start = ConnectionLatencyStats::Clock::time_point{};
  rtt.Update(8, start);
  rtt.Update(110, start + 1s);
  rtt.Update(9, start + 2s);
  Expect(rtt.Get(start + 2s) == 9, "one delayed report must not swing HUD RTT");
  rtt.Update(43, start + 3s);
  rtt.Update(44, start + 4s);
  Expect(rtt.Get(start + 4s) == 43, "sustained RTT changes must reach the HUD");
  rtt.Update(-1, start + 5s);
  Expect(!rtt.Get(start + 7s), "missing replies must not renew stale RTT");
  rtt.Update(7, start + 8s);
  Expect(rtt.Get(start + 8s) == 7, "a fresh sample must not reuse the expired window");
}

void TestInteractiveVideoLimit() {
  crossdesk::gui_detail::NetTrafficStatsCache link;
  MiniRtcNetTrafficStats sample{};
  sample.rtt_ms = 195;
  auto report = [&](int count, float loss, uint32_t packets = 100) {
    sample.video_inbound_stats.bitrate = packets * 8000;
    sample.video_inbound_stats.loss_rate = loss;
    while (count-- > 0) {
      sample.video_inbound_stats.rtp_packet_count += packets;
      link.Store(sample);
    }
    return link.InteractiveVideoLongEdge(0);
  };
  Expect(report(2, 0.11f) == 0 && report(1, 0) == 0,
         "isolated loss must keep the source resolution");
  Expect(report(3, 0.11f) == 1920 && report(3, 0.11f) == 1280,
         "continuous loss on a high-RTT path must lower the live video bound");
  Expect(report(30, 0, 0) == 1280,
         "empty video reports must not lift the resolution bound");
  Expect(report(14, 0, 2) == 1280 && report(1, 0.03f, 2) == 1280 &&
             report(14, 0, 2) == 1280,
         "a lossy sample must interrupt recovery even on a sparse stream");
  Expect(report(1, 0, 2) == 1920 && report(15, 0, 2) == 0,
         "healthy low-rate video must restore the original size in steps");
  sample.rtt_ms = 8;
  Expect(report(4, 0.10f, 2) == 0,
         "a few missing packets on an idle desktop cannot justify a downgrade");
  Expect(report(4, 0.03f) == 0 && report(3, 0.10f) == 1920,
         "a short RTT tolerates modest loss but still reacts to heavy loss");
  Expect(link.InteractiveVideoLongEdge(3840) == 2560 &&
             link.InteractiveVideoLongEdge(1920) == 1280 &&
             link.InteractiveVideoLongEdge(1280) == 852 &&
             link.InteractiveVideoLongEdge(3440) == 2292,
         "the first loss ceiling must follow the native long edge");
  Expect(report(3, 0.10f) == 1280 && link.InteractiveVideoLongEdge(1280) == 640 &&
             link.InteractiveVideoLongEdge(640) == 320 && link.InteractiveVideoLongEdge(320) == 0,
         "persistent loss must reduce small displays without upscaling a source");
  Expect(report(15, 0) == 1920 && link.InteractiveVideoLongEdge(1280) == 852 &&
             report(15, 0) == 0 && link.InteractiveVideoLongEdge(1280) == 0,
         "each recovery step must use native rather than decoded dimensions");
  link.Reset();
  Expect(link.InteractiveVideoLongEdge(1920) == 0 && report(1, 0.10f) == 0,
         "a reconnected peer must start at its own source resolution");
}

void TestRecentPeerTraffic() {
  using Cache = crossdesk::gui_detail::NetTrafficStatsCache;
  using Clock = Cache::Clock;
  Cache link;
  const auto t0 = Clock::time_point{} + 100s;
  MiniRtcNetTrafficStats sample{};

  Expect(!link.HasRecentPeerTraffic(t0),
         "an unobserved session must not confirm inbound peer traffic");
  link.Store(sample, t0);
  Expect(!link.HasRecentPeerTraffic(t0),
         "an empty report is not inbound peer traffic");

  sample.rtt_ms = 12;
  sample.total_outbound_stats.rtp_packet_count = 64;
  sample.video_outbound_stats.bitrate = 8000;
  link.Store(sample, t0 + 1s);
  Expect(!link.HasRecentPeerTraffic(t0 + 1s),
         "reports, RTT and outbound counters are not inbound peer traffic");

  sample.data_inbound_stats.rtp_packet_count = 1;
  sample.total_inbound_stats.rtp_packet_count = 1;
  link.Store(sample, t0 + 2s);
  Expect(link.HasRecentPeerTraffic(t0 + 2s),
         "control traffic confirms the peer while video is idle");
  Expect(link.HasRecentPeerTraffic(t0 + 2s + 11s),
         "inbound traffic stays fresh inside the window");
  Expect(!link.HasRecentPeerTraffic(t0 + 2s + 12s),
         "inbound traffic expires at the window edge");

  link.Store(sample, t0 + 20s);
  Expect(!link.HasRecentPeerTraffic(t0 + 20s),
         "a repeated report must not refresh inbound peer traffic");

  sample.data_inbound_stats.rtp_packet_count = 2;
  sample.total_inbound_stats.rtp_packet_count = 2;
  link.Store(sample, t0 + 21s);
  Expect(link.HasRecentPeerTraffic(t0 + 21s),
         "control-only traffic renews freshness after a pause");

  // A new transport restarts cumulative counters at zero. The drop only
  // rebases the baseline; growth after it is what proves fresh traffic.
  MiniRtcNetTrafficStats rebased{};
  rebased.total_inbound_stats.rtp_packet_count = 1;
  link.Store(rebased, t0 + 41s);
  Expect(!link.HasRecentPeerTraffic(t0 + 41s),
         "a counter reset must not refresh inbound peer traffic");
  rebased.total_inbound_stats.rtp_packet_count = 2;
  link.Store(rebased, t0 + 42s);
  Expect(link.HasRecentPeerTraffic(t0 + 42s),
         "growth after a counter reset renews freshness");

  link.Reset();
  Expect(!link.HasRecentPeerTraffic(t0 + 42s),
         "a reset session must re-confirm the peer");
  MiniRtcNetTrafficStats reconnected{};
  reconnected.total_inbound_stats.rtp_packet_count = 1;
  link.Store(reconnected, t0 + 43s);
  Expect(link.HasRecentPeerTraffic(t0 + 43s),
         "a reconnected peer is fresh on its first inbound packet");
  Expect(link.HasRecentReport(t0 + 43s),
         "injected report time must keep report freshness unchanged");
  Expect(!link.HasRecentReport(t0 + 43s + 3s), "report freshness still expires");
}
}  // namespace

int main() {
  TestCodecWrites();
  TestDirectProbe();
  TestRttDisplay();
  TestInteractiveVideoLimit();
  TestRecentPeerTraffic();
  if (!failures) std::puts("stream_scheduling_test: all tests passed");
  return failures != 0;
}

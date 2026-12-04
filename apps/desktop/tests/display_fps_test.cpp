/*
 * Copyright (c) 2026 Farlink contributors
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include <chrono>
#include <cmath>
#include <cstdio>

#include "runtime/display_fps.h"

namespace {

using crossdesk::gui_detail::DisplayFpsEstimator;
using Clock = DisplayFpsEstimator::Clock;

int failures = 0;

void Expect(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
  }
}

void ExpectEq(int actual, int expected, const char* message) {
  if (actual != expected) {
    std::fprintf(stderr, "FAIL: %s (expected %d, got %d)\n", message, expected,
                 actual);
    ++failures;
  }
}

Clock::time_point AtMs(int64_t ms) {
  return Clock::time_point(std::chrono::milliseconds(ms));
}

DisplayFpsEstimator::Input HealthyInput(int target_fps = 60,
                                        double display_hz = 60.0) {
  DisplayFpsEstimator::Input in{};
  in.connected = true;
  in.has_frame = true;
  in.target_fps = target_fps;
  in.display_refresh_hz = display_hz;
  in.selected_display = 0;
  in.has_net_report = true;
  in.has_recent_rtt = true;
  in.peer_traffic_live = true;
  in.video_loss_rate = 0.0f;
  in.video_bitrate_bps = 150'000;
  in.video_rtp_packets = 10;
  return in;
}

void PushFrames(DisplayFpsEstimator& est, int64_t start_ms, int count,
                double step_ms) {
  for (int i = 0; i < count; ++i) {
    const auto ts = static_cast<int64_t>(std::llround(start_ms + i * step_ms));
    est.RecordPresentedFrame(AtMs(ts));
  }
}

void TestDisconnectedAndWarmup() {
  DisplayFpsEstimator est;
  auto in = HealthyInput(60, 59.94);
  in.connected = false;
  ExpectEq(est.Sample(in, AtMs(100)), 0, "disconnected must report 0 fps");

  in.connected = true;
  in.has_frame = false;
  ExpectEq(est.Sample(in, AtMs(200)), 0, "no frame yet must report 0 fps");

  // First presented frame immediately displays nominal output cadence (no 0 fps flash).
  in.has_frame = true;
  est.RecordPresentedFrame(AtMs(250));
  ExpectEq(est.Sample(in, AtMs(266)), 60,
           "first frame on 59.94 Hz display must immediately report 60 fps");
}

void TestStaticZeroHzAndSckZeroFps() {
  // Windows DXGI + ZeroHzFrameDetector (2 fps heartbeats every 500 ms).
  DisplayFpsEstimator est;
  auto in = HealthyInput(60, 120.0);
  est.RecordPresentedFrame(AtMs(0));
  ExpectEq(est.Sample(in, AtMs(16)), 60, "warmup 60 fps tier on 120 Hz panel");

  for (int sec = 1; sec <= 5; ++sec) {
    const int64_t base = sec * 1000;
    est.RecordPresentedFrame(AtMs(base - 500));
    est.RecordPresentedFrame(AtMs(base));
    in.video_rtp_packets += 6;
    in.video_bitrate_bps = 80'000;
    ExpectEq(est.Sample(in, AtMs(base + 8)), 60,
             "Zero-Hz 2 fps heartbeats must still report 60 fps output");
  }

  // macOS SCK / Windows WGC completely static desktop (0 frames/sec for 20s, RTT alive).
  DisplayFpsEstimator sck;
  auto sck_in = HealthyInput(120, 119.88);
  sck_in.peer_traffic_live = false;
  sck_in.video_bitrate_bps = 0;
  sck.RecordPresentedFrame(AtMs(0));
  ExpectEq(sck.Sample(sck_in, AtMs(16)), 120, "120 fps warmup on 119.88 Hz panel");

  for (int sec = 1; sec <= 20; ++sec) {
    ExpectEq(sck.Sample(sck_in, AtMs(sec * 1000 + 12)), 120,
             "completely static SCK desktop with live RTT must hold 120 fps");
  }
}

void TestDxgiStaticRefresh65msDoesNotDip() {
  // DXGI emits a 65 ms (~15.4 fps) low-bitrate static refresh for 1 s before Zero-Hz
  // enters idle (or continuously if Zero-Hz is disabled). Must never dip to 15 fps.
  DisplayFpsEstimator est;
  auto in = HealthyInput(60, 60.0);
  est.RecordPresentedFrame(AtMs(0));
  ExpectEq(est.Sample(in, AtMs(16)), 60, "initial 60 fps");

  int64_t t = 65;
  for (int sec = 1; sec <= 4; ++sec) {
    const int64_t end = sec * 1000 + 10;
    while (t <= end) {
      est.RecordPresentedFrame(AtMs(t));
      t += 65;
    }
    in.video_bitrate_bps = 350'000;
    in.video_rtp_packets += 30;
    ExpectEq(est.Sample(in, AtMs(end)), 60,
             "DXGI 65 ms low-bitrate static refresh must not dip to 15 fps");
  }
}

void TestIntermittentDesktopInteractionStaysSmooth() {
  DisplayFpsEstimator est;
  auto in = HealthyInput(120, 120.0);
  est.RecordPresentedFrame(AtMs(0));
  ExpectEq(est.Sample(in, AtMs(16)), 120, "120 fps initial");

  // Window 1: typing at ~5 keys/sec (200 ms spacing).
  for (int ms = 200; ms <= 1000; ms += 200) {
    est.RecordPresentedFrame(AtMs(ms));
  }
  in.video_bitrate_bps = 500'000;
  in.video_rtp_packets += 40;
  ExpectEq(est.Sample(in, AtMs(1012)), 120,
           "sparse typing updates must hold 120 fps");

  // Window 2: 250 ms smooth scroll burst at 120 Hz followed by 750 ms reading pause.
  PushFrames(est, 1020, 30, 1000.0 / 120.0);
  est.RecordPresentedFrame(AtMs(1800));
  in.video_bitrate_bps = 4'000'000;
  in.video_rtp_packets += 300;
  ExpectEq(est.Sample(in, AtMs(2020)), 120,
           "short scroll burst + static hold must hold 120 fps");
}

void TestSteadyFullRateTimerJitterSnapsCleanly() {
  // Classic bug: 60 frames delivered in 1008-1016 ms previously truncated to 59 or 58.
  DisplayFpsEstimator est;
  auto in = HealthyInput(60, 60.0);
  in.video_bitrate_bps = 12'000'000;

  est.RecordPresentedFrame(AtMs(0));
  ExpectEq(est.Sample(in, AtMs(16)), 60, "steady 60 warmup");

  int64_t cursor = 17;
  for (int sec = 1; sec <= 5; ++sec) {
    const int frames = (sec % 2 == 0) ? 59 : 60;
    const int64_t end = sec * 1000 + 14;  // 1014 ms UI timer drift
    const double step = static_cast<double>(end - cursor) / frames;
    PushFrames(est, cursor, frames, step);
    cursor = end + 16;
    in.video_rtp_packets += 800;
    ExpectEq(est.Sample(in, AtMs(end)), 60,
             "steady 60 fps with 14 ms UI timer jitter must snap cleanly to 60");
  }
}

void TestSustainedLowerMotionAndStaticRecovery() {
  // Game continuously running at 42 fps on a 60 fps tier (active high bitrate).
  DisplayFpsEstimator est;
  auto in = HealthyInput(60, 60.0);
  in.video_bitrate_bps = 14'000'000;
  est.RecordPresentedFrame(AtMs(0));
  ExpectEq(est.Sample(in, AtMs(16)), 60, "initial 60 fps");

  // Window 1: 42 continuous frames (hysteresis holds 60 for 1 window).
  PushFrames(est, 24, 42, 1000.0 / 42.0);
  in.video_rtp_packets += 700;
  ExpectEq(est.Sample(in, AtMs(1010)), 60,
           "1-window hysteresis rejects brief single-window dips");

  // Window 2: 42 continuous frames again -> enters sustained lower-motion regime.
  PushFrames(est, 1030, 42, 1000.0 / 42.0);
  in.video_rtp_packets += 700;
  const int fps2 = est.Sample(in, AtMs(2020));
  Expect(fps2 >= 40 && fps2 <= 43,
         "2nd consecutive window of 42 fps continuous motion must report ~42 fps");

  // Window 3: continues at 42 fps.
  PushFrames(est, 2040, 42, 1000.0 / 42.0);
  in.video_rtp_packets += 700;
  const int fps3 = est.Sample(in, AtMs(3030));
  Expect(fps3 >= 40 && fps3 <= 43,
         "3rd window of 42 fps continuous motion must remain ~42 fps");

  // Window 4: user pauses game -> Zero-Hz static idle -> returns smoothly to 60 fps.
  est.RecordPresentedFrame(AtMs(3530));
  est.RecordPresentedFrame(AtMs(4030));
  in.video_bitrate_bps = 90'000;
  in.video_rtp_packets += 8;
  ExpectEq(est.Sample(in, AtMs(4040)), 60,
           "returning to static desktop after lower-fps game must restore 60 fps");
}

void TestSixtyHzHostOnHighRefreshControllerDoesNotJumpUpOnIdle() {
  // 120 Hz MacBook controller with 120 fps selected, connected to a 60 Hz host.
  DisplayFpsEstimator est;
  auto in = HealthyInput(120, 120.0);
  in.video_bitrate_bps = 16'000'000;
  est.RecordPresentedFrame(AtMs(0));
  ExpectEq(est.Sample(in, AtMs(16)), 120, "starts at 120 fps ceiling");

  // Two continuous seconds of smooth 60 fps motion from the 60 Hz host.
  PushFrames(est, 17, 60, 1000.0 / 60.0);
  in.video_rtp_packets += 900;
  (void)est.Sample(in, AtMs(1010));

  PushFrames(est, 1027, 60, 1000.0 / 60.0);
  in.video_rtp_packets += 900;
  ExpectEq(est.Sample(in, AtMs(2020)), 60,
           "60 Hz host on 120 fps tier must settle to 60 fps during motion");

  // Now host becomes static (2 fps heartbeats): must HOLD 60 fps, never jump up to 120!
  est.RecordPresentedFrame(AtMs(2520));
  est.RecordPresentedFrame(AtMs(3020));
  in.video_bitrate_bps = 80'000;
  in.video_rtp_packets += 6;
  ExpectEq(est.Sample(in, AtMs(3030)), 60,
           "60 Hz host going static must stay at 60 fps instead of jumping up to 120");

  // A jitter-buffer catch-up cluster (< 5 ms dt) must NOT falsely lift the 60 Hz cap.
  est.RecordPresentedFrame(AtMs(3100));
  for (int i = 1; i <= 15; ++i) {
    est.RecordPresentedFrame(AtMs(3100 + i * 2));
  }
  ExpectEq(est.Sample(in, AtMs(4040)), 60,
           "sub-5ms jitter flush must not falsely lift 60 Hz host cap");

  // Switching to remote display 1 (a 120 Hz monitor) resets the learned cap immediately.
  in.selected_display = 1;
  ExpectEq(est.Sample(in, AtMs(4060)), 120,
           "switching remote display must clear learned host refresh cap");
}

void TestRealPacketLossDropsImmediatelyWithoutPunishingSingleKeepaliveDrop() {
  DisplayFpsEstimator est;
  auto in = HealthyInput(60, 60.0);
  est.RecordPresentedFrame(AtMs(0));
  ExpectEq(est.Sample(in, AtMs(16)), 60, "initial 60 fps");

  // Single lost keepalive packet on idle desktop (only 2 video packets, 3% reported):
  // must NOT trigger false degradation.
  est.RecordPresentedFrame(AtMs(500));
  est.RecordPresentedFrame(AtMs(1000));
  in.video_rtp_packets += 2;
  in.video_loss_rate = 0.03f;
  ExpectEq(est.Sample(in, AtMs(1010)), 60,
           "tiny keepalive packet sample with 3% loss must not punish static idle");

  // Real packet loss during active stream (8% loss, 200 packets, only 22 frames delivered):
  // must drop IMMEDIATELY without waiting for 2-window hysteresis.
  PushFrames(est, 1050, 22, 42.0);
  in.video_rtp_packets += 200;
  in.video_loss_rate = 0.08f;
  in.video_bitrate_bps = 5'000'000;
  const int degraded = est.Sample(in, AtMs(2020));
  Expect(degraded >= 20 && degraded <= 24,
         "active 8% video packet loss must immediately show degraded ~22 fps");

  // Loss recovers to 0% and desktop settles to idle -> returns cleanly to 60 fps.
  est.RecordPresentedFrame(AtMs(2520));
  est.RecordPresentedFrame(AtMs(3020));
  in.video_rtp_packets += 6;
  in.video_loss_rate = 0.0f;
  in.video_bitrate_bps = 80'000;
  ExpectEq(est.Sample(in, AtMs(3030)), 60,
           "recovery to 0% loss must restore 60 fps");
}

void TestLinkStallDropsToZeroAndRecovers() {
  DisplayFpsEstimator est;
  auto in = HealthyInput(60, 60.0);
  est.RecordPresentedFrame(AtMs(0));
  ExpectEq(est.Sample(in, AtMs(16)), 60, "initial live 60 fps");

  // Peer traffic & RTT both disappear; still < 3s since last frame -> holds briefly.
  in.has_recent_rtt = false;
  in.peer_traffic_live = false;
  ExpectEq(est.Sample(in, AtMs(2000)), 60, "brief blip < 3 s does not zero yet");

  // >= 3s with neither RTT nor peer traffic nor frames -> genuine stall -> 0 fps.
  ExpectEq(est.Sample(in, AtMs(3200)), 0,
           "stalled link (>3s without RTT, traffic, or frames) must report 0 fps");

  // Link comes back alive with a fresh frame -> recovers cleanly.
  in.has_recent_rtt = true;
  in.peer_traffic_live = true;
  est.RecordPresentedFrame(AtMs(8000));
  ExpectEq(est.Sample(in, AtMs(8016)), 60,
           "recovered link must restore 60 fps cleanly");
}

void TestDynamicTierAndMonitorRefreshChanges() {
  DisplayFpsEstimator est;
  auto in = HealthyInput(60, 120.0);
  est.RecordPresentedFrame(AtMs(0));
  ExpectEq(est.Sample(in, AtMs(16)), 60, "60 fps tier on 120 Hz panel");

  // User switches tier to 120 fps -> immediate update.
  in.target_fps = 120;
  ExpectEq(est.Sample(in, AtMs(100)), 120,
           "switching tier 60 -> 120 must update immediately");

  // Window dragged onto a 59.94 Hz external monitor -> clamped to 60 immediately.
  in.display_refresh_hz = 59.94;
  ExpectEq(est.Sample(in, AtMs(150)), 60,
           "moving window to 59.94 Hz monitor must clamp output FPS to 60");

  // User switches tier to 30 fps -> immediate update.
  in.target_fps = 30;
  ExpectEq(est.Sample(in, AtMs(200)), 30,
           "switching tier to 30 fps must update immediately");
}

}  // namespace

int main() {
  TestDisconnectedAndWarmup();
  TestStaticZeroHzAndSckZeroFps();
  TestDxgiStaticRefresh65msDoesNotDip();
  TestIntermittentDesktopInteractionStaysSmooth();
  TestSteadyFullRateTimerJitterSnapsCleanly();
  TestSustainedLowerMotionAndStaticRecovery();
  TestSixtyHzHostOnHighRefreshControllerDoesNotJumpUpOnIdle();
  TestRealPacketLossDropsImmediatelyWithoutPunishingSingleKeepaliveDrop();
  TestLinkStallDropsToZeroAndRecovers();
  TestDynamicTierAndMonitorRefreshChanges();
  if (!failures) {
    std::puts("display_fps_test: all tests passed");
  }
  return failures == 0 ? 0 : 1;
}

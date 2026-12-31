/*
 * Copyright (c) 2026 Farlink Contributors.
 */

// The release test target also needs the checks (and their setup calls).
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <mobile_cursor.h>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include <cursor_image_codec.h>
#include <nlohmann/json.hpp>
#include <remote_action.h>

#include "config_center/config_center.h"
#include "runtime/live_video_settings.h"
#include "features/input/scroll_accumulator.h"
#include "features/input/trackpad_scroll_policy.h"
#ifdef _WIN32
#include "windows_cursor_state.h"
#endif

namespace {

using namespace crossdesk;

void TestLiveVideoSettings() {
  LiveVideoSettings live;
  auto first = live.Next(2, 60, true, 120, 0);
  assert(first && first->frame_rate == 60 && first->request_id);
  assert(!live.Next(2, 60, true, 120, 10));
  auto high = live.Next(2, 120, true, 120, 20);
  assert(high && high->frame_rate == 120 && ValidVideoSettings(*high));
  assert(high->adaptive_resolution == static_cast<uint8_t>(VideoAdaptiveResolutionMode::kDisabled));
  assert(!live.Acknowledge(*first));  // out-of-order response
  VideoSettings limited = *high;
  limited.accepted = true;
  limited.frame_rate = 60;
  assert(live.Acknowledge(limited));
  assert(!live.Acknowledge(limited));
  assert(!live.Next(2, 120, true, 120, 5000));  // accepted at a lower rate
  auto resized = live.Next(1, 120, true, 120, 5001);
  assert(resized && resized->quality == 1 && resized->frame_rate == 120);
  auto lower = live.Next(1, 120, false, 120, 5002);
  assert(lower && lower->frame_rate == 60);
  assert(!live.Next(1, 120, false, 120, 8001));
  auto retry = live.Next(1, 120, false, 120, 8002);
  assert(retry && retry->request_id != lower->request_id);
  assert(!live.Next(1, 120, false, 120, 11002));
  assert(!live.Next(1, 120, false, 120, 15000));
  live.Reset();
  auto fresh = live.Next(1, 144, true, 119.88, 15001);
  assert(fresh && fresh->frame_rate == 120 && !live.Acknowledge(*retry));
  assert(live.Acknowledge(*fresh));
  assert(live.Next(1, 60, true, 120, 15002)->frame_rate == 60);
  assert(live.Next(1, 120, true, 120, 15003)->frame_rate == 120);
}

void TestConfigCenterStreamOptionPersistence() {
  const auto temp_dir =
      std::filesystem::temp_directory_path() / "farlink_stream_prefs_test";
  std::error_code ec;
  std::filesystem::remove_all(temp_dir, ec);
  std::filesystem::create_directories(temp_dir, ec);
  const auto ini_path = (temp_dir / "config.ini").string();

  const std::string dev_a = "peer-device-A";
  const std::string dev_b = "peer-device-B";
  const nlohmann::json shortcuts = {
      {"fullscreen", {5, 0x09}}, {"local", {{1, 0x0e}, {2, 0x10}}},
  };

  {
    ConfigCenter cfg(ini_path);
    // Verify clean defaults before any writes.
    assert(!cfg.IsMacPermissionPromptDismissed());
    assert(cfg.SetMacPermissionPromptDismissed(true) == 0);
    assert(cfg.GetSelectedDisplay(dev_a) == -1);
    assert(cfg.GetDeviceVideoFrameRatePreference(dev_a) ==
           cfg.GetVideoFrameRatePreference());
    assert(!cfg.IsWindowScaleActual(dev_a));
    assert(!cfg.IsWatchModeEnabled(dev_a));
    assert(!cfg.IsStreamFullscreenEnabled(dev_a));
    assert(cfg.IsRemoteAudioEnabled(dev_a));
    assert(cfg.GetAudioVolumePercent(dev_a) == 100);
    assert(!cfg.IsHostMuteEnabled(dev_a));
    assert(!cfg.GetDevicePrivacyMode(dev_a).has_value());
    assert(!cfg.IsInvertScrollEnabled(dev_a));
    assert(cfg.IsTrackpadPinchZoomEnabled(dev_a));
    assert(cfg.IsFloatingBallDockedRight(dev_a));
    assert(!cfg.GetFloatingBallPosY(dev_a).has_value());
    assert(!cfg.IsCtrlCommandSwapEnabled(dev_a));
    assert(cfg.SetCtrlCommandSwapEnabled(dev_a, true) == 0);
    assert(cfg.SetForegroundShortcuts(shortcuts) == 0);
    // A conflicting exception must not overwrite the saved profile.
    assert(cfg.SetForegroundShortcuts({{"local", {{3, 0x18}}}}) == -2);

    // Persist all 13 per-device preferences for dev_a.
    assert(cfg.SetSelectedDisplay(dev_a, 2) == 0);
    assert(cfg.SetDeviceVideoFrameRatePreference(dev_a, 120) == 0);
    assert(cfg.SetWindowScaleActual(dev_a, true) == 0);
    assert(cfg.SetWatchModeEnabled(dev_a, true) == 0);
    assert(cfg.SetStreamFullscreenEnabled(dev_a, true) == 0);
    assert(cfg.SetRemoteAudioEnabled(dev_a, false) == 0);
    assert(cfg.SetAudioVolumePercent(dev_a, 37) == 0);
    assert(cfg.SetHostMuteEnabled(dev_a, true) == 0);
    assert(cfg.SetDevicePrivacyMode(dev_a, true) == 0);
    assert(cfg.SetInvertScrollEnabled(dev_a, true) == 0);
    assert(cfg.SetTrackpadPinchZoomEnabled(dev_a, false) == 0);
    assert(cfg.SetFloatingBallDockedRight(dev_a, false) == 0);
    assert(cfg.SetFloatingBallPosY(dev_a, 240) == 0);

    // Invalid volume requests are rejected without changing the preference.
    assert(cfg.SetSelectedDisplay(dev_a, -1) != 0);
    assert(cfg.SetDeviceVideoFrameRatePreference(dev_a, 999) != 0);
    assert(cfg.SetAudioVolumePercent(dev_b, 150) != 0);
    assert(cfg.GetAudioVolumePercent(dev_b) == 100);
    assert(cfg.SetAudioVolumePercent(dev_b, -20) != 0);
    assert(cfg.GetAudioVolumePercent(dev_b) == 100);

    // Untouched device dev_b keeps its defaults.
    assert(cfg.GetSelectedDisplay(dev_b) == -1);
    assert(!cfg.IsWindowScaleActual(dev_b));
    assert(!cfg.IsWatchModeEnabled(dev_b));
    assert(!cfg.IsStreamFullscreenEnabled(dev_b));
    assert(cfg.IsRemoteAudioEnabled(dev_b));
    assert(!cfg.IsHostMuteEnabled(dev_b));
    assert(!cfg.GetDevicePrivacyMode(dev_b).has_value());
    assert(!cfg.IsInvertScrollEnabled(dev_b));
    assert(cfg.IsTrackpadPinchZoomEnabled(dev_b));
    assert(cfg.IsFloatingBallDockedRight(dev_b));
    assert(!cfg.GetFloatingBallPosY(dev_b).has_value());
  }

  // Reload fresh ConfigCenter from disk and confirm full INI roundtrip.
  {
    ConfigCenter reloaded(ini_path);
    assert(reloaded.IsMacPermissionPromptDismissed());
    assert(reloaded.GetSelectedDisplay(dev_a) == 2);
    assert(reloaded.GetDeviceVideoFrameRatePreference(dev_a) == 120);
    assert(reloaded.IsWindowScaleActual(dev_a));
    assert(reloaded.IsWatchModeEnabled(dev_a));
    assert(reloaded.IsStreamFullscreenEnabled(dev_a));
    assert(!reloaded.IsRemoteAudioEnabled(dev_a));
    assert(reloaded.GetAudioVolumePercent(dev_a) == 37);
    assert(reloaded.IsHostMuteEnabled(dev_a));
    assert(reloaded.GetDevicePrivacyMode(dev_a).has_value());
    assert(*reloaded.GetDevicePrivacyMode(dev_a) == true);
    assert(reloaded.IsInvertScrollEnabled(dev_a));
    assert(!reloaded.IsTrackpadPinchZoomEnabled(dev_a));
    assert(!reloaded.IsFloatingBallDockedRight(dev_a));
    assert(reloaded.GetFloatingBallPosY(dev_a).has_value());
    assert(*reloaded.GetFloatingBallPosY(dev_a) == 240);
    assert(reloaded.IsCtrlCommandSwapEnabled(dev_a));
    assert(!reloaded.IsCtrlCommandSwapEnabled(dev_b));
    assert(reloaded.GetForegroundShortcuts() == shortcuts);

    // Explicitly setting privacy mode false distinguishes "saved off" from unset.
    assert(reloaded.SetDevicePrivacyMode(dev_a, false) == 0);
  }
  {
    ConfigCenter reloaded2(ini_path);
    assert(reloaded2.GetDevicePrivacyMode(dev_a).has_value());
    assert(*reloaded2.GetDevicePrivacyMode(dev_a) == false);
    assert(!reloaded2.GetDevicePrivacyMode(dev_b).has_value());
  }

  std::filesystem::remove_all(temp_dir, ec);
}

void TestCursorImageCodecAndWireRoundtrip() {
  // 1. Uniform + literal + mixed RGBA8 roundtrip and compression ratio.
  constexpr uint16_t kW = 32;
  constexpr uint16_t kH = 32;
  std::vector<uint8_t> rgba(static_cast<size_t>(kW) * kH * 4, 0);
  // Top half transparent, middle diagonal outline, bottom-right gradient.
  for (size_t i = 0; i < 16; ++i) {
    const size_t idx = (i * kW + i) * 4;
    rgba[idx + 0] = 255;
    rgba[idx + 1] = static_cast<uint8_t>(i * 15);
    rgba[idx + 2] = 40;
    rgba[idx + 3] = 255;
  }
  for (size_t y = 20; y < 32; ++y) {
    for (size_t x = 20; x < 32; ++x) {
      const size_t idx = (y * kW + x) * 4;
      rgba[idx + 0] = static_cast<uint8_t>(x * 7);
      rgba[idx + 1] = static_cast<uint8_t>(y * 5);
      rgba[idx + 2] = 200;
      rgba[idx + 3] = 180;
    }
  }

  const uint64_t hash1 =
      HashCursorImage(kW, kH, 4, 6, 2.0f, rgba.data(), rgba.size());
  const uint64_t hash_same =
      HashCursorImage(kW, kH, 4, 6, 2.0f, rgba.data(), rgba.size());
  const uint64_t hash_hot =
      HashCursorImage(kW, kH, 5, 6, 2.0f, rgba.data(), rgba.size());
  const uint64_t hash_scale =
      HashCursorImage(kW, kH, 4, 6, 1.0f, rgba.data(), rgba.size());
  assert(hash1 != 0);
  assert(hash1 == hash_same);
  assert(hash1 != hash_hot);
  assert(hash1 != hash_scale);

  const std::string encoded =
      EncodeCursorRgbaRleBase64(rgba.data(), static_cast<size_t>(kW) * kH);
  assert(!encoded.empty());
  assert(encoded.size() < rgba.size());  // RLE compresses sparse cursors well.

  std::vector<uint8_t> decoded;
  assert(DecodeCursorRgbaRleBase64(encoded, kW, kH, &decoded));
  assert(decoded == rgba);

  // 2. Boundary sizes (1x1 and 128x128) and malformed input rejection.
  const uint8_t one_px[4] = {10, 20, 30, 40};
  const std::string one_enc = EncodeCursorRgbaRleBase64(one_px, 1);
  assert(DecodeCursorRgbaRleBase64(one_enc, 1, 1, &decoded));
  assert(decoded.size() == 4 && decoded[0] == 10 && decoded[3] == 40);

  assert(!DecodeCursorRgbaRleBase64("!!!invalid!!!", 1, 1, &decoded));
  assert(!DecodeCursorRgbaRleBase64(one_enc, 2, 2, &decoded));  // pixel count mismatch
  assert(!DecodeCursorRgbaRleBase64(one_enc, kMaxCursorImageDim + 1, 1, &decoded));
  assert(!DecodeCursorRgbaRleBase64(std::string(kMaxCursorImageEncodedBytes + 4, 'A'),
                                    1, 1, &decoded));

  // 3. RemoteAction JSON roundtrip with custom cursor image.
  RemoteAction sent{};
  sent.type = ControlType::cursor_state;
  sent.cs.seq = 42;
  sent.cs.visible = true;
  sent.cs.shape = RemoteCursorShape::pointer;
  sent.cs.render_mode = CursorRenderMode::separate;
  sent.cs.image_hash = hash1;
  sent.cs.image_width = kW;
  sent.cs.image_height = kH;
  sent.cs.hotspot_x = 4;
  sent.cs.hotspot_y = 6;
  sent.cs.image_scale = 2.0f;
  sent.cursor_image_rgba_rle_b64 = encoded;

  const std::string wire_json = sent.to_json();
  RemoteAction parsed{};
  assert(parsed.from_json(wire_json));
  assert(parsed.type == ControlType::cursor_state);
  assert(parsed.cs.image_hash == hash1);
  assert(parsed.cs.image_width == kW);
  assert(parsed.cs.image_height == kH);
  assert(parsed.cs.hotspot_x == 4);
  assert(parsed.cs.hotspot_y == 6);
  assert(std::abs(parsed.cs.image_scale - 2.0f) < 1e-4f);
  assert(parsed.cursor_image_rgba_rle_b64 == encoded);
  const auto pixels = mobile_cursor::Appearance(parsed);
  assert(pixels.size() == mobile_cursor::kAppearanceBytes + rgba.size());
  assert(!memcmp(pixels.data() + mobile_cursor::kAppearanceBytes, rgba.data(), rgba.size()));
  auto motion = parsed.cs;
  motion.position_valid = true; motion.x = 1.f; motion.y = .5f; motion.display_id = 2;
  const auto inside = mobile_cursor::Encode(motion, 2, UINT32_MAX);
  assert(mobile_cursor::IsPosition({inside.data(), inside.size()}));
  assert(!mobile_cursor::IsPosition({inside.data(), inside.size() - 1}));
  assert(inside[9] == 1 && static_cast<unsigned char>(inside[11]) == 255);
  const auto outside = mobile_cursor::Encode(motion, 1, 0);
  assert(outside[9] == 0 && outside[11] == 0 && outside[13] == 0);
  motion.render_mode = CursorRenderMode::embedded;
  assert(mobile_cursor::Encode(motion, 2, 1)[9] == 0);
  parsed.cs.image_hash ^= 3;
  assert(mobile_cursor::Appearance(parsed).empty());
  parsed.cs.image_hash ^= 3;

  // 4. Legacy backwards compatibility: omitted image fields emit cleanly and parse cleanly.
  RemoteAction legacy{};
  legacy.type = ControlType::cursor_state;
  legacy.cs.visible = true;
  legacy.cs.shape = RemoteCursorShape::text;
  const std::string legacy_json = legacy.to_json();
  assert(legacy_json.find("image_hash") == std::string::npos);
  assert(legacy_json.find("image_rgba_b64") == std::string::npos);
  RemoteAction legacy_parsed{};
  assert(legacy_parsed.from_json(legacy_json));
  assert(legacy_parsed.cs.image_hash == 0);
  assert(legacy_parsed.cursor_image_rgba_rle_b64.empty());

  // 5. HostInfo capability bit roundtrip + legacy default false.
  RemoteAction host_info{};
  host_info.type = ControlType::host_infomation;
  host_info.i.supports_cursor_image = true;
  host_info.i.supports_cursor_motion = true;
  const std::string hi_json = host_info.to_json();
  RemoteAction hi_parsed{};
  assert(hi_parsed.from_json(hi_json));
  assert(hi_parsed.i.supports_cursor_image == true);
  assert(hi_parsed.i.supports_cursor_motion);
  FreeRemoteAction(hi_parsed);

  RemoteAction hi_legacy{};
  assert(hi_legacy.from_json(
      R"({"type":3,"host_info":{"host_name":"old-peer","display_num":0,"displays":[]}})"));
  assert(hi_legacy.i.supports_cursor_image == false);
  assert(!hi_legacy.i.supports_cursor_motion);
  FreeRemoteAction(hi_legacy);
}

void TestTrackpadScrollPolicyAndPinchState() {
  // 1. Horizontal scroll sign fix: macOS -> Windows negates horizontal only.
  assert(TransformTrackpadScrollDelta(false, 25.0f, HostPlatform::MacOS,
                                      HostPlatform::Windows, false) == -25.0f);
  assert(TransformTrackpadScrollDelta(true, 25.0f, HostPlatform::MacOS,
                                      HostPlatform::Windows, false) == 25.0f);
  // Same-platform macOS -> macOS preserves horizontal sign.
  assert(TransformTrackpadScrollDelta(false, 25.0f, HostPlatform::MacOS,
                                      HostPlatform::MacOS, false) == 25.0f);
  // Windows -> Windows preserves both signs.
  assert(TransformTrackpadScrollDelta(false, 25.0f, HostPlatform::Windows,
                                      HostPlatform::Windows, false) == 25.0f);
  // User invert toggle flips both axes cleanly.
  assert(TransformTrackpadScrollDelta(false, 25.0f, HostPlatform::MacOS,
                                      HostPlatform::Windows, true) == 25.0f);
  assert(TransformTrackpadScrollDelta(true, 25.0f, HostPlatform::MacOS,
                                      HostPlatform::Windows, true) == -25.0f);

  // 2. WindowsPixelWheelAccumulator: smooth accumulation, reversal reset, idle reset.
  WindowsPixelWheelAccumulator win_acc;
  const auto t0 = WindowsPixelWheelAccumulator::Clock::now();
  // kWheelUnitsPerPixel = 2.0 (120 / 60).
  assert(win_acc.Accumulate(true, 0.3, t0) == 0);   // +0.6 buffered
  assert(win_acc.Accumulate(true, 0.3, t0 + std::chrono::milliseconds(20)) == 1);  // +1.2 -> emits 1, +0.2 left
  // Reversal immediately drops +0.2 debt and accumulates cleanly in negative direction.
  assert(win_acc.Accumulate(true, -0.6, t0 + std::chrono::milliseconds(40)) == -1);  // -1.2 -> emits -1 immediately
  // Idle gap > 250ms resets stale debt.
  win_acc.Reset();
  assert(win_acc.Accumulate(false, 0.4, t0) == 0);   // +0.8 buffered
  assert(win_acc.Accumulate(false, 0.2, t0 + std::chrono::milliseconds(300)) == 0);  // >250ms reset -> +0.4 buffered, no emit

  // Slow individual ticks in Device Manager must arrive as whole notches,
  // while a precise browser scroll must remain sub-notch.
  assert(WindowsPixelWheelAccumulator::NeedsWholeNotches(L"SysTreeView32"));
  assert(!WindowsPixelWheelAccumulator::NeedsWholeNotches(L"Chrome_WidgetWin_1"));
  win_acc.Reset();
  for (int i = 0; i < 6; ++i) {
    const auto now = t0 + std::chrono::milliseconds(400 * i);
    assert(win_acc.AccumulateForTarget(true, 10, 42, now) == (i == 5 ? 120 : 0));
    assert(win_acc.AccumulateForTarget(false, -5, 42, now) == 0);
  }
  auto next = t0 + std::chrono::milliseconds(2050);
  assert(win_acc.AccumulateForTarget(false, -30, 42, next) == -120);
  assert(win_acc.AccumulateForTarget(true, 50, 42, next) == 0);
  assert(win_acc.AccumulateForTarget(true, 20, 43, next) == 0);
  assert(win_acc.AccumulateForTarget(true, -60, 43, next) == -120);
  assert(win_acc.AccumulateForTarget(true, 7, 0, next) == 14);
  assert(win_acc.AccumulateForTarget(true, 48, 43, next) == 0);
  assert(win_acc.AccumulateForTarget(true, 12, 43, next + std::chrono::seconds(3)) == 0);

  // 3. TrackpadPinchZoomState: Begin/Update/End modifier pairing & accumulation.
  TrackpadPinchZoomState pinch;
  auto b = pinch.Begin();
  assert(b.press_modifier && !b.release_modifier && b.zoom_steps == 0);
  assert(pinch.Active());
  auto u1 = pinch.Update(0.04);
  assert(!u1.press_modifier && u1.zoom_steps == 0);
  auto u2 = pinch.Update(0.05);  // total 0.09 >= 0.08 -> +1 step
  assert(u2.zoom_steps == 1);
  auto u3 = pinch.Update(-0.17);  // -2 steps
  assert(u3.zoom_steps == -2);
  auto e1 = pinch.End();
  assert(e1.release_modifier && !pinch.Active());
  auto e2 = pinch.End();  // Idempotent, never double-release
  assert(!e2.release_modifier && !pinch.Active());

  // 4. ScrollAccumulator fast-flick clamp raised to 10 notches (not truncated at 2).
#if defined(__APPLE__) || defined(_WIN32)
  ScrollAccumulator legacy_acc;
  assert(legacy_acc.Consume(true, 500.0f, 100) == 8);
  assert(legacy_acc.Consume(true, -11 * ScrollAccumulator::kPixelsPerNotch, 100) == -10);
#else
  assert(ScrollAccumulator{}.Consume(true, 500.0f, 100) == 1);
#endif
}

#ifdef _WIN32
void TestWindowsCursorBitmapExtraction() {
  WindowsCursorState sampler;
  const LPCTSTR ids[] = {IDC_ARROW, IDC_IBEAM, IDC_HAND, IDC_SIZENWSE};
  int extracted = 0;
  for (LPCTSTR id : ids) {
    HCURSOR hcur = LoadCursor(nullptr, id);
    if (!hcur) continue;
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    ci.flags = CURSOR_SHOWING;
    ci.hCursor = hcur;
    CursorState state{};
    std::string b64;
    sampler.Sample(ci, false, &state, &b64);
    assert(state.visible);
    assert(state.image_hash != 0);
    assert(state.image_width >= 16 && state.image_width <= kMaxCursorImageDim);
    assert(state.image_height >= 16 && state.image_height <= kMaxCursorImageDim);
    assert(state.image_scale >= 0.5f && state.image_scale <= 8.0f);
    assert(!b64.empty());

    std::vector<uint8_t> rgba;
    const size_t pixels = static_cast<size_t>(state.image_width) * state.image_height;
    assert(DecodeCursorRgbaRleBase64(b64, state.image_width, state.image_height, &rgba));
    assert(rgba.size() == pixels * 4);
    bool has_visible_pixel = false;
    for (size_t i = 3; i < rgba.size(); i += 4) {
      if (rgba[i] > 0) {
        has_visible_pixel = true;
        break;
      }
    }
    assert(has_visible_pixel);

    // Position is local. Moving the host pointer must not change its artwork
    // or hotspot, and a baked-in pointer must not produce a second image.
    ci.ptScreenPos = {913, 517};
    CursorState cached{};
    std::string cached_b64;
    sampler.Sample(ci, false, &cached, &cached_b64);
    assert(cached.image_hash == state.image_hash);
    assert(cached_b64 == b64);
    assert(cached.hotspot_x == state.hotspot_x && cached.hotspot_y == state.hotspot_y);
    sampler.Sample(ci, true, &cached, &cached_b64);
    assert(!cached.visible && !cached.image_hash && cached_b64.empty());
    ++extracted;
  }
  assert(extracted == 4);
  std::cout << "WindowsCursorState live HCURSOR extraction verified ("
            << extracted << " system cursors, RGBA8+RLE+cache OK)\n";
}
#endif

}  // namespace

int main() {
  TestLiveVideoSettings();
  TestConfigCenterStreamOptionPersistence();
  TestCursorImageCodecAndWireRoundtrip();
  TestTrackpadScrollPolicyAndPinchState();
#ifdef _WIN32
  TestWindowsCursorBitmapExtraction();
#endif
  std::cout << "stream_prefs_cursor_trackpad_test: ALL PASSED\n";
  return 0;
}

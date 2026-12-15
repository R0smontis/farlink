/*
 * @Author: Farlink contributors
 * @Date: 2026-11-26
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Round-trip checks for persisted video settings. The codec selector writes
 * through ConfigCenter::SetVideoEncodeFormat; this test drives the same
 * setter/getter pair against a temporary INI file and confirms:
 *   1. write -> restart-equivalent reload -> the value is restored;
 *   2. an out-of-range value already in the file falls back to the safe
 *      default rather than an invalid codec;
 *   3. on Apple hosts a fresh profile (no key) defaults to HEVC, elsewhere
 *      to H.264.
 * No GUI, no network: ConfigCenter is plain INI I/O.
 */

#include "config_center.h"

#include <video_frame_rate.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {

using crossdesk::ConfigCenter;

int failures = 0;

void Expect(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

// Write a raw INI body so we can seed values the setter would never produce
// (e.g. an out-of-range codec) and confirm how Load() sanitizes them.
void SeedIni(const std::string& path, const std::string& body) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << body;
}

}  // namespace

int main() {
  namespace fs = std::filesystem;
#ifdef _WIN32
  const auto process_id = ::_getpid();
#else
  const auto process_id = ::getpid();
#endif
  const fs::path dir = fs::temp_directory_path() /
      ("crossdesk_codec_test_" + std::to_string(process_id));
  fs::create_directories(dir);
  const std::string config = (dir / "config.ini").string();
  {
    const auto legacy = (dir / "legacy-host.ini").string();
    SeedIni(legacy, "[Settings]\nlock_on_disconnect=true\nenable_privacy_screen=false\n");
    ConfigCenter host(legacy);
    Expect(!host.IsEnablePrivacyScreen(), "removing the legacy lock preference must preserve privacy settings");
    Expect(host.ApplySharedHostConfig("[Settings]\nshared_identity_config_version=1\n"
                                      "lock_on_disconnect=true\ntrusted_devices_only=true\n") == 0,
           "hosts must still accept shared settings from an older controller");
    std::ifstream input(legacy, std::ios::binary);
    const std::string persisted((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    const auto exported = host.ExportSharedHostConfig();
    Expect(input.is_open() && !persisted.empty() && persisted.find("lock_on_disconnect") == std::string::npos &&
               exported.find("lock_on_disconnect") == std::string::npos,
           "loading or importing a legacy preference must not republish it to the host");
  }
  {
    const auto path = (dir / "inbound-policy.ini").string();
    ConfigCenter local(path);
    ConfigCenter machine((dir / "managed-inbound-policy.ini").string());
    Expect(local.IsRemoteAssistAllowed() && local.AllowSameAccountControl() &&
               !local.IsTrustedDevicesOnly() && !local.ConfirmIncomingConnections(),
           "a fresh host allows assistance and same-account control");
    Expect(machine.SetRemoteAssistAllowed(false) == 0 &&
               machine.ApplySharedHostConfig(local.ExportSharedHostConfig()) == 0 &&
               machine.IsRemoteAssistAllowed() && machine.AllowSameAccountControl(),
           "the machine host receives the local policy through shared host settings");
    Expect(local.SetRemoteAssistAllowed(false) == 0 && local.SetAllowSameAccountControl(false) == 0 &&
               !local.AllowSameAccountControl() &&
               machine.ApplySharedHostConfig(local.ExportSharedHostConfig()) == 0,
           "a machine host can apply and persist revocation of both policies");
    ConfigCenter reopened((dir / "managed-inbound-policy.ini").string());
    Expect(reopened.ApplySharedHostConfig("[Settings]\nshared_identity_config_version=1\n") == 0 &&
               !reopened.IsRemoteAssistAllowed() && !reopened.AllowSameAccountControl(),
           "a legacy IPC settings snapshot cannot reopen a restricted host");
    SeedIni(path, "[Settings]\nallow_same_account_control=false\n");
    ConfigCenter legacy(path);
    Expect(legacy.IsRemoteAssistAllowed() && legacy.IsVideoTrueColor444(),
           "existing profiles without explicit choices allow assistance and 4:4:4");
    SeedIni(path, "[Settings]\nflutter_remote_assist_allowed=0\n");
    ConfigCenter disabled(path);
    Expect(!disabled.IsRemoteAssistAllowed() && disabled.Save() == 0 && !ConfigCenter(path).IsRemoteAssistAllowed(),
           "an explicit numeric assistance opt-out must survive a full save");
    SeedIni(path, "[Settings]\nflutter_remote_assist_allowed=true\n");
    ConfigCenter unconfigured(path);
    Expect(unconfigured.IsRemoteAssistAllowed() && unconfigured.AllowSameAccountControl(),
           "a profile without a same-account preference allows same-account control");
    SeedIni(path, "[Settings]\nflutter_remote_assist_allowed=true\nallow_same_account_control=false\n");
    ConfigCenter restricted(path);
    Expect(restricted.IsRemoteAssistAllowed() && !restricted.AllowSameAccountControl(),
           "explicit false disables same-account control even when assistance is allowed");
    for (const char* value : {"yes", "unknown"}) {
      SeedIni(path, "[Settings]\nflutter_remote_assist_allowed=unknown\nallow_same_account_control=" +
                        std::string(value) + "\n");
      ConfigCenter malformed(path);
      Expect(!malformed.IsRemoteAssistAllowed() && !malformed.AllowSameAccountControl(),
             "malformed local preferences do not opt a host in");
    }
  }
  {
    const auto path = (dir / "desktop_prefs.ini").string();
    ConfigCenter writer(path);
    auto prefs = writer.GetDesktopPreferences();
    prefs.prefer_fast_lan_route = false;
    prefs.discover_paired_shortcuts = false;
    prefs.show_network_overlay = true;
    prefs.silent_autostart = false;
    prefs.turn_mode = ConfigCenter::TURN_MODE::DISABLED;
    prefs.default_bitrate_mbps = 8;
    prefs.default_cursor_mode = 2;
    prefs.gap_compensation = false;
    Expect(writer.SetDesktopPreferences(prefs) == 0 && writer.SetForceRelay(false) == 0,
           "committing direct-only and turning off forced relay keep TURN disabled");
    Expect(writer.SetDeviceCursorMode("manual", 0) == 0 && writer.SetVideoBitrateCapBps("manual", 0) == 0,
           "an explicit automatic choice can override a fixed desktop default");
    prefs.default_bitrate_mbps = 501;
    prefs.prefer_fast_lan_route = true;
    Expect(writer.SetDesktopPreferences(prefs) != 0, "an invalid advanced draft is rejected as a whole");
    ConfigCenter reader(path);
    Expect(!reader.PreferFastLanRoute() && !reader.DiscoverPairedShortcuts() &&
               reader.ShowNetworkOverlay() && !reader.SilentAutostart() &&
               !reader.VideoGapCompensationEnabled() && reader.GetTurnMode() == ConfigCenter::TURN_MODE::DISABLED,
           "advanced routing, opt-out, overlay, and login preferences survive restart");
    Expect(reader.GetVideoBitrateCapBps("new") == 8'000'000 && reader.GetDeviceCursorMode("new") == 2 &&
               reader.GetVideoBitrateCapBps("manual") == 0 && reader.GetDeviceCursorMode("manual") == 0,
           "new devices inherit global defaults without overriding explicit per-device choices");
  }

  // 1. Write then reload: the persisted value survives a restart.
  {
    ConfigCenter writer(config);
    if (writer.SetVideoEncodeFormat(MiniRtcVideoCodec::H264) != 0) {
      std::cerr << "FAIL: SetVideoEncodeFormat(H264) must succeed\n";
      ++failures;
    }
    if (writer.SetVideoEncodeFormat(MiniRtcVideoCodec::H265) != 0) {
      std::cerr << "FAIL: SetVideoEncodeFormat(H265) must succeed\n";
      ++failures;
    }
  }
  {
    ConfigCenter reader(config);
    Expect(reader.GetVideoEncodeFormat() == MiniRtcVideoCodec::H265,
           "written H265 must be restored after reload");
  }
  {
    // Overwrite with H264 and confirm the persisted value flips.
    ConfigCenter writer(config);
    writer.SetVideoEncodeFormat(MiniRtcVideoCodec::H264);
  }
  {
    ConfigCenter reader(config);
    Expect(reader.GetVideoEncodeFormat() == MiniRtcVideoCodec::H264,
           "written H264 must be restored after reload");
  }

  // 2. An invalid stored value sanitizes to the SAME platform default a
  //    missing key uses — never a hard-coded H.264. On Apple that is HEVC,
  //    elsewhere H.264. One platform default, one behaviour for both cases.
#if defined(__APPLE__) || defined(_WIN32)
  const MiniRtcVideoCodec kPlatformDefault = MiniRtcVideoCodec::H265;
#else
  const MiniRtcVideoCodec kPlatformDefault = MiniRtcVideoCodec::H264;
#endif
  SeedIni(config, "[Settings]\nvideo_encode_format = 99\n");
  {
    ConfigCenter reader(config);
    Expect(reader.GetVideoEncodeFormat() == kPlatformDefault,
           "out-of-range stored codec must fall back to the platform default");
  }

  // 3. A fresh profile (key absent) uses the same platform default.
  fs::remove(config);
  {
    ConfigCenter fresh(config);
    Expect(fresh.GetVideoEncodeFormat() == kPlatformDefault,
           "fresh profile must use the platform default");
  }

  // 4. Frame-rate preference round-trip. The stored preference is the user's
  //    remembered choice and is NEVER rewritten by a capability/display clamp:
  //    it round-trips verbatim, while the session-start rate is derived from it
  //    through EffectiveVideoFrameRate(preference, capability, display).
  fs::remove(config);
  {
    ConfigCenter writer(config);
    if (writer.SetVideoFrameRatePreference(144) != 0) {
      std::cerr << "FAIL: SetVideoFrameRatePreference(144) must succeed\n";
      ++failures;
    }
  }
  {
    ConfigCenter reader(config);
    // Stock peer (no high-fps) + the persisted 144 preference: the session
    // opens at 60 (the highest tier a stock peer offers), but the preference
    // itself stays 144 so a later capable peer/display can use it.
    Expect(reader.GetVideoFrameRatePreference() == 144,
           "stored 144 preference must round-trip unclamped");
    Expect(crossdesk::EffectiveVideoFrameRate(reader.GetVideoFrameRatePreference(),
                                              /*peer_high_fps=*/false, 60.0) == 60,
           "stock peer must clamp the session to 60 even with a 144 preference");
    // Capable peer + 120 Hz panel: session opens at 120.
    Expect(crossdesk::EffectiveVideoFrameRate(reader.GetVideoFrameRatePreference(),
                                              /*peer_high_fps=*/true, 120.0) == 120,
           "capable peer + 120 Hz panel must yield a 120 session");
  }

  // 5. Invalid / missing frame-rate preference falls back to the 60 default.
  SeedIni(config, "[Settings]\nvideo_frame_rate_preference = 999\n");
  {
    ConfigCenter reader(config);
    Expect(reader.GetVideoFrameRatePreference() == 60,
           "invalid frame-rate preference must fall back to 60");
  }
  fs::remove(config);
  {
    ConfigCenter fresh(config);
    Expect(fresh.GetVideoFrameRatePreference() == 60,
           "fresh profile frame-rate preference must default to 60");
  }
  Expect(!ConfigCenter(config).VideoGapCompensationEnabled(),
         "fresh profile must default video_gap_compensation to disabled");
  // Legacy untouched default bitrate tiers migrate to non-colliding defaults.
  SeedIni(config,
          "[Settings]\nvideo_bitrate_tiers = "
          "[{\"name\":\"自动（原画）\",\"mbps\":0},{\"name\":\"原画\",\"mbps\":30},"
          "{\"name\":\"超清\",\"mbps\":14},{\"name\":\"高清\",\"mbps\":8}]\n");
  {
    const auto migrated = ConfigCenter(config).GetBitrateTiers();
    Expect(migrated.size() == 4 && migrated[0].name == "自动" &&
               migrated[1].name == "高" && migrated[2].name == "中" &&
               migrated[3].name == "低",
           "untouched legacy default bitrate tiers must migrate to clean names");
  }

  SeedIni(config, "[Settings]\nvideo_gap_compensation = true\n");
  {
    ConfigCenter writer(config);
    Expect(writer.SetVideoGapCompensation(false) == 0, "save disabled gap compensation");
  }
  {
    ConfigCenter saved(config);
    Expect(!saved.VideoGapCompensationEnabled(), "disabled compensation survives restart");
    Expect(saved.SetVideoGapCompensation(true) == 0, "save re-enabled gap compensation");
  }
  Expect(ConfigCenter(config).VideoGapCompensationEnabled(), "re-enabled compensation survives restart");

  // 6. A non-tier value the setter rejects must not be written.
  fs::remove(config);
  {
    ConfigCenter writer(config);
    Expect(writer.SetVideoFrameRatePreference(75) != 0,
           "SetVideoFrameRatePreference must reject a non-tier value");
    Expect(writer.GetVideoFrameRatePreference() == 60,
           "rejected frame-rate preference must leave the default in place");
  }

  // 7. A missing setting permits true color. Explicit choices survive reloads.
  SeedIni(config, "[Settings]\nvideo_true_color_444 = 2\n");
  Expect(!ConfigCenter(config).IsVideoTrueColor444(), "invalid 4:4:4 preference must be off");
  fs::remove(config);
  {
    ConfigCenter fresh(config);
    Expect(fresh.IsVideoTrueColor444(), "fresh profile must allow 4:4:4 negotiation");
    Expect(fresh.SetVideoTrueColor444(false) == 0, "must persist an explicit opt-out");
  }
  {
    ConfigCenter disabled(config);
    Expect(!disabled.IsVideoTrueColor444(), "an explicit 0 overrides the default");
    Expect(disabled.SetVideoTrueColor444(true) == 0, "must persist 4:4:4");
  }
  {
    ConfigCenter saved(config);
    Expect(saved.IsVideoTrueColor444(), "4:4:4 must survive reload");
    Expect(saved.Save() == 0, "full save must succeed");
  }
  {
    ConfigCenter saved(config);
    Expect(saved.IsVideoTrueColor444(), "full save must retain 4:4:4");
    Expect(saved.SetVideoTrueColor444(false) == 0, "must persist 4:2:0");
  }
  Expect(!ConfigCenter(config).IsVideoTrueColor444(), "opting out must survive reload");

  // 8. Network overlay lock state. A fresh profile is locked (display-only);
  //    missing keys from legacy profiles must also resolve to locked.
  fs::remove(config);
  {
    ConfigCenter fresh(config);
    const auto ov = fresh.GetNetworkOverlayConfig();
    Expect(!fresh.ShowNetworkOverlay(), "fresh profiles must start with the overlay hidden");
    Expect(!ov.editable, "fresh network overlay must default to locked");
    Expect(ov.width == 136 && ov.height == 186,
           "fresh network overlay must keep the default geometry");
  }

  // 9. Editing state and geometry round-trip together.
  {
    ConfigCenter writer(config);
    ConfigCenter::NetworkOverlayConfig ov{};
    ov.editable = true;
    ov.x_ratio = 0.42f;
    ov.y_ratio = 0.11f;
    ov.x_logical = 134.25f;
    ov.y_logical = 67.5f;
    ov.width = 220;
    ov.height = 240;
    ov.show_codec = true;
    ov.show_clock = false;
    Expect(writer.SetNetworkOverlayConfig(ov) == 0,
           "persisting an editable overlay config must succeed");
    Expect(writer.SetShowNetworkOverlay(true) == 0,
           "turning on the overlay must persist");
  }
  {
    ConfigCenter reader(config);
    const auto ov = reader.GetNetworkOverlayConfig();
    Expect(ov.editable, "overlay edit state must survive reload");
    Expect(reader.ShowNetworkOverlay(), "visible overlay must survive reload");
    Expect(ov.width == 220 && ov.height == 240,
           "overlay geometry must survive reload");
    Expect(ov.x_logical == 134.25f && ov.y_logical == 67.5f,
           "fractional logical overlay position must survive reload exactly");
    Expect(ov.show_codec && !ov.show_clock,
           "unrelated overlay field toggles must survive reload");
  }

  // 10. Locking again persists an explicit locked state.
  {
    ConfigCenter writer(config);
    auto ov = writer.GetNetworkOverlayConfig();
    ov.editable = false;
    Expect(writer.SetNetworkOverlayConfig(ov) == 0,
           "persisting a locked overlay config must succeed");
    Expect(writer.SetShowNetworkOverlay(false) == 0,
           "turning off the overlay must persist");
  }
  {
    ConfigCenter reader(config);
    Expect(!reader.GetNetworkOverlayConfig().editable,
           "explicit lock must survive reload");
    const auto ov = reader.GetNetworkOverlayConfig();
    Expect(!reader.ShowNetworkOverlay() && ov.width == 220 && ov.height == 240 &&
               ov.x_logical == 134.25f && ov.y_logical == 67.5f,
           "hiding the overlay must survive reload and retain its geometry");
  }

  // 11. Legacy JSON without the "editable" key stays locked while its stored
  //     geometry and field toggles are honored.
  SeedIni(config,
          "[Settings]\nnetwork_overlay_config = "
          "{\"x_ratio\":0.25,\"y_ratio\":0.4,\"width\":200,\"height\":220,"
          "\"font_size\":13,\"opacity_percent\":90,\"layout_mode\":1,"
          "\"show_clock\":false,\"show_codec\":true}\n");
  {
    ConfigCenter legacy(config);
    const auto ov = legacy.GetNetworkOverlayConfig();
    Expect(!ov.editable, "legacy overlay config without editable must load locked");
    Expect(!ov.x_logical && !ov.y_logical && ov.x_ratio == 0.25f && ov.y_ratio == 0.4f,
           "legacy overlay positions must retain both fallback ratios");
    Expect(ov.width == 200 && ov.height == 220,
           "legacy overlay geometry must still load");
    Expect(ov.layout_mode == 1 && ov.font_size == 13 && ov.opacity_percent == 90,
           "legacy overlay appearance must still load");
    Expect(!ov.show_clock && ov.show_codec,
           "legacy overlay field toggles must still load");
  }

  // 12. Out-of-range geometry is clamped even while unlocked.
  {
    ConfigCenter writer(config);
    ConfigCenter::NetworkOverlayConfig ov{};
    ov.editable = true;
    ov.width = 900;
    ov.height = 5;
    Expect(writer.SetNetworkOverlayConfig(ov) == 0,
           "clamped overlay config must persist");
  }
  {
    ConfigCenter reader(config);
    const auto ov = reader.GetNetworkOverlayConfig();
    Expect(ov.width == 460 && ov.height == 36,
           "overlay geometry must be clamped to supported bounds");
    Expect(ov.editable, "clamping must not drop the edit state");
  }

  // 13. Fresh profiles expose one meaningful default preset whose layout is
  //     exactly the effective overlay layout, so the presets section is never
  //     an unusable empty picker.
  fs::remove(config);
  {
    ConfigCenter fresh(config);
    const auto presets = fresh.GetNetworkOverlayPresets();
    Expect(presets.size() == 1, "fresh profile must seed one overlay preset");
    if (presets.size() == 1) {
      Expect(presets[0].name == ConfigCenter::kDefaultNetworkOverlayPresetName,
             "fresh preset must use the default name");
      Expect(presets[0].config == fresh.GetNetworkOverlayConfig(),
             "fresh default preset must match the effective layout");
      Expect(fresh.GetActiveNetworkOverlayPreset() ==
                 ConfigCenter::kDefaultNetworkOverlayPresetName,
             "fresh default preset must be active");
    }
  }

  // 14. A named preset set and its active selection round-trip together, and
  //     activating a preset makes its layout the effective layout.
  fs::remove(config);
  ConfigCenter::NetworkOverlayPreset work;
  work.name = "工作";
  work.config.width = 180;
  work.config.show_codec = true;
  work.config.editable = true;
  ConfigCenter::NetworkOverlayPreset demo;
  demo.name = "演示";
  demo.config.width = 300;
  demo.config.height = 200;
  demo.config.x_logical = 182.75f;
  demo.config.y_logical = 49.5f;
  demo.config.opacity_percent = 60;
  demo.config.layout_mode = 1;
  {
    ConfigCenter writer(config);
    Expect(writer.SetNetworkOverlayPresetState({work, demo}, "演示") == 0,
           "persisting two named presets must succeed");
    Expect(writer.GetNetworkOverlayConfig() == demo.config,
           "activating a preset must apply its layout immediately");
    Expect(writer.GetActiveNetworkOverlayPreset() == "演示",
           "activating a preset must persist its name");
    Expect(!writer.ShowNetworkOverlay(), "applying a preset must not show a hidden overlay");
    Expect(writer.SetShowNetworkOverlay(true) == 0 &&
               writer.GetActiveNetworkOverlayPreset() == "演示" &&
               writer.GetNetworkOverlayConfig() == demo.config,
           "visibility changes must leave the active preset and geometry intact");
    Expect(writer.SetNetworkOverlayConfig(writer.GetNetworkOverlayConfig()) == 0,
           "saving an unchanged layout must succeed");
    Expect(writer.GetActiveNetworkOverlayPreset() == "演示",
           "saving an unchanged layout must keep the active preset");
  }
  {
    ConfigCenter reader(config);
    const auto presets = reader.GetNetworkOverlayPresets();
    Expect(presets.size() == 2, "both presets must survive reload");
    if (presets.size() == 2) {
      Expect(presets[0].name == "工作" && presets[1].name == "演示",
             "preset names and order must survive reload");
      Expect(presets[0].config == work.config &&
                 presets[1].config == demo.config,
             "preset layouts must survive reload");
    }
    Expect(reader.GetActiveNetworkOverlayPreset() == "演示",
           "active preset must survive reload");
    Expect(reader.GetNetworkOverlayConfig() == demo.config,
           "effective layout must match the active preset after reload");
  }

  // 15. Rename trims surrounding whitespace, keeps the active marker attached
  //     and lets an update replace one preset without touching the others.
  {
    ConfigCenter writer(config);
    auto presets = writer.GetNetworkOverlayPresets();
    presets[0].name = "  夜间  ";
    presets[1].config.width = 222;
    Expect(writer.SetNetworkOverlayPresetState(presets, "夜间") == 0,
           "renaming and updating presets must succeed");
  }
  {
    ConfigCenter reader(config);
    const auto presets = reader.GetNetworkOverlayPresets();
    Expect(presets.size() == 2 && presets[0].name == "夜间",
           "preset rename must be trimmed and persisted");
    Expect(presets[0].config.width == 180,
           "renaming must not alter the other preset fields");
    Expect(presets[0].config.editable,
           "preset edit-lock state must survive reload");
    Expect(presets[1].config.width == 222,
           "replacing a preset layout must persist");
    Expect(reader.GetActiveNetworkOverlayPreset() == "夜间",
           "renaming the active preset must move the active marker");
    Expect(reader.GetNetworkOverlayConfig() == presets[0].config,
           "renaming the active preset must keep its layout effective");
  }

  // 16. Preset layouts use the same authoritative bounds as the live overlay.
  {
    ConfigCenter writer(config);
    ConfigCenter::NetworkOverlayPreset clamped;
    clamped.name = "越界";
    clamped.config.x_ratio = -1.0f;
    clamped.config.y_ratio = 2.0f;
    clamped.config.width = 900;
    clamped.config.height = 5;
    clamped.config.font_size = 99;
    clamped.config.opacity_percent = 1;
    clamped.config.layout_mode = 5;
    clamped.config.show_loss = false;
    Expect(writer.SetNetworkOverlayPresetState({clamped}, "越界") == 0,
           "persisting an out-of-range preset must succeed");
  }
  {
    ConfigCenter reader(config);
    const auto presets = reader.GetNetworkOverlayPresets();
    Expect(presets.size() == 1, "clamped preset must survive reload");
    if (presets.size() == 1) {
      const auto& c = presets[0].config;
      Expect(c.x_ratio == 0.0f && c.y_ratio == 1.0f,
             "preset position ratios must be clamped");
      Expect(c.width == 460 && c.height == 36,
             "preset geometry must be clamped");
      Expect(c.font_size == 24 && c.opacity_percent == 20,
             "preset font and opacity must be clamped");
      Expect(c.layout_mode == 1, "preset layout mode must be clamped");
      Expect(!c.show_loss, "preset field toggles must survive clamping");
    }
    Expect(reader.GetNetworkOverlayConfig() == presets[0].config,
           "clamped active preset must become the effective layout");
  }

  // 17. Invalid drafts are rejected as one transaction: no partial list, no
  //     changed active marker, no changed effective layout.
  {
    ConfigCenter writer(config);
    const auto before_presets = writer.GetNetworkOverlayPresets();
    const auto before_active = writer.GetActiveNetworkOverlayPreset();
    const auto before_config = writer.GetNetworkOverlayConfig();
    ConfigCenter::NetworkOverlayPreset empty_name;
    ConfigCenter::NetworkOverlayPreset duplicate_a;
    duplicate_a.name = "重复";
    ConfigCenter::NetworkOverlayPreset duplicate_b;
    duplicate_b.name = "重复";
    ConfigCenter::NetworkOverlayPreset overlong;
    overlong.name = std::string(ConfigCenter::kMaxNetworkOverlayPresetNameBytes + 1,
                                'a');
    std::vector<ConfigCenter::NetworkOverlayPreset> too_many;
    for (int i = 0; i < 9; ++i) {
      ConfigCenter::NetworkOverlayPreset entry;
      entry.name = "预设 " + std::to_string(i);
      too_many.push_back(entry);
    }
    Expect(writer.SetNetworkOverlayPresetState({empty_name}, "") == -1,
           "empty preset names must be rejected");
    Expect(writer.SetNetworkOverlayPresetState({duplicate_a, duplicate_b}, "重复") == -1,
           "duplicate preset names must be rejected");
    Expect(writer.SetNetworkOverlayPresetState({overlong}, "") == -1,
           "over-long preset names must be rejected");
    Expect(writer.SetNetworkOverlayPresetState(too_many, "预设 0") == -1,
           "more than the maximum number of presets must be rejected");
    Expect(writer.SetNetworkOverlayPresetState(before_presets, "不存在") == -1,
           "an unknown active preset must be rejected");
    Expect(writer.GetNetworkOverlayPresets() == before_presets,
           "rejected drafts must not change the stored preset list");
    Expect(writer.GetActiveNetworkOverlayPreset() == before_active,
           "rejected drafts must not change the active preset");
    Expect(writer.GetNetworkOverlayConfig() == before_config,
           "rejected drafts must not change the effective layout");
  }

  // 18. Removing every preset is repaired into one default captured from the
  //     current layout instead of persisting an empty picker.
  {
    ConfigCenter writer(config);
    auto custom = writer.GetNetworkOverlayConfig();
    custom.width = 260;
    custom.show_fps = false;
    Expect(writer.SetNetworkOverlayConfig(custom) == 0,
           "custom layout must persist before the empty-preset repair");
    Expect(writer.SetNetworkOverlayPresetState({}, "") == 0,
           "an empty preset list must be repaired, not rejected");
    const auto presets = writer.GetNetworkOverlayPresets();
    Expect(presets.size() == 1 &&
               presets[0].name == ConfigCenter::kDefaultNetworkOverlayPresetName,
           "empty preset list must become one default preset");
    Expect(presets.size() == 1 && presets[0].config == custom,
           "repaired default preset must capture the current layout");
    Expect(writer.GetActiveNetworkOverlayPreset() ==
               ConfigCenter::kDefaultNetworkOverlayPresetName,
           "repaired default preset must be active");
    Expect(writer.GetNetworkOverlayConfig() == custom,
           "repairing presets must not change the effective layout");
  }
  {
    ConfigCenter reader(config);
    const auto presets = reader.GetNetworkOverlayPresets();
    Expect(presets.size() == 1 && presets[0].config.width == 260 &&
               !presets[0].config.show_fps,
           "repaired default preset must survive reload");
  }

  // 19. Editing the live overlay detaches the active marker without rewriting
  //     the preset snapshot; choosing the preset again is the only way back.
  {
    ConfigCenter writer(config);
    ConfigCenter::NetworkOverlayPreset night;
    night.name = "夜间";
    night.config.width = 200;
    ConfigCenter::NetworkOverlayPreset day;
    day.name = "白天";
    day.config.width = 240;
    Expect(writer.SetNetworkOverlayPresetState({night, day}, "夜间") == 0,
           "activatable presets must persist");
    auto edited = writer.GetNetworkOverlayConfig();
    edited.width = 333;
    Expect(writer.SetNetworkOverlayConfig(edited) == 0,
           "direct overlay edit must persist");
    Expect(writer.GetActiveNetworkOverlayPreset().empty(),
           "direct overlay edit must clear the active preset marker");
    const auto presets = writer.GetNetworkOverlayPresets();
    Expect(presets.size() == 2 && presets[0].config.width == 200,
           "direct overlay edit must not rewrite the preset snapshot");
  }
  {
    ConfigCenter reader(config);
    Expect(reader.GetActiveNetworkOverlayPreset().empty(),
           "cleared active marker must survive reload");
    Expect(reader.GetNetworkOverlayConfig().width == 333,
           "direct overlay edit must survive reload");
  }

  // 20. Legacy profiles without preset keys migrate their effective layout
  //     into the default preset and write the migrated state back to disk.
  SeedIni(config,
          "[Settings]\nnetwork_overlay_config = "
          "{\"x_ratio\":0.2,\"y_ratio\":0.3,\"width\":210,\"height\":150,"
          "\"show_clock\":false,\"show_codec\":true}\n");
  {
    ConfigCenter legacy(config);
    const auto presets = legacy.GetNetworkOverlayPresets();
    Expect(presets.size() == 1 &&
               presets[0].name == ConfigCenter::kDefaultNetworkOverlayPresetName,
           "legacy profile must seed one default preset");
    Expect(presets.size() == 1 &&
               presets[0].config == legacy.GetNetworkOverlayConfig(),
           "legacy default preset must capture the stored layout");
    Expect(legacy.GetActiveNetworkOverlayPreset() ==
               ConfigCenter::kDefaultNetworkOverlayPresetName,
           "legacy default preset must be active");
  }
  {
    std::ifstream in(config, std::ios::binary);
    const std::string body((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    Expect(body.find("network_overlay_presets") != std::string::npos,
           "legacy migration must persist the preset list");
    Expect(body.find("默认布局") != std::string::npos,
           "legacy migration must persist the default preset name");
  }

  // 21. Malformed or partially invalid preset arrays fall back to the default
  //     preset and keep only valid, uniquely named entries.
  SeedIni(config,
          "[Settings]\nnetwork_overlay_config = {\"width\":230}\n"
          "network_overlay_presets = \"not-a-list\"\n"
          "network_overlay_active_preset = 工作\n");
  {
    ConfigCenter repaired(config);
    const auto presets = repaired.GetNetworkOverlayPresets();
    Expect(presets.size() == 1 &&
               presets[0].name == ConfigCenter::kDefaultNetworkOverlayPresetName,
           "malformed preset JSON must seed the default preset");
    Expect(repaired.GetNetworkOverlayConfig().width == 230,
           "malformed preset JSON must not disturb the effective layout");
  }
  SeedIni(config,
          "[Settings]\nnetwork_overlay_config = {\"width\":200}\n"
          "network_overlay_presets = ["
          "{\"name\":\"工作\",\"config\":{\"width\":200}},"
          "{\"name\":\"工作\",\"config\":{\"width\":210}},"
          "{\"name\":\"  \",\"config\":{\"width\":220}},"
          "{\"name\":\"坏配置\"},"
          "42]\n"
          "network_overlay_active_preset = 工作\n");
  {
    ConfigCenter partial(config);
    const auto presets = partial.GetNetworkOverlayPresets();
    Expect(presets.size() == 1 && presets[0].name == "工作",
           "invalid and duplicate preset entries must be dropped");
    Expect(partial.GetActiveNetworkOverlayPreset() == "工作",
           "a valid active preset must survive partial repair");
  }

  // 22. A stored active name whose layout diverged from the effective layout
  //     is cleared rather than falsely highlighting a preset.
  SeedIni(config,
          "[Settings]\nnetwork_overlay_config = {\"width\":300}\n"
          "network_overlay_presets = "
          "[{\"name\":\"工作\",\"config\":{\"width\":200}}]\n"
          "network_overlay_active_preset = 工作\n");
  {
    ConfigCenter diverged(config);
    Expect(diverged.GetActiveNetworkOverlayPreset().empty(),
           "diverged active preset must be cleared on load");
    Expect(diverged.GetNetworkOverlayConfig().width == 300,
           "diverged active preset must not rewrite the effective layout");
    const auto presets = diverged.GetNetworkOverlayPresets();
    Expect(presets.size() == 1 && presets[0].config.width == 200,
           "diverged active preset snapshot must be preserved");
  }

  // 23. Removing presets keeps the remaining selection coherent: dropping the
  //     active preset detaches the layout instead of silently switching to
  //     another preset, while dropping a non-active preset keeps the active
  //     layout in force.
  {
    ConfigCenter writer(config);
    ConfigCenter::NetworkOverlayPreset night;
    night.name = "夜间";
    night.config.width = 200;
    ConfigCenter::NetworkOverlayPreset day;
    day.name = "白天";
    day.config.width = 240;
    Expect(writer.SetNetworkOverlayPresetState({night, day}, "白天") == 0,
           "day preset must become active before removal");
    Expect(writer.SetNetworkOverlayPresetState({night}, "") == 0,
           "removing the active preset must persist the custom layout");
    Expect(writer.GetActiveNetworkOverlayPreset().empty(),
           "removing the active preset must clear the marker");
    Expect(writer.GetNetworkOverlayConfig().width == 240,
           "removing the active preset must not silently apply another layout");
    Expect(writer.SetNetworkOverlayPresetState({night}, "夜间") == 0,
           "reactivating the remaining preset must succeed");
    Expect(writer.GetNetworkOverlayConfig().width == 200,
           "reactivating a remaining preset must apply its layout");
    ConfigCenter::NetworkOverlayPreset spare;
    spare.name = "备用";
    spare.config.width = 280;
    Expect(writer.SetNetworkOverlayPresetState({night, spare}, "夜间") == 0,
           "adding a non-active preset must succeed");
    Expect(writer.SetNetworkOverlayPresetState({night}, "夜间") == 0,
           "dropping a non-active preset must succeed");
    Expect(writer.GetActiveNetworkOverlayPreset() == "夜间",
           "dropping a non-active preset must keep the active marker");
    Expect(writer.GetNetworkOverlayConfig().width == 200,
           "dropping a non-active preset must keep the active layout");
  }
  {
    ConfigCenter reader(config);
    const auto presets = reader.GetNetworkOverlayPresets();
    Expect(presets.size() == 1 && presets[0].name == "夜间" &&
               presets[0].config.width == 200,
           "remaining preset must survive reload");
    Expect(reader.GetActiveNetworkOverlayPreset() == "夜间",
           "reactivated preset must survive reload");
    Expect(reader.GetNetworkOverlayConfig().width == 200,
           "reactivated layout must survive reload");
  }

  fs::remove_all(dir);
  if (failures == 0) {
    std::cout << "config_video_codec_roundtrip_test: all checks passed\n";
    return 0;
  }
  std::cerr << "config_video_codec_roundtrip_test: " << failures << " failure(s)\n";
  return 1;
}

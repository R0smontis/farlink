/*
 * @Author: Farlink contributors
 * @Date: 2026-11-27
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Deterministic unit test for the Wave-4C stream control ergonomics:
 *
 *  BitrateCapPreset — every preset's index<->bps round-trip, Auto == 0,
 *    invalid-index/unknown-bps fallback to Auto, wire clamping, validation
 *    of exactly the preset set.
 *
 *  StreamHotkeyMatcher — Ctrl+Alt+Right/Left/F recognition, display cycling
 *    wrap-around with 1/2/5 displays, auto-repeat suppression while the
 *    completing key is held, wrong-modifier rejection, unrelated-key priming
 *    reset, key-up swallow tracking, and the matcher reset contract.
 */

#include "features/settings/bitrate_cap_preset.h"
#include "features/settings/video_quality_preset.h"
#include "features/input/input_admission.h"
#include "features/input/stream_hotkey_matcher.h"

#include <iostream>

namespace {

using crossdesk::BitrateCapPreset;
using crossdesk::SessionAcceptsControlInput;
using crossdesk::SessionAcceptsRemoteInput;
using crossdesk::StreamHotkey;
using crossdesk::StreamHotkeyMatcher;

int failures = 0;

void Expect(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

void TestBitrateCapPresets() {
  // Default tiers: 自动 (0), 高 30M, 中 14M, 低 8M (distinct from resolution names).
  Expect(BitrateCapPreset::BpsForIndex(0) == 0, "Auto preset must be 0 bps (no cap)");
  Expect(BitrateCapPreset::BpsForIndex(1) == 30'000'000, "index 1 must be 30 Mbps");
  Expect(BitrateCapPreset::BpsForIndex(2) == 14'000'000, "index 2 must be 14 Mbps");
  Expect(BitrateCapPreset::BpsForIndex(3) == 8'000'000, "index 3 must be 8 Mbps");

  // Index validity.
  Expect(BitrateCapPreset::ValidIndex(0), "index 0 valid");
  Expect(BitrateCapPreset::ValidIndex(3), "index 3 valid");
  Expect(!BitrateCapPreset::ValidIndex(-1), "index -1 invalid");
  Expect(!BitrateCapPreset::ValidIndex(4), "index 4 invalid");

  // Invalid indices fall back to the no-cap contract, never an accidental cap.
  Expect(BitrateCapPreset::BpsForIndex(-1) == 0, "negative index yields no cap");
  Expect(BitrateCapPreset::BpsForIndex(4) == 0, "overflow index yields no cap");
  Expect(BitrateCapPreset::BpsForIndex(1000) == 0, "large index yields no cap");

  // bps -> index round-trip for every default tier.
  for (int index = 0; index < BitrateCapPreset::kCount; ++index) {
    const int bps = BitrateCapPreset::BpsForIndex(index);
    Expect(BitrateCapPreset::IndexForBps(bps) == index,
           "bps->index round-trip must be exact for every default tier");
  }

  // Custom tier round-trip.
  auto custom = BitrateCapPreset::DefaultTiers();
  custom.push_back({"蓝光", 50});
  Expect(BitrateCapPreset::BpsForIndex(custom, 4) == 50'000'000, "custom 50M bps");
  Expect(BitrateCapPreset::IndexForBps(custom, 50'000'000) == 4, "custom 50M index");

  // Auto round-trips through zero; unknown bps falls back to Auto.
  Expect(BitrateCapPreset::IndexForBps(0) == BitrateCapPreset::kAutoIndex,
         "0 bps must map to the Auto index");
  Expect(BitrateCapPreset::IndexForBps(7'999'999) == BitrateCapPreset::kAutoIndex,
         "near-miss bps falls back to Auto");
  Expect(BitrateCapPreset::IndexForBps(-5) == BitrateCapPreset::kAutoIndex,
         "negative bps falls back to Auto");

  // Validation accepts 0 or any integer Mbps in [1, 500].
  Expect(BitrateCapPreset::ValidBps(0), "0 bps valid (Auto)");
  Expect(BitrateCapPreset::ValidBps(8'000'000), "8M valid");
  Expect(BitrateCapPreset::ValidBps(14'000'000), "14M valid");
  Expect(BitrateCapPreset::ValidBps(30'000'000), "30M valid");
  Expect(BitrateCapPreset::ValidBps(50'000'000), "50M valid");
  Expect(BitrateCapPreset::ValidBps(100'000'000), "100M valid");
  Expect(BitrateCapPreset::ValidBps(250'000'000), "250M valid");
  Expect(BitrateCapPreset::ValidBps(500'000'000), "500M valid");
  Expect(!BitrateCapPreset::ValidBps(1), "1 bps invalid");
  Expect(!BitrateCapPreset::ValidBps(501'000'000), "501M invalid");
  Expect(!BitrateCapPreset::ValidBps(-1), "negative invalid");

  // Custom Mbps clamping, peer-compat wire clamping, and hourly traffic estimate.
  Expect(BitrateCapPreset::ClampCustomMbps(0) == 1, "custom mbps clamps low to 1");
  Expect(BitrateCapPreset::ClampCustomMbps(50) == 50, "custom mbps keeps in-range value");
  Expect(BitrateCapPreset::ClampCustomMbps(999) == 500, "custom mbps clamps high to 500");
  Expect(BitrateCapPreset::ClampWireBps(-100) == 0, "negative clamps to no cap");
  Expect(BitrateCapPreset::ClampWireBps(0) == 0, "zero stays zero");
  Expect(BitrateCapPreset::ClampWireBps(14'000'000) == 14'000'000, "in-range unchanged");
  Expect(BitrateCapPreset::ClampWireBps(600'000'000) == BitrateCapPreset::kWireMaxBps,
         "over-max clamps to 500M wire maximum");
  Expect(BitrateCapPreset::WireCapBpsForPeer(250'000'000, true) == 250'000'000,
         "high-bitrate peer receives full 250M custom cap");
  Expect(BitrateCapPreset::WireCapBpsForPeer(250'000'000, false) == 100'000'000,
         "legacy v1.7.7 peer clamps >100M custom cap to 100M");
  Expect(BitrateCapPreset::WireCapBpsForPeer(0, false) == 0,
         "auto 0 bps stays 0 for legacy peers");
  Expect(BitrateCapPreset::EstimatedGbPerHour(100) > 44.99 &&
             BitrateCapPreset::EstimatedGbPerHour(100) < 45.01,
         "100 Mbps corresponds to 45.0 GB/hour");

  // Default bitrate tier names must never collide with resolution preset labels.
  const auto defaults = BitrateCapPreset::DefaultTiers();
  for (const auto& tier : defaults) {
    Expect(tier.name != "自动（原画）" && tier.name != "原画" &&
               tier.name != "超清" && tier.name != "高清" &&
               tier.name != "标清" && tier.name != "流畅",
           "default bitrate tier names must not collide with resolution labels");
  }
  Expect(BitrateCapPreset::FormatTierLabel(defaults[0]) == "自动",
         "default auto bitrate label must be 自动");
  Expect(BitrateCapPreset::FormatTierLabel(defaults[1]) == "高 30M",
         "30M bitrate tier label must be 高 30M");
}

// Feed one edge into the matcher and return the fired hotkey.
StreamHotkey Feed(StreamHotkeyMatcher& matcher, int vk, bool down) {
  return matcher.Update(vk, down);
}

void PressCtrlAlt(StreamHotkeyMatcher& matcher) {
  Feed(matcher, StreamHotkeyMatcher::kVkControlLeft, true);
  Feed(matcher, StreamHotkeyMatcher::kVkAltLeft, true);
}

void ReleaseCtrlAlt(StreamHotkeyMatcher& matcher) {
  Feed(matcher, StreamHotkeyMatcher::kVkControlLeft, false);
  Feed(matcher, StreamHotkeyMatcher::kVkAltLeft, false);
}

void TestHotkeyRecognition() {
  {
    StreamHotkeyMatcher matcher;
    PressCtrlAlt(matcher);
    Expect(Feed(matcher, StreamHotkeyMatcher::kVkRight, true) == StreamHotkey::kNextDisplay,
           "Ctrl+Alt+Right must fire NextDisplay");
  }
  {
    StreamHotkeyMatcher matcher;
    PressCtrlAlt(matcher);
    Expect(Feed(matcher, StreamHotkeyMatcher::kVkLeft, true) == StreamHotkey::kPrevDisplay,
           "Ctrl+Alt+Left must fire PrevDisplay");
  }
  {
    StreamHotkeyMatcher matcher;
    PressCtrlAlt(matcher);
    Expect(Feed(matcher, StreamHotkeyMatcher::kVkF, true) == StreamHotkey::kToggleFullscreen,
           "Ctrl+Alt+F must fire ToggleFullscreen");
  }
  // Right-side modifiers count exactly like left-side ones.
  {
    StreamHotkeyMatcher matcher;
    Feed(matcher, StreamHotkeyMatcher::kVkControlRight, true);
    Feed(matcher, StreamHotkeyMatcher::kVkAltRight, true);
    Expect(Feed(matcher, StreamHotkeyMatcher::kVkF, true) == StreamHotkey::kToggleFullscreen,
           "right-side Ctrl+Alt must complete the chord");
  }
}

void TestWrongModifierRejection() {
  // No modifiers at all.
  {
    StreamHotkeyMatcher matcher;
    Expect(Feed(matcher, StreamHotkeyMatcher::kVkF, true) == StreamHotkey::kNone,
           "bare F must not fire");
    Expect(Feed(matcher, StreamHotkeyMatcher::kVkRight, true) == StreamHotkey::kNone,
           "bare Right must not fire");
  }
  // Ctrl alone.
  {
    StreamHotkeyMatcher matcher;
    Feed(matcher, StreamHotkeyMatcher::kVkControlLeft, true);
    Expect(Feed(matcher, StreamHotkeyMatcher::kVkF, true) == StreamHotkey::kNone,
           "Ctrl+F without Alt must not fire");
  }
  // Alt alone.
  {
    StreamHotkeyMatcher matcher;
    Feed(matcher, StreamHotkeyMatcher::kVkAltLeft, true);
    Expect(Feed(matcher, StreamHotkeyMatcher::kVkRight, true) == StreamHotkey::kNone,
           "Alt+Right without Ctrl must not fire");
  }
  // Key-ups never fire, even with the chord modifiers held.
  {
    StreamHotkeyMatcher matcher;
    PressCtrlAlt(matcher);
    Expect(Feed(matcher, StreamHotkeyMatcher::kVkF, false) == StreamHotkey::kNone,
           "F key-up must never fire");
  }
}

void TestRepeatSuppression() {
  StreamHotkeyMatcher matcher;
  PressCtrlAlt(matcher);
  Expect(Feed(matcher, StreamHotkeyMatcher::kVkF, true) == StreamHotkey::kToggleFullscreen,
         "first F press fires");
  // Auto-repeat: repeated key-downs while F stays held must not retrigger.
  Expect(Feed(matcher, StreamHotkeyMatcher::kVkF, true) == StreamHotkey::kNone,
         "auto-repeat F must not retrigger fullscreen");
  Expect(Feed(matcher, StreamHotkeyMatcher::kVkF, true) == StreamHotkey::kNone,
         "further auto-repeats must not retrigger either");
  // After the key-up the chord can fire again — a fresh physical press.
  Feed(matcher, StreamHotkeyMatcher::kVkF, false);
  Expect(Feed(matcher, StreamHotkeyMatcher::kVkF, true) == StreamHotkey::kToggleFullscreen,
         "a fresh press after release must fire again");
}

void TestSwallowTracking() {
  StreamHotkeyMatcher matcher;
  PressCtrlAlt(matcher);
  Feed(matcher, StreamHotkeyMatcher::kVkRight, true);
  // The completing key is swallowed while held: repeats and the key-up.
  Expect(matcher.SwallowsKey(StreamHotkeyMatcher::kVkRight),
         "completing key must be swallowed while held");
  Expect(!matcher.SwallowsKey(StreamHotkeyMatcher::kVkLeft),
         "other keys are not swallowed");
  Expect(!matcher.SwallowsKey(StreamHotkeyMatcher::kVkF),
         "uninvolved chord keys are not swallowed");
  // Modifier keys are never swallowed: the peer expects them as input.
  Expect(!matcher.SwallowsKey(StreamHotkeyMatcher::kVkControlLeft),
         "Ctrl must never be swallowed");
  Expect(!matcher.SwallowsKey(StreamHotkeyMatcher::kVkAltLeft),
         "Alt must never be swallowed");
  // The key-up ends the swallow state (and is itself consumed by the caller
  // querying SwallowsKey before Update — mirrored here).
  Expect(matcher.SwallowsKey(StreamHotkeyMatcher::kVkRight),
         "the ending key-up is itself still swallowed");
  Feed(matcher, StreamHotkeyMatcher::kVkRight, false);
  Expect(!matcher.SwallowsKey(StreamHotkeyMatcher::kVkRight),
         "swallow state ends after the key-up");
  Expect(!matcher.Swallowed(), "nothing swallowed after full release");
}

void TestPrimingCancellation() {
  // An unrelated key inside the chord cancels priming for stale repeats,
  // but a genuinely fresh chord press afterwards still fires (this models
  // the platform typematic behavior where pressing another key stops the
  // original key's auto-repeat).
  {
    StreamHotkeyMatcher matcher;
    PressCtrlAlt(matcher);
    Expect(Feed(matcher, 'X', true) == StreamHotkey::kNone,
           "unrelated key inside the chord does not fire");
    Expect(Feed(matcher, StreamHotkeyMatcher::kVkF, true) == StreamHotkey::kToggleFullscreen,
           "chord key after an unrelated key still fires as a fresh press");
  }
  // Releasing a modifier mid-sequence disarms: the completing key no longer
  // forms the chord.
  {
    StreamHotkeyMatcher matcher;
    PressCtrlAlt(matcher);
    Feed(matcher, StreamHotkeyMatcher::kVkAltLeft, false);
    Expect(Feed(matcher, StreamHotkeyMatcher::kVkF, true) == StreamHotkey::kNone,
           "chord key after Alt release must not fire");
  }
  // Reset clears all state: a chord completed across a reset cannot fire
  // from stale modifier memory.
  {
    StreamHotkeyMatcher matcher;
    PressCtrlAlt(matcher);
    matcher.Reset();
    Expect(Feed(matcher, StreamHotkeyMatcher::kVkF, true) == StreamHotkey::kNone,
           "reset forgets held modifiers");
    Expect(!matcher.Swallowed(), "reset clears the swallow state");
  }
}

void TestPointerReleaseChord() {
  constexpr int g = StreamHotkeyMatcher::kVkG;
  StreamHotkeyMatcher matcher;
  PressCtrlAlt(matcher);
  Expect(matcher.Update(g, true, false) == StreamHotkey::kNone && !matcher.SwallowsKey(g),
         "unsupported streams forward Ctrl+Alt+G");
  Expect(matcher.Update(g, true, true) == StreamHotkey::kNone,
         "enabling release while G is held must not make a repeat a shortcut");
  matcher.Update(g, false, true);
  Expect(matcher.Update(g, true, true) == StreamHotkey::kReleasePointer,
         "a fresh Ctrl+Alt+G releases a supported pointer");
  Expect(matcher.SwallowsKey(g), "repeats stay local after pointer release");
  matcher.Update(g, true, false);
  Expect(matcher.Update(StreamHotkeyMatcher::kVkF, true) == StreamHotkey::kToggleFullscreen &&
             matcher.SwallowsKey(g),
         "a second shortcut cannot send the first shortcut's held key to the host");
  matcher.Update(g, false, false);
  Expect(!matcher.SwallowsKey(g), "a release key-up ends local G ownership");

  for (int attempt = 0; attempt < 3; ++attempt) {
    matcher.Reset();
    Expect(matcher.Update(g, true, true) == StreamHotkey::kNone,
           "focus changes discard stale Ctrl and Alt state");
    matcher.Update(g, false, true);
    PressCtrlAlt(matcher);
    Expect(matcher.Update(g, true, true) == StreamHotkey::kReleasePointer,
           "a new chord works after each focus change");
  }
}

void TestDisplayCycling() {
  // Single display: cycling is a no-op in both directions.
  Expect(StreamHotkeyMatcher::CycleDisplay(0, 1, true) == 0,
         "single display forward stays at 0");
  Expect(StreamHotkeyMatcher::CycleDisplay(0, 1, false) == 0,
         "single display backward stays at 0");
  Expect(StreamHotkeyMatcher::CycleDisplay(0, 0, true) == 0,
         "zero displays stay at 0");

  // Two displays: forward toggles, backward toggles inversely.
  Expect(StreamHotkeyMatcher::CycleDisplay(0, 2, true) == 1, "2 displays: 0 -> 1 forward");
  Expect(StreamHotkeyMatcher::CycleDisplay(1, 2, true) == 0, "2 displays: 1 wraps to 0 forward");
  Expect(StreamHotkeyMatcher::CycleDisplay(0, 2, false) == 1, "2 displays: 0 wraps to 1 backward");
  Expect(StreamHotkeyMatcher::CycleDisplay(1, 2, false) == 0, "2 displays: 1 -> 0 backward");

  // Five displays: walk the full ring in both directions.
  for (int current = 0; current < 5; ++current) {
    Expect(StreamHotkeyMatcher::CycleDisplay(current, 5, true) == (current + 1) % 5,
           "5 displays forward cycling must advance modulo 5");
    Expect(StreamHotkeyMatcher::CycleDisplay(current, 5, false) == (current + 4) % 5,
           "5 displays backward cycling must retreat modulo 5");
  }
  // Wrap endpoints explicitly.
  Expect(StreamHotkeyMatcher::CycleDisplay(4, 5, true) == 0, "last forward wraps to first");
  Expect(StreamHotkeyMatcher::CycleDisplay(0, 5, false) == 4, "first backward wraps to last");

  // Out-of-range current indices are returned unchanged, never wrapped into
  // a misleading valid display.
  Expect(StreamHotkeyMatcher::CycleDisplay(7, 5, true) == 7,
         "out-of-range index stays unchanged");
  Expect(StreamHotkeyMatcher::CycleDisplay(-1, 5, false) == -1,
         "negative index stays unchanged");
}

void TestInputAdmission() {
  // A session accepts wire input only with a live peer and no read-only lock.
  Expect(SessionAcceptsRemoteInput(true, false, false, true),
         "live, controllable session admits remote input");
  Expect(!SessionAcceptsRemoteInput(false, false, false, true),
         "missing peer denies remote input");
  Expect(!SessionAcceptsRemoteInput(true, true, false, true),
         "closing session denies remote input");
  Expect(!SessionAcceptsRemoteInput(true, false, true, true),
         "watch-only session denies remote input");
  Expect(!SessionAcceptsRemoteInput(true, false, false, false),
         "disconnected session denies remote input");

  // Non-release events additionally require the source to own control.
  // Followers are intentionally excluded from this stricter check so group
  // control keeps working when a follower's own control_mouse_ is false.
  Expect(SessionAcceptsControlInput(true, false, false, true, true),
         "controlling source admits non-release input");
  Expect(!SessionAcceptsControlInput(true, false, false, true, false),
         "source without control denies non-release input");
  Expect(!SessionAcceptsControlInput(true, false, true, true, true),
         "watch-only source denies non-release input even if control_mouse_ is stale");
  Expect(!SessionAcceptsControlInput(false, false, false, true, true),
         "peer loss denies non-release input");
  Expect(!SessionAcceptsControlInput(true, true, false, true, true),
         "closing source denies non-release input");
  Expect(!SessionAcceptsControlInput(true, false, false, false, true),
         "disconnected source denies non-release input");
}

void TestFullChordSequence() {
  // A realistic sequence: modifiers down, chord fires, key-up swallowed via
  // the contract, modifiers released cleanly; a second chord then fires
  // independently.
  StreamHotkeyMatcher matcher;
  struct {
    int vk;
    bool down;
  } sequence[] = {
      {StreamHotkeyMatcher::kVkControlLeft, true},
      {StreamHotkeyMatcher::kVkAltLeft, true},
  };
  for (const auto& edge : sequence) Feed(matcher, edge.vk, edge.down);
  Expect(Feed(matcher, StreamHotkeyMatcher::kVkLeft, true) == StreamHotkey::kPrevDisplay,
         "first chord fires");
  // Simulate the consumer swallowing the held key and its release.
  Expect(matcher.SwallowsKey(StreamHotkeyMatcher::kVkLeft), "left swallowed while held");
  Feed(matcher, StreamHotkeyMatcher::kVkLeft, false);
  ReleaseCtrlAlt(matcher);
  Expect(!matcher.Swallowed(), "fully released after the sequence");
  // A completely new chord cycle works.
  PressCtrlAlt(matcher);
  Expect(Feed(matcher, StreamHotkeyMatcher::kVkRight, true) == StreamHotkey::kNextDisplay,
         "a fresh chord cycle fires independently");
}

void TestVideoQualityPresetLadders() {
  using crossdesk::ActiveDisplayResolution;
  using crossdesk::BuildAvailableVideoQualityPresets;
  using crossdesk::DisplayResolution;
  using crossdesk::DisplayResolutionInfo;
  using crossdesk::NormalizeVideoQualityPresetForSource;
  using crossdesk::VideoQualityPreset;

  // 1080P active display even when higher scaled modes exist in display.modes:
  // must anchor to current (1080P), omit 2K and duplicate 1080P.
  DisplayResolutionInfo host_1080p{};
  host_1080p.current = {1920, 1080};
  host_1080p.modes = {{3840, 2160}, {2560, 1440}, {1920, 1080}, {1280, 720}};
  const auto active_1080p = ActiveDisplayResolution(host_1080p, 3840, 2160);
  Expect(active_1080p.width == 1920 && active_1080p.height == 1080,
         "ActiveDisplayResolution must prefer display.current over higher modes");
  const auto ladder_1080p = BuildAvailableVideoQualityPresets(host_1080p);
  Expect(ladder_1080p.size() == 3, "1080P host must offer exactly 3 presets");
  if (ladder_1080p.size() == 3) {
    Expect(ladder_1080p[0].preset == VideoQualityPreset::kOriginal &&
               ladder_1080p[0].label == "原画 (1080P)",
           "1080P preset 0 must be 原画 (1080P)");
    Expect(ladder_1080p[1].preset == VideoQualityPreset::kSd &&
               ladder_1080p[1].label == "标清 (720P)",
           "1080P preset 1 must be 标清 (720P)");
    Expect(ladder_1080p[2].preset == VideoQualityPreset::kSmooth &&
               ladder_1080p[2].label == "流畅 (480P)",
           "1080P preset 2 must be 流畅 (480P)");
  }

  // 4K host: full 5-tier strictly descending ladder.
  DisplayResolutionInfo host_4k{};
  host_4k.current = {3840, 2160};
  const auto ladder_4k = BuildAvailableVideoQualityPresets(host_4k);
  Expect(ladder_4k.size() == 5, "4K host must offer all 5 presets");
  if (ladder_4k.size() == 5) {
    Expect(ladder_4k[0].label == "原画 (4K)" &&
               ladder_4k[1].label == "超清 (2K)" &&
               ladder_4k[2].label == "高清 (1080P)" &&
               ladder_4k[3].label == "标清 (720P)" &&
               ladder_4k[4].label == "流畅 (480P)",
           "4K ladder must descend monotonically from 4K to 480P");
  }

  // 2K host: omits duplicate 2K, offers 4 strictly descending tiers.
  DisplayResolutionInfo host_2k{};
  host_2k.current = {2560, 1440};
  const auto ladder_2k = BuildAvailableVideoQualityPresets(host_2k);
  Expect(ladder_2k.size() == 4 && ladder_2k[0].label == "原画 (2K)" &&
             ladder_2k[1].preset == VideoQualityPreset::kHd &&
             ladder_2k[2].preset == VideoQualityPreset::kSd &&
             ladder_2k[3].preset == VideoQualityPreset::kSmooth,
         "2K host must offer 原画 (2K), 1080P, 720P, 480P without duplicating 2K");

  // 720P host: offers 原画 (720P) and 流畅 (480P) only.
  DisplayResolutionInfo host_720p{};
  host_720p.current = {1280, 720};
  const auto ladder_720p = BuildAvailableVideoQualityPresets(host_720p);
  Expect(ladder_720p.size() == 2 && ladder_720p[0].label == "原画 (720P)" &&
             ladder_720p[1].preset == VideoQualityPreset::kSmooth,
         "720P host must offer 原画 (720P) and 流畅 (480P) only");

  // 480P host: offers 原画 (480P) only.
  DisplayResolutionInfo host_480p{};
  host_480p.current = {854, 480};
  const auto ladder_480p = BuildAvailableVideoQualityPresets(host_480p);
  Expect(ladder_480p.size() == 1 && ladder_480p[0].label == "原画 (480P)",
         "480P host must offer 原画 (480P) only");

  // Fallback to live received video dimensions when display.current is absent.
  DisplayResolutionInfo empty_display{};
  const auto ladder_fallback = BuildAvailableVideoQualityPresets(empty_display, 1920, 1080);
  Expect(ladder_fallback.size() == 3 && ladder_fallback[0].label == "原画 (1080P)",
         "missing display.current must fall back to received video dimensions");

  // Unknown resolution before connection: keep full 5-tier list with bare 原画.
  const auto ladder_unknown = BuildAvailableVideoQualityPresets(empty_display, 0, 0);
  Expect(ladder_unknown.size() == 5 && ladder_unknown[0].label == "原画",
         "unknown resolution must fall back to bare 原画 + 4 downscale tiers");

  // Saved preset normalization on smaller hosts.
  Expect(NormalizeVideoQualityPresetForSource(VideoQualityPreset::kUltraHd, 1920, 1080) ==
             VideoQualityPreset::kOriginal,
         "2K preset must normalize to Original on a 1080P host");
  Expect(NormalizeVideoQualityPresetForSource(VideoQualityPreset::kHd, 1920, 1080) ==
             VideoQualityPreset::kOriginal,
         "1080P preset must normalize to Original on a 1080P host");
  Expect(NormalizeVideoQualityPresetForSource(VideoQualityPreset::kSd, 1920, 1080) ==
             VideoQualityPreset::kSd,
         "720P preset must remain 720P on a 1080P host");
}

}  // namespace

int main() {
  TestBitrateCapPresets();
  TestVideoQualityPresetLadders();
  TestHotkeyRecognition();
  TestWrongModifierRejection();
  TestRepeatSuppression();
  TestSwallowTracking();
  TestPrimingCancellation();
  TestPointerReleaseChord();
  TestDisplayCycling();
  TestInputAdmission();
  TestFullChordSequence();

  if (failures == 0) {
    std::cout << "stream_control_ergonomics_test: all tests passed\n";
    return 0;
  }
  std::cerr << "stream_control_ergonomics_test: " << failures << " failure(s)\n";
  return 1;
}

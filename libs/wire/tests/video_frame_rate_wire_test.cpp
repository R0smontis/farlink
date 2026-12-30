/*
 * Copyright (c) 2026 Farlink contributors
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include <iostream>
#include <string>

#include <nlohmann/json.hpp>
#include <preview_subscription.h>
#include <remote_action.h>
#include <video_frame_rate.h>
#include <video_quality_limits.h>

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << message << '\n';
  return false;
}

// Build a minimal valid interactive deskhub_preview subscription JSON with the
// given frame_rate, mirroring PreviewSubscription::Interactive plus a request id.
nlohmann::json SubscriptionJson(int frame_rate) {
  return {{"type", "deskhub_preview"},
          {"version", 1},
          {"request_id", 1},
          {"fps", 60},
          {"quality", 2},
          {"frame_rate", frame_rate},
          {"preference", 1},
          {"audio", false}};
}

crossdesk::RemoteAction VideoSettingsJson(int frame_rate) {
  crossdesk::RemoteAction action{};
  action.type = crossdesk::ControlType::video_settings;
  action.vs = {2, frame_rate, 1, 0, false};
  return action;
}

}  // namespace

int main() {
  bool ok = true;
  {
    using crossdesk::BuildViewerSubscription;
    crossdesk::ViewerVideoLimits v{4, 75, 21'000'000, 1920, 1080, 1600, 3200, true, true, true};
    const auto fields = nlohmann::json::parse(BuildViewerSubscription(v, 77));
    const auto demand = crossdesk::PreviewSubscription::Parse(fields);
    ok &= Expect(demand && demand->width == 1080 && demand->height == 1920 &&
                     demand->EffectiveFrameRate() == 75 && demand->frame_rate == 90 &&
                     demand->quality == 2 && demand->max_bitrate_bps == 21'000'000 &&
                     demand->request_id == 77 && demand->audio && fields.at("watch_only") == true,
                 "custom portrait demand is independent of the previous SD tier");
    v.custom_width = 1921;
    ok &= Expect(BuildViewerSubscription(v, 78).empty(), "reject odd custom width");
    v = {2, 144, 0, 0, 0, 1280, 720, false, false, false};
    const auto step = crossdesk::PreviewSubscription::Parse(
        nlohmann::json::parse(BuildViewerSubscription(v, 79)));
    ok &= Expect(step && step->width == 2560 && step->height == 1440 &&
                     step->EffectiveFrameRate() == 60 && step->max_bitrate_bps == 14'000'000,
                 "restore 1440p after a 720p mirror without lifting the bound");
    ok &= Expect(BuildViewerSubscription(v, 0).empty(), "request ID must be nonzero");
  }


  // Tier table and membership.
  ok &= Expect(crossdesk::kVideoFrameRateTierCount == 5,
               "frame-rate tier count changed");
  ok &= Expect(crossdesk::kMaxVideoFrameRate == 144,
               "max frame-rate tier changed");
  for (int tier : {30, 60, 90, 120, 144})
    ok &= Expect(crossdesk::IsValidVideoFrameRate(tier),
                 "supported frame-rate tier rejected");
  for (int invalid : {0, -1, 15, 45, 61, 100, 145, 240})
    ok &= Expect(!crossdesk::IsValidVideoFrameRate(invalid),
                 "invalid frame-rate tier accepted");

  // PreviewSubscription::Parse accepts every tier and rejects non-tiers.
  for (int tier : {30, 60, 90, 120, 144}) {
    const auto parsed =
        crossdesk::PreviewSubscription::Parse(SubscriptionJson(tier));
    ok &= Expect(parsed.has_value() && parsed->frame_rate == tier,
                 "preview subscription tier not parsed");
  }
  for (int invalid : {0, -1, 61, 145}) {
    auto json = SubscriptionJson(invalid);
    if (invalid < 0) json["frame_rate"] = invalid;
    ok &= Expect(!crossdesk::PreviewSubscription::Parse(json).has_value(),
                 "preview subscription invalid tier accepted");
  }

  // ValidVideoSettings accepts every tier and rejects non-tiers.
  for (int tier : {30, 60, 90, 120, 144}) {
    crossdesk::VideoSettings settings{2, tier, 1, 0, false};
    ok &= Expect(crossdesk::ValidVideoSettings(settings),
                 "video settings tier rejected");
  }
  for (int invalid : {0, -1, 61, 145}) {
    crossdesk::VideoSettings settings{2, invalid, 1, 0, false};
    ok &= Expect(!crossdesk::ValidVideoSettings(settings),
                 "video settings invalid tier accepted");
  }

  // video_settings wire round trip preserves high tiers.
  for (int tier : {30, 60, 90, 120, 144}) {
    auto action = VideoSettingsJson(tier);
    const auto message = action.to_json();
    ok &= Expect(!message.empty(), "video settings failed to serialize");
    crossdesk::RemoteAction parsed{};
    ok &= Expect(parsed.from_json(message) &&
                     parsed.vs.frame_rate == tier,
                 "video settings high tier round trip changed");
  }
  // A non-tier frame rate never serializes.
  {
    auto action = VideoSettingsJson(61);
    ok &= Expect(action.to_json().empty(),
                 "video settings invalid tier serialized");
  }

  // Send-side negotiation: without the peer capability every tier above 60
  // clamps to the legacy 30/60 format; with it the tier passes through.
  for (int tier : {90, 120, 144}) {
    ok &= Expect(crossdesk::NegotiatedVideoFrameRate(tier, false) == 60,
                 "high tier not clamped without capability");
    ok &= Expect(crossdesk::NegotiatedVideoFrameRate(tier, true) == tier,
                 "high tier not passed through with capability");
  }
  ok &= Expect(crossdesk::NegotiatedVideoFrameRate(30, false) == 30 &&
                   crossdesk::NegotiatedVideoFrameRate(60, false) == 60,
               "legacy tiers changed without capability");
  ok &= Expect(crossdesk::NegotiatedVideoFrameRate(30, true) == 30 &&
                   crossdesk::NegotiatedVideoFrameRate(60, true) == 60,
               "legacy tiers changed with capability");
  // Unknown values fall back to the legacy binary mapping either way.
  ok &= Expect(crossdesk::NegotiatedVideoFrameRate(45, true) == 60 &&
                   crossdesk::NegotiatedVideoFrameRate(45, false) == 60,
               "unknown frame rate did not fall back to legacy mapping");
  ok &= Expect(crossdesk::NegotiatedVideoFrameRate(20, true) == 30,
               "low frame rate did not clamp to 30");

  // Index mapping used by the settings UI.
  ok &= Expect(crossdesk::VideoFrameRateIndex(30) == 0 &&
                   crossdesk::VideoFrameRateIndex(60) == 1 &&
                   crossdesk::VideoFrameRateIndex(90) == 2 &&
                   crossdesk::VideoFrameRateIndex(120) == 3 &&
                   crossdesk::VideoFrameRateIndex(144) == 4,
               "frame-rate index mapping changed");
  ok &= Expect(crossdesk::VideoFrameRateIndex(45) == 1,
               "unknown frame rate did not fall back to the 60 index");
  ok &= Expect(crossdesk::VideoFrameRateForIndex(0) == 30 &&
                   crossdesk::VideoFrameRateForIndex(1) == 60 &&
                   crossdesk::VideoFrameRateForIndex(2) == 90 &&
                   crossdesk::VideoFrameRateForIndex(3) == 120 &&
                   crossdesk::VideoFrameRateForIndex(4) == 144,
               "frame-rate for index mapping changed");
  ok &= Expect(crossdesk::VideoFrameRateForIndex(-1) == 60 &&
                   crossdesk::VideoFrameRateForIndex(5) == 60,
               "out-of-range index did not fall back to 60");

  // HostInfo capability round trip: supports_high_fps survives serialization
  // and defaults to false for a legacy payload that omits the key.
  {
    crossdesk::RemoteAction host = crossdesk::MakeHostInformation(
        "host", {}, false, "1.0.0", crossdesk::HostPlatform::MacOS);
    host.i.supports_high_fps = true;
    const auto message = host.to_json();
    ok &= Expect(message.find("supports_high_fps") != std::string::npos,
                 "supports_high_fps not serialized");
    crossdesk::RemoteAction parsed{};
    ok &= Expect(parsed.from_json(message) && parsed.i.supports_high_fps,
                 "supports_high_fps round trip lost");
    crossdesk::FreeRemoteAction(parsed);
    crossdesk::FreeRemoteAction(host);
  }
  {
    // A legacy payload without the key must parse with the capability false.
    const std::string legacy =
        "{\"type\":3,\"host_info\":{\"host_name\":\"h\",\"display_num\":0,"
        "\"displays\":[]}}";
    crossdesk::RemoteAction parsed{};
    ok &= Expect(parsed.from_json(legacy) && !parsed.i.supports_high_fps,
                 "omitted supports_high_fps did not default to false");
    crossdesk::FreeRemoteAction(parsed);
  }

  // Degradation preference is a pure function of the frame rate: above 60 fps
  // the stream maintains frame rate (gives up resolution first), at or below
  // 60 fps it maintains resolution (gives up frames first). The boundary is
  // exact and the wire values are 0 = maintain frame rate, 1 = maintain
  // resolution.
  for (int high : {90, 120, 144})
    ok &= Expect(crossdesk::DegradationPreferenceForFrameRate(high) == 0,
                 "high frame rate did not select maintain frame rate");
  for (int low : {30, 60})
    ok &= Expect(crossdesk::DegradationPreferenceForFrameRate(low) == 1,
                 "low frame rate did not select maintain resolution");
  // 60 is the boundary and stays maintain-resolution; anything above flips.
  ok &= Expect(crossdesk::DegradationPreferenceForFrameRate(60) == 1 &&
                   crossdesk::DegradationPreferenceForFrameRate(61) == 0,
               "60 fps degradation boundary moved");

  // --- Display-refresh-aware tier selection (peer x refresh x requested) ---
  // Fractional panel rates round to their nominal tier: NTSC-style 59.94 is a
  // 60 Hz panel, 119.88 is a 120 Hz panel, so the panel is credited with the
  // tier it is sold as rather than the one below its exact rate.
  ok &= Expect(crossdesk::MaxVideoFrameRateForRefresh(59.94) == 60 &&
                   crossdesk::MaxVideoFrameRateForRefresh(60.0) == 60,
               "60 Hz-class panel must cap at 60");
  ok &= Expect(crossdesk::MaxVideoFrameRateForRefresh(119.88) == 120 &&
                   crossdesk::MaxVideoFrameRateForRefresh(120.0) == 120,
               "120 Hz-class panel must cap at 120");
  ok &= Expect(crossdesk::MaxVideoFrameRateForRefresh(143.86) == 144 &&
                   crossdesk::MaxVideoFrameRateForRefresh(144.0) == 144,
               "144 Hz-class panel must cap at 144");
  ok &= Expect(crossdesk::MaxVideoFrameRateForRefresh(75.0) == 60 &&
                   crossdesk::MaxVideoFrameRateForRefresh(100.0) == 90,
               "odd panel rates must cap at the highest tier not above them");
  ok &= Expect(crossdesk::MaxVideoFrameRateForRefresh(165.0) == 144,
               "panel faster than any tier must cap at the top tier");
  ok &= Expect(crossdesk::MaxVideoFrameRateForRefresh(0.0) == 144 &&
                   crossdesk::MaxVideoFrameRateForRefresh(-1.0) == 144,
               "unknown refresh must impose no restriction");
  ok &= Expect(crossdesk::MaxVideoFrameRateForRefresh(24.0) == 30,
               "panel slower than every tier still offers the base tier");

  // 30/60 are always offered regardless of capability or panel; high tiers
  // need both the peer capability and a panel that can present them.
  for (int legacy : {30, 60}) {
    ok &= Expect(crossdesk::VideoFrameRateTierOffered(legacy, false, 60.0),
                 "legacy tier must always be offered");
  }
  ok &= Expect(!crossdesk::VideoFrameRateTierOffered(120, false, 144.0),
               "high tier offered without peer capability");
  ok &= Expect(!crossdesk::VideoFrameRateTierOffered(120, true, 60.0),
               "high tier offered on a panel too slow for it");
  ok &= Expect(crossdesk::VideoFrameRateTierOffered(120, true, 120.0),
               "120 tier must be offered on a 120 Hz panel with a capable peer");
  ok &= Expect(crossdesk::VideoFrameRateTierOffered(120, true, 119.88),
               "120 tier must be offered on a fractional 120 Hz panel");
  ok &= Expect(crossdesk::VideoFrameRateTierOffered(144, true, 0.0),
               "unknown refresh must not restrict offered tiers");
  ok &= Expect(!crossdesk::VideoFrameRateTierOffered(61, true, 144.0),
               "invalid tier must never be offered");

  // Effective tier: requested when offered, else the highest offered tier.
  ok &= Expect(crossdesk::EffectiveVideoFrameRate(144, true, 144.0) == 144,
               "capable 144 request on a 144 panel must be honoured");
  ok &= Expect(crossdesk::EffectiveVideoFrameRate(144, true, 60.0) == 60,
               "144 request on a 60 Hz panel must drop to 60");
  ok &= Expect(crossdesk::EffectiveVideoFrameRate(144, true, 120.0) == 120,
               "144 request on a 120 Hz panel must drop to 120, not 60");
  ok &= Expect(crossdesk::EffectiveVideoFrameRate(144, false, 144.0) == 60,
               "high request without peer capability must drop to 60");
  ok &= Expect(crossdesk::EffectiveVideoFrameRate(90, true, 119.88) == 90,
               "90 request on a 120 panel must be honoured");
  ok &= Expect(crossdesk::EffectiveVideoFrameRate(60, true, 60.0) == 60,
               "60 must always be selectable");
  ok &= Expect(crossdesk::EffectiveVideoFrameRate(30, false, 60.0) == 30,
               "30 must remain selectable on a stock peer");
  ok &= Expect(crossdesk::EffectiveVideoFrameRate(0, true, 144.0) == 60,
               "invalid request must fall back to 60");
  ok &= Expect(crossdesk::EffectiveVideoFrameRate(144, true, 0.0) == 144,
               "unknown refresh must honour a capable request");

  // --- Re-request decision: convergence in both directions, no loop, no fight ---
  // The decision is driven by the per-session REQUESTED tier (user intent),
  // never the clamped active tier, so the wire rate converges toward intent as
  // constraints change in both directions. Trace the spec sequence with the
  // requested tier seeded from a 144 preference and a capable peer.
  const auto Decide = crossdesk::VideoFrameRateRerequestDecision;
  // 60 Hz panel: 144 intent clamps down to 60 — a re-request to 60 is due.
  ok &= Expect(Decide(144, 144, false, true, true, 60.0) == std::optional<int>(60),
               "144 intent on a 60 Hz panel must re-request down to 60");
  // Once active is 60 the decision is quiescent — no further request, no loop.
  ok &= Expect(!Decide(144, 60, false, true, true, 60.0).has_value(),
               "active already at the 60 Hz effective tier must not re-request");
  // Drag to a 120 Hz panel: intent is still 144, so the rate rises toward it.
  ok &= Expect(Decide(144, 60, false, true, true, 120.0) == std::optional<int>(120),
               "moving to a 120 Hz panel must re-request up to 120");
  ok &= Expect(!Decide(144, 120, false, true, true, 120.0).has_value(),
               "active already at the 120 Hz effective tier must not re-request");
  // Back to 60 Hz: drops again.
  ok &= Expect(Decide(144, 120, false, true, true, 60.0) == std::optional<int>(60),
               "returning to a 60 Hz panel must re-request back down to 60");
  // The user then picks 30 on the 120 Hz panel: requested becomes 30, the wire
  // already runs 30, and 30 is always offered so the loop stays out of the way
  // across later display changes — it never overrides the user's choice.
  ok &= Expect(!Decide(30, 30, false, true, true, 120.0).has_value(),
               "an explicit 30 on a 120 Hz panel must not be re-tiered");
  ok &= Expect(!Decide(30, 30, false, true, true, 60.0).has_value(),
               "an explicit 30 must stay 30 across display changes");
  ok &= Expect(!Decide(30, 30, false, true, true, 144.0).has_value(),
               "an explicit 30 must not rise even on a faster panel");
  // Capability arriving late: requested 144 on a 120 Hz panel with a stock peer
  // runs at 60; when the peer's high-frame-rate capability arrives the rate
  // rises toward the intent.
  ok &= Expect(Decide(144, 144, false, true, false, 120.0) == std::optional<int>(60),
               "144 intent without peer capability must clamp to 60");
  ok &= Expect(Decide(144, 60, false, true, true, 120.0) == std::optional<int>(120),
               "capability arriving late must raise 60 toward the 120 the panel allows");
  // In-flight deferral and unsupported peers produce no request at all.
  ok &= Expect(!Decide(144, 60, true, true, true, 120.0).has_value(),
               "a request already in flight must defer the decision");
  ok &= Expect(!Decide(144, 60, false, false, true, 120.0).has_value(),
               "a peer that cannot accept settings must not be re-requested");

  // Feature 4: explicit adaptive_resolution toggle overrides legacy degradation preference.
  ok &= Expect(
      crossdesk::EffectiveDegradationPreference(60, std::optional<bool>(false)) == 1,
      "adaptive_resolution=false must lock MaintainResolution (1) at 60 fps");
  ok &= Expect(
      crossdesk::EffectiveDegradationPreference(144, std::optional<bool>(false)) == 1,
      "adaptive_resolution=false must lock MaintainResolution (1) even at 144 fps");
  ok &= Expect(
      crossdesk::EffectiveDegradationPreference(30, std::optional<bool>(true)) == 2,
      "adaptive_resolution=true at <=60 fps selects Balanced (2)");
  ok &= Expect(
      crossdesk::EffectiveDegradationPreference(120, std::optional<bool>(true)) == 0,
      "adaptive_resolution=true at >60 fps selects MaintainFrameRate (0)");
  ok &= Expect(
      crossdesk::EffectiveDegradationPreference(60, std::nullopt) ==
          crossdesk::DegradationPreferenceForFrameRate(60),
      "unset adaptive_resolution must preserve legacy peer default");

  // VideoSettings adaptive_resolution wire round-trip and backward compatibility.
  {
    auto action = VideoSettingsJson(60);
    action.vs.adaptive_resolution =
        static_cast<uint8_t>(crossdesk::VideoAdaptiveResolutionMode::kDisabled);
    const std::string wire = action.to_json();
    crossdesk::RemoteAction parsed{};
    ok &= Expect(parsed.from_json(wire) &&
                     parsed.vs.adaptive_resolution ==
                         static_cast<uint8_t>(
                             crossdesk::VideoAdaptiveResolutionMode::kDisabled),
                 "VideoSettings adaptive_resolution=false must round-trip on wire");
    action.vs.adaptive_resolution =
        static_cast<uint8_t>(crossdesk::VideoAdaptiveResolutionMode::kEnabled);
    crossdesk::RemoteAction parsed_on{};
    ok &= Expect(parsed_on.from_json(action.to_json()) &&
                     parsed_on.vs.adaptive_resolution ==
                         static_cast<uint8_t>(
                             crossdesk::VideoAdaptiveResolutionMode::kEnabled),
                 "VideoSettings adaptive_resolution=true must round-trip on wire");
    // Legacy peer JSON omitting adaptive_resolution stays unset (0).
    auto legacy = nlohmann::json::parse(wire);
    legacy["video_settings"].erase("adaptive_resolution");
    crossdesk::RemoteAction parsed_legacy{};
    ok &= Expect(parsed_legacy.from_json(legacy.dump()) &&
                     parsed_legacy.vs.adaptive_resolution ==
                         static_cast<uint8_t>(
                             crossdesk::VideoAdaptiveResolutionMode::kUnset),
                 "Legacy VideoSettings without adaptive_resolution must deserialize as unset");
  }

  {
    auto sub = SubscriptionJson(120);
    sub["version"] = 2;
    sub["width"] = 0;
    sub["height"] = 0;
    sub["hdr_main10"] = true;
    ok &= Expect(!crossdesk::PreviewSubscription::Parse(sub), "Main10 cannot imply HDR for an SDR request");
    sub["hdr"] = true;
    const auto hdr = crossdesk::PreviewSubscription::Parse(sub);
    sub.erase("hdr_main10");
    const auto desktop = crossdesk::PreviewSubscription::Parse(sub);
    ok &= Expect(hdr && desktop && !hdr->SameSettings(*desktop) && hdr->ToJson().at("hdr_main10") == true,
                 "Android Main10 and desktop RExt must be distinct subscriptions");
    sub["hdr_main10"] = 1;
    ok &= Expect(!crossdesk::PreviewSubscription::Parse(sub), "reject non-boolean Main10 opt-in");
  }
  // PreviewSubscription adaptive_resolution wire round-trip.
  {
    auto sub = SubscriptionJson(60);
    sub["adaptive_resolution"] = false;
    const auto parsed_off = crossdesk::PreviewSubscription::Parse(sub);
    ok &= Expect(parsed_off && parsed_off->adaptive_resolution == std::optional<bool>(false),
                 "PreviewSubscription adaptive_resolution=false must round-trip");
    const auto reserialized = parsed_off->ToJson();
    ok &= Expect(reserialized.contains("adaptive_resolution") &&
                     !reserialized.at("adaptive_resolution").get<bool>(),
                 "PreviewSubscription ToJson must emit adaptive_resolution when set");
    sub["adaptive_resolution"] = true;
    const auto parsed_on = crossdesk::PreviewSubscription::Parse(sub);
    ok &= Expect(parsed_on && parsed_on->adaptive_resolution == std::optional<bool>(true),
                 "PreviewSubscription adaptive_resolution=true must round-trip");
  }

  // Custom high bitrate (1-500 Mbps) wire parsing & HostInfo capability negotiation.
  {
    auto sub = SubscriptionJson(60);
    sub["max_bitrate_bps"] = 250'000'000;
    const auto parsed_250 = crossdesk::PreviewSubscription::Parse(sub);
    ok &= Expect(parsed_250 && parsed_250->max_bitrate_bps == std::optional<int>(250'000'000),
                 "PreviewSubscription max_bitrate_bps=250M must parse");
    sub["max_bitrate_bps"] = 500'000'000;
    const auto parsed_500 = crossdesk::PreviewSubscription::Parse(sub);
    ok &= Expect(parsed_500 && parsed_500->max_bitrate_bps == std::optional<int>(500'000'000),
                 "PreviewSubscription max_bitrate_bps=500M must parse");
    sub["max_bitrate_bps"] = 500'000'001;
    ok &= Expect(!crossdesk::PreviewSubscription::Parse(sub).has_value(),
                 "PreviewSubscription max_bitrate_bps > 500M must be rejected");

    crossdesk::RemoteAction host_info{};
    host_info.type = crossdesk::ControlType::host_infomation;
    host_info.i.supports_deskhub_bandwidth = true;
    host_info.i.supports_high_bitrate = true;
    const std::string wire = host_info.to_json();
    crossdesk::RemoteAction parsed_info{};
    ok &= Expect(parsed_info.from_json(wire) && parsed_info.i.supports_high_bitrate,
                 "HostInfo supports_high_bitrate=true must round-trip");
    auto legacy_info = nlohmann::json::parse(wire);
    legacy_info["host_info"].erase("supports_high_bitrate");
    crossdesk::RemoteAction parsed_legacy{};
    ok &= Expect(parsed_legacy.from_json(legacy_info.dump()) &&
                     !parsed_legacy.i.supports_high_bitrate,
                 "Legacy HostInfo omitting supports_high_bitrate must default to false");
  }
  return ok ? 0 : 1;
}

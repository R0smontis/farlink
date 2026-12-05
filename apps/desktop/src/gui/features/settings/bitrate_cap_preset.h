/*
 * @Author: Farlink contributors
 * @Date: 2026-11-27
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * In-session bitrate cap presets (commercial control-center parity). Pure logic:
 * index <-> bits-per-second conversion, validation and clamping for both the
 * UI selector and the persisted per-device preference. No transport, no UI —
 * the wire encoding is MiniRtcUpdateVideoBitrateLimit / the subscription
 * max_bitrate_bps field, where 0 restores normal congestion control.
 */

#ifndef CROSSDESK_GUI_BITRATE_CAP_PRESET_H_
#define CROSSDESK_GUI_BITRATE_CAP_PRESET_H_

#include <algorithm>
#include <string>
#include <vector>

namespace crossdesk {

struct BitrateTier {
  std::string name;
  int mbps = 0;  // 0 = Auto (no cap); 1..500 = explicit Mbps ceiling
};

struct BitrateCapPreset {
  // Default bandwidth ceiling tiers (distinct from resolution preset names):
  // 自动 (no cap), 高 30M, 中 14M, 低 8M.
  static constexpr int kAutoIndex = 0;
  static constexpr int kNoCapBps = 0;
  static constexpr int kMinExplicitMbps = 1;
  static constexpr int kRecommendedMaxMbps = 100;
  static constexpr int kDefaultCustomMbps = 50;
  static constexpr int kMaxExplicitMbps = 500;
  static constexpr int kLegacyWireMaxBps = kRecommendedMaxMbps * 1'000'000;
  static constexpr int kWireMaxBps = kMaxExplicitMbps * 1'000'000;
  static constexpr int kMaxCustomTiers = 12;
  static std::vector<BitrateTier> DefaultTiers() {
    return {
        {"自动", 0},
        {"高", 30},
        {"中", 14},
        {"低", 8},
    };
  }

  static bool ValidMbps(int mbps) {
    return mbps == 0 || (mbps >= kMinExplicitMbps && mbps <= kMaxExplicitMbps);
  }

  static bool ValidBps(int bps) {
    if (bps == kNoCapBps) return true;
    if (bps < kMinExplicitMbps * 1'000'000 || bps > kWireMaxBps) return false;
    return (bps % 1'000'000) == 0;
  }

  static std::string FormatTierLabel(const BitrateTier& tier) {
    if (tier.mbps <= 0) return tier.name.empty() ? "自动" : tier.name;
    const std::string base = tier.name.empty() ? "自定义" : tier.name;
    return base + " " + std::to_string(tier.mbps) + "M";
  }

  static int IndexForBps(const std::vector<BitrateTier>& tiers, int bps) {
    if (bps <= 0) return kAutoIndex;
    const int mbps = bps / 1'000'000;
    for (int i = 0; i < static_cast<int>(tiers.size()); ++i) {
      if (tiers[i].mbps == mbps && tiers[i].mbps > 0) return i;
    }
    return kAutoIndex;
  }

  static int BpsForIndex(const std::vector<BitrateTier>& tiers, int index) {
    if (index < 0 || index >= static_cast<int>(tiers.size())) return kNoCapBps;
    const int mbps = tiers[index].mbps;
    if (mbps <= 0) return kNoCapBps;
    return std::clamp(mbps, kMinExplicitMbps, kMaxExplicitMbps) * 1'000'000;
  }

  // Backward-compatible helpers against the default tier list.
  static constexpr int kCount = 4;
  static bool ValidIndex(int index) { return index >= 0 && index < kCount; }
  static int BpsForIndex(int index) { return BpsForIndex(DefaultTiers(), index); }
  static int IndexForBps(int bps) { return IndexForBps(DefaultTiers(), bps); }

  static int ClampCustomMbps(int mbps) {
    return std::clamp(mbps, kMinExplicitMbps, kMaxExplicitMbps);
  }

  static int ClampWireBps(int bps) {
    if (bps < 0) return kNoCapBps;
    if (bps > kWireMaxBps) return kWireMaxBps;
    return bps;
  }

  // Legacy peers (v1.7.7 and earlier) reject max_bitrate_bps > 100 Mbps.
  static int WireCapBpsForPeer(int requested_bps, bool peer_supports_high_bitrate) {
    if (requested_bps <= 0) return kNoCapBps;
    const int max_bps = peer_supports_high_bitrate ? kWireMaxBps : kLegacyWireMaxBps;
    return std::min(requested_bps, max_bps);
  }

  // Mbps * 1e6 bits/s / 8 * 3600 s / 1e9 = Mbps * 0.45 GB/hour.
  static constexpr double EstimatedGbPerHour(int mbps) {
    return mbps <= 0 ? 0.0 : static_cast<double>(mbps) * 0.45;
  }
};

}  // namespace crossdesk

#endif  // CROSSDESK_GUI_BITRATE_CAP_PRESET_H_

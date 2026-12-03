#include "features/settings/bitrate_tiers.h"

#include "features/settings/bitrate_cap_preset.h"

namespace crossdesk {

std::vector<ui::BitrateTierEntry> BitrateTierRows(const ConfigCenter& config) {
  auto tiers = config.GetBitrateTiers();
  std::vector<ui::BitrateTierEntry> rows;
  rows.reserve(tiers.size());
  for (auto& tier : tiers) {
    const BitrateTier preset{std::move(tier.name), tier.mbps};
    rows.push_back({slint::SharedString(preset.name), preset.mbps,
                    slint::SharedString(BitrateCapPreset::FormatTierLabel(preset))});
  }
  return rows;
}

int BitrateTierIndex(const slint::Model<ui::BitrateTierEntry>& rows, int cap_bps) {
  if (cap_bps == 0) return BitrateCapPreset::kAutoIndex;
  for (std::size_t i = 1, count = rows.row_count(); i < count; ++i) {
    if (const auto tier = rows.row_data(i); tier && tier->mbps * 1'000'000 == cap_bps)
      return static_cast<int>(i);
  }
  return BitrateCapPreset::kAutoIndex;
}

void BindBitrateTierEditor(const slint::ComponentHandle<ui::StreamWindow>& stream,
                           ConfigCenter& config, std::function<void()> publish) {
  const auto save = [&config, publish](const std::vector<ConfigCenter::BitrateTierConfig>& tiers) {
    if (config.SetBitrateTiers(tiers) == 0) publish();
  };
  stream->on_add_bitrate_tier([&config, save](slint::SharedString name, int mbps) {
    if (mbps < BitrateCapPreset::kMinExplicitMbps ||
        mbps > BitrateCapPreset::kMaxExplicitMbps) return;
    auto tiers = config.GetBitrateTiers();
    if (tiers.size() >= BitrateCapPreset::kMaxCustomTiers) return;
    tiers.push_back({std::string(name), mbps});
    save(tiers);
  });
  stream->on_update_bitrate_tier([&config, save](int index, slint::SharedString name, int mbps) {
    if (mbps < BitrateCapPreset::kMinExplicitMbps ||
        mbps > BitrateCapPreset::kMaxExplicitMbps) return;
    auto tiers = config.GetBitrateTiers();
    if (index <= 0 || index >= static_cast<int>(tiers.size())) return;
    tiers[index] = {std::string(name), mbps};
    save(tiers);
  });
  stream->on_remove_bitrate_tier([&config, save](int index) {
    auto tiers = config.GetBitrateTiers();
    if (index <= 0 || index >= static_cast<int>(tiers.size())) return;
    tiers.erase(tiers.begin() + index);
    save(tiers);
  });
  stream->on_reset_bitrate_tiers([save] {
    std::vector<ConfigCenter::BitrateTierConfig> defaults;
    for (auto& tier : BitrateCapPreset::DefaultTiers()) {
      defaults.push_back({std::move(tier.name), tier.mbps});
    }
    save(defaults);
  });
  stream->on_move_bitrate_tier([&config, publish = std::move(publish)](int from, int to) {
    if (config.MoveBitrateTier(from, to) != 0) return false;
    publish();
    return true;
  });
}

}  // namespace crossdesk

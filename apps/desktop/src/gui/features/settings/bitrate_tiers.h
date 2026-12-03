#ifndef FARLINK_GUI_FEATURES_SETTINGS_BITRATE_TIERS_H_
#define FARLINK_GUI_FEATURES_SETTINGS_BITRATE_TIERS_H_

#include <functional>
#include <vector>

#include "config_center.h"
#include "crossdesk_ui.h"

namespace crossdesk {

std::vector<ui::BitrateTierEntry> BitrateTierRows(const ConfigCenter& config);
int BitrateTierIndex(const slint::Model<ui::BitrateTierEntry>& rows, int cap_bps);

// Publish the new tier model only after the config write succeeds. Selecting
// a cap is separate and works in numeric Bps, independent of this order.
void BindBitrateTierEditor(const slint::ComponentHandle<ui::StreamWindow>& stream,
                           ConfigCenter& config, std::function<void()> publish);

}  // namespace crossdesk

#endif  // FARLINK_GUI_FEATURES_SETTINGS_BITRATE_TIERS_H_

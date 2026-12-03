#ifndef FARLINK_GUI_FEATURES_SETTINGS_NETWORK_OVERLAY_H_
#define FARLINK_GUI_FEATURES_SETTINGS_NETWORK_OVERLAY_H_

#include <functional>

#include "config_center.h"
#include "crossdesk_ui.h"

namespace crossdesk {

void ApplyNetworkOverlayLayout(
    const slint::ComponentHandle<ui::StreamWindow>& stream,
    const ConfigCenter::NetworkOverlayConfig& layout);

// Loads the effective preferences without saving. Callbacks publish committed
// changes to live windows, including the source of the change.
void BindNetworkOverlay(
    const slint::ComponentHandle<ui::StreamWindow>& stream,
    ConfigCenter& config, std::function<void(bool)> apply_visibility,
    std::function<void(const ConfigCenter::NetworkOverlayConfig&)> apply_layout);

}  // namespace crossdesk

#endif  // FARLINK_GUI_FEATURES_SETTINGS_NETWORK_OVERLAY_H_

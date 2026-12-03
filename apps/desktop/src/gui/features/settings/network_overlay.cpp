#include "features/settings/network_overlay.h"

#include <cmath>
#include <utility>

namespace crossdesk {
namespace {

ConfigCenter::NetworkOverlayConfig ReadNetworkOverlayLayout(
    const slint::ComponentHandle<ui::StreamWindow>& stream) {
  ConfigCenter::NetworkOverlayConfig layout;
  layout.x_ratio = stream->get_overlay_x_ratio();
  layout.y_ratio = stream->get_overlay_y_ratio();
  if (const float x = stream->get_overlay_x_logical(); x >= 0)
    layout.x_logical = x;
  if (const float y = stream->get_overlay_y_logical(); y >= 0)
    layout.y_logical = y;
  layout.width = static_cast<int>(std::lround(stream->get_overlay_width()));
  layout.height = static_cast<int>(std::lround(stream->get_overlay_height()));
  layout.font_size = stream->get_overlay_font_size();
  layout.opacity_percent = stream->get_overlay_opacity_percent();
  layout.layout_mode = stream->get_overlay_layout_mode();
  layout.show_clock = stream->get_overlay_show_clock();
  layout.show_transport = stream->get_overlay_show_transport();
  layout.show_fps = stream->get_overlay_show_fps();
  layout.show_bitrate = stream->get_overlay_show_bitrate();
  layout.show_rtt = stream->get_overlay_show_rtt();
  layout.show_frame_latency = stream->get_overlay_show_frame_latency();
  layout.show_loss = stream->get_overlay_show_loss();
  layout.show_resolution_tier = stream->get_overlay_show_resolution_tier();
  layout.show_codec = stream->get_overlay_show_codec();
  layout.show_endpoints = stream->get_overlay_show_endpoints();
  layout.editable = stream->get_overlay_editable();
  return layout;
}

}  // namespace

void ApplyNetworkOverlayLayout(
    const slint::ComponentHandle<ui::StreamWindow>& stream,
    const ConfigCenter::NetworkOverlayConfig& layout) {
  stream->set_overlay_x_ratio(layout.x_ratio);
  stream->set_overlay_y_ratio(layout.y_ratio);
  stream->set_overlay_x_logical(layout.x_logical.value_or(-1.f));
  stream->set_overlay_y_logical(layout.y_logical.value_or(-1.f));
  stream->set_overlay_width(static_cast<float>(layout.width));
  stream->set_overlay_height(static_cast<float>(layout.height));
  stream->set_overlay_font_size(layout.font_size);
  stream->set_overlay_opacity_percent(layout.opacity_percent);
  stream->set_overlay_layout_mode(layout.layout_mode);
  stream->set_overlay_show_clock(layout.show_clock);
  stream->set_overlay_show_transport(layout.show_transport);
  stream->set_overlay_show_fps(layout.show_fps);
  stream->set_overlay_show_bitrate(layout.show_bitrate);
  stream->set_overlay_show_rtt(layout.show_rtt);
  stream->set_overlay_show_frame_latency(layout.show_frame_latency);
  stream->set_overlay_show_loss(layout.show_loss);
  stream->set_overlay_show_resolution_tier(layout.show_resolution_tier);
  stream->set_overlay_show_codec(layout.show_codec);
  stream->set_overlay_show_endpoints(layout.show_endpoints);
  stream->set_overlay_editable(layout.editable);
}

void BindNetworkOverlay(
    const slint::ComponentHandle<ui::StreamWindow>& stream,
    ConfigCenter& config, std::function<void(bool)> apply_visibility,
    std::function<void(const ConfigCenter::NetworkOverlayConfig&)> apply_layout) {
  ApplyNetworkOverlayLayout(stream, config.GetNetworkOverlayConfig());
  stream->set_stats_visible(config.ShowNetworkOverlay());

  stream->on_toggle_stats([&config, apply = std::move(apply_visibility)] {
    const bool visible = !config.ShowNetworkOverlay();
    if (config.SetShowNetworkOverlay(visible) == 0) apply(visible);
  });

  auto commit_layout = [&config, weak = slint::ComponentWeakHandle(stream),
                        apply = std::move(apply_layout)](bool reset) {
    const auto current = weak.lock();
    if (!current) return;
    const auto before = config.GetNetworkOverlayConfig();
    const auto selected = reset ? ConfigCenter::NetworkOverlayConfig{}
                                : ReadNetworkOverlayLayout(*current);
    if (config.SetNetworkOverlayConfig(selected) != 0) {
      ApplyNetworkOverlayLayout(*current, before);
      return;
    }
    const auto after = config.GetNetworkOverlayConfig();
    if (!(before == after)) apply(after);
  };
  stream->on_save_network_overlay_config([commit_layout] { commit_layout(false); });
  stream->on_reset_network_overlay_config(
      [commit_layout = std::move(commit_layout)] { commit_layout(true); });
}

}  // namespace crossdesk

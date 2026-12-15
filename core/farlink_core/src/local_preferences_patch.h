#pragma once

#include <algorithm>
#include <iterator>
#include <optional>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>

#include "local_preferences_runtime.h"

namespace crossdesk::core_detail {

inline std::optional<int> UpdateLocalPreferences(
    const nlohmann::json& patch, ConfigCenter& config, LocalPreferencesRuntime& runtime,
    bool available, bool capture_sleep_supported) {
  static constexpr const char* keys[] = {
      "show_network_overlay", "bitrate_tiers", "theme_mode", "accent_color",
      "open_at_login", "capture_prevent_sleep", "automatic_update_checks", "drag_drop_prompt",
      "clipboard_assist_detect", "network_proxy", "check_for_update", "open_update_release",
      "download_update", "cancel_update_download", "install_update"};
  const auto match = std::find_if(std::begin(keys), std::end(keys),
      [&](const char* key) { return patch.contains(key); });
  if (match == std::end(keys)) return std::nullopt;
  if (patch.size() != 1) return -2;
  if (!available) return -1;
  const std::string_view key = *match;
  const auto& value = patch.at(*match);
  if (key == "bitrate_tiers") {
    if (!value.is_array() || value.empty() || value.size() > 12) return -2;
    std::vector<ConfigCenter::BitrateTierConfig> tiers;
    tiers.reserve(value.size());
    for (const auto& row : value) {
      if (!row.is_object() || row.size() != 2 || !row.contains("name") ||
          !row["name"].is_string() || !row.contains("mbps") || !row["mbps"].is_number_integer()) return -2;
      const auto& name = row["name"].get_ref<const std::string&>();
      const auto& mbps = row["mbps"];
      if (name.empty() || name.size() > 256 || std::any_of(name.begin(), name.end(),
              [](unsigned char c) { return c < 32 || c == 127; }) ||
          mbps < (tiers.empty() ? 0 : 1) || mbps > (tiers.empty() ? 0 : 500)) return -2;
      tiers.push_back({name, mbps.get<int>()});
    }
    return config.SetBitrateTiers(tiers);
  }
  if (key == "network_proxy") {
    if (!value.is_object() || value.size() != 3 || !value.contains("mode") ||
        !value["mode"].is_number_integer() || value["mode"] < 0 || value["mode"] > 3 ||
        !value.contains("host") || !value["host"].is_string() || !value.contains("port") ||
        !value["port"].is_number_integer() || value["port"] < 0 || value["port"] > 65535) return -2;
    const ConfigCenter::NetworkProxy proxy{
        static_cast<ConfigCenter::NetworkProxy::Mode>(value["mode"].get<int>()),
        value["host"].get<std::string>(), value["port"].get<int>()};
    return proxy.IsValid() ? config.SetNetworkProxy(proxy) : -2;
  }
  if (key == "theme_mode" || key == "accent_color") {
    if (!value.is_string()) return -2;
    auto p = config.GetFrontendPreferences();
    (key == "theme_mode" ? p.theme_mode : p.accent_color) = value.get<std::string>();
    return config.SetFrontendPreferences(p);
  }
  if (!value.is_boolean()) return -2;
  const bool enabled = value.get<bool>();
  if (key == "show_network_overlay") return config.SetShowNetworkOverlay(enabled);
  if (key == "open_at_login") return runtime.ChangeLoginItem(config, enabled) ? 0 : -1;
  if (key == "automatic_update_checks") return config.SetAutomaticUpdateChecks(enabled);
  if (key == "check_for_update") return enabled && runtime.StartUpdateCheck(config, true) ? 0 : -1;
  if (key == "download_update") return enabled && runtime.StartUpdateDownload(config) ? 0 : -1;
  if (key == "cancel_update_download") return enabled && runtime.CancelUpdateDownload() ? 0 : -1;
  if (key == "install_update") return enabled && runtime.InstallDownloadedUpdate() ? 0 : -1;
  if (key == "open_update_release") {
    const auto& url = runtime.ReleaseUrl();
    return enabled && !url.empty() && SDL_OpenURL(url.c_str()) ? 0 : -1;
  }
  auto p = config.GetFrontendPreferences();
  if (key == "capture_prevent_sleep") {
    if (!capture_sleep_supported) return -1;
    p.capture_prevent_sleep = enabled;
  } else if (key == "drag_drop_prompt") {
#if defined(_WIN32) || defined(__APPLE__)
    p.drag_drop_prompt = enabled;
#else
    return -1;
#endif
  } else {
    p.clipboard_assist_detect = enabled;
  }
  return config.SetFrontendPreferences(p);
}

}  // namespace crossdesk::core_detail

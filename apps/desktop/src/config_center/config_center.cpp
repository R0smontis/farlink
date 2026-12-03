#include "config_center.h"

#include <video_frame_rate.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <vector>

#include "SimpleIni.h"
#include "autostart.h"
#include "privacy/privacy_cover_style.h"
#include "platform/autostart_backend.h"
#include "platform/machine_identity.h"
#include "rd_log.h"
#include <minirtc.h>

#ifdef _WIN32
#include "platform/windows/runtime_daemon.h"
#include "platform/windows/service/autostart_control.h"
#endif

#ifdef __APPLE__
#include "platform/macos/runtime_daemon.h"
#endif

#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/runtime_daemon.h"
#endif

namespace crossdesk {

struct ConfigCenter::IniStorage : CSimpleIniA {
  nlohmann::json stream_window_sizes = nlohmann::json::object();
};

namespace {

bool IsValidTurnModeValue(long value) {
  return value >= static_cast<long>(ConfigCenter::TURN_MODE::DISABLED) &&
         value <= static_cast<long>(ConfigCenter::TURN_MODE::FORCE_TCP);
}

bool ValidStreamWindowSize(std::int64_t width, std::int64_t height) {
  return width >= 640 && height >= 360 && width <= 32768 && height <= 32768;
}

bool IsValidInputSensitivity(std::int64_t percent) {
  return percent >= 10 && percent <= 500;
}

int ReadStartingBitrate(const CSimpleIniA& ini, const char* section,
                        const char* key, int fallback) {
  const char* value = ini.GetValue(section, key, nullptr);
  if (!value) return fallback;
  const char* end = value + std::strlen(value);
  int bps = 0;
  const auto parsed = std::from_chars(value, end, bps);
  // The upper bound mirrors the library's D2 network ceiling (80 Mbps since
  // the Wave-3A raise; minirtc bitrate_limits.h). The library validates again
  // at session start, so a process-level env override still clamps safely.
  if (parsed.ec != std::errc{} || parsed.ptr != end ||
      bps < 300'000 || bps > 80'000'000) {
    LOG_WARN("Invalid {} configuration, using {} bps", key, fallback);
    return fallback;
  }
  return bps;
}

std::string TrimAsciiWhitespace(std::string value) {
  const auto is_space = [](unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
           c == '\v';
  };
  const auto begin = std::find_if_not(value.begin(), value.end(), is_space);
  if (begin == value.end()) return {};
  const auto end = std::find_if_not(value.rbegin(), value.rend(), is_space).base();
  return std::string(begin, end);
}

ConfigCenter::NetworkOverlayConfig ClampNetworkOverlayConfig(
    ConfigCenter::NetworkOverlayConfig config) {
  config.x_ratio = std::clamp(config.x_ratio, 0.0f, 1.0f);
  config.y_ratio = std::clamp(config.y_ratio, 0.0f, 1.0f);
  if (config.x_logical && (!std::isfinite(*config.x_logical) || *config.x_logical < 0))
    config.x_logical.reset();
  if (config.y_logical && (!std::isfinite(*config.y_logical) || *config.y_logical < 0))
    config.y_logical.reset();
  config.width = std::clamp(config.width, 88, 460);
  config.height = std::clamp(config.height, 36, 460);
  config.font_size = std::clamp(config.font_size, 8, 24);
  config.opacity_percent = std::clamp(config.opacity_percent, 20, 100);
  config.layout_mode = std::clamp(config.layout_mode, 0, 1);
  return config;
}

nlohmann::json NetworkOverlayConfigJson(
    const ConfigCenter::NetworkOverlayConfig& config) {
  nlohmann::json saved = {
      {"x_ratio", config.x_ratio},
      {"y_ratio", config.y_ratio},
      {"width", config.width},
      {"height", config.height},
      {"font_size", config.font_size},
      {"opacity_percent", config.opacity_percent},
      {"layout_mode", config.layout_mode},
      {"show_clock", config.show_clock},
      {"show_transport", config.show_transport},
      {"show_fps", config.show_fps},
      {"show_bitrate", config.show_bitrate},
      {"show_rtt", config.show_rtt},
      {"show_frame_latency", config.show_frame_latency},
      {"show_loss", config.show_loss},
      {"show_resolution_tier", config.show_resolution_tier},
      {"show_codec", config.show_codec},
      {"show_endpoints", config.show_endpoints},
      {"editable", config.editable},
  };
  if (config.x_logical) saved["x_logical"] = *config.x_logical;
  if (config.y_logical) saved["y_logical"] = *config.y_logical;
  return saved;
}

ConfigCenter::NetworkOverlayConfig NetworkOverlayConfigFromJson(
    const nlohmann::json& saved) {
  ConfigCenter::NetworkOverlayConfig config{};
  if (!saved.is_object()) return config;
  const auto clamp_f = [](double v, float lo, float hi) {
    return static_cast<float>(
        std::clamp(v, static_cast<double>(lo), static_cast<double>(hi)));
  };
  if (saved.contains("x_ratio") && saved["x_ratio"].is_number())
    config.x_ratio = clamp_f(saved["x_ratio"].get<double>(), 0.0f, 1.0f);
  if (saved.contains("y_ratio") && saved["y_ratio"].is_number())
    config.y_ratio = clamp_f(saved["y_ratio"].get<double>(), 0.0f, 1.0f);
  const auto read_position = [&saved](const char* key) -> std::optional<float> {
    const auto entry = saved.find(key);
    if (entry == saved.end() || !entry->is_number()) return std::nullopt;
    const float value = entry->get<float>();
    if (!std::isfinite(value) || value < 0) return std::nullopt;
    return value;
  };
  config.x_logical = read_position("x_logical");
  config.y_logical = read_position("y_logical");
  if (saved.contains("width") && saved["width"].is_number_integer())
    config.width = std::clamp(saved["width"].get<int>(), 88, 460);
  if (saved.contains("height") && saved["height"].is_number_integer())
    config.height = std::clamp(saved["height"].get<int>(), 36, 460);
  if (saved.contains("font_size") && saved["font_size"].is_number_integer())
    config.font_size = std::clamp(saved["font_size"].get<int>(), 8, 24);
  if (saved.contains("opacity_percent") &&
      saved["opacity_percent"].is_number_integer())
    config.opacity_percent =
        std::clamp(saved["opacity_percent"].get<int>(), 20, 100);
  if (saved.contains("layout_mode") && saved["layout_mode"].is_number_integer())
    config.layout_mode = std::clamp(saved["layout_mode"].get<int>(), 0, 1);
  const auto read_bool = [&saved](const char* key, bool& field) {
    if (saved.contains(key) && saved[key].is_boolean())
      field = saved[key].get<bool>();
  };
  read_bool("show_clock", config.show_clock);
  read_bool("show_transport", config.show_transport);
  read_bool("show_fps", config.show_fps);
  read_bool("show_bitrate", config.show_bitrate);
  read_bool("show_rtt", config.show_rtt);
  read_bool("show_frame_latency", config.show_frame_latency);
  read_bool("show_loss", config.show_loss);
  read_bool("show_resolution_tier", config.show_resolution_tier);
  read_bool("show_codec", config.show_codec);
  read_bool("show_endpoints", config.show_endpoints);
  read_bool("editable", config.editable);
  return config;
}

nlohmann::json NetworkOverlayPresetsJson(
    const std::vector<ConfigCenter::NetworkOverlayPreset>& presets) {
  nlohmann::json payload = nlohmann::json::array();
  for (const auto& preset : presets) {
    payload.push_back(
        {{"name", preset.name}, {"config", NetworkOverlayConfigJson(preset.config)}});
  }
  return payload;
}

bool HasNetworkOverlayPresetName(
    const std::vector<ConfigCenter::NetworkOverlayPreset>& presets,
    const std::string& name) {
  return std::any_of(presets.begin(), presets.end(),
                     [&name](const auto& preset) { return preset.name == name; });
}

}  // namespace

ConfigCenter::ConfigCenter(const std::string& config_path)
    : config_path_(config_path), ini_(std::make_unique<IniStorage>()) {
  ini_->SetUnicode(true);
  Load();
}

ConfigCenter::~ConfigCenter() {}

int ConfigCenter::Load() {
  SI_Error rc = ini_->LoadFile(config_path_.c_str());
  const char* gap_override = std::getenv("MINIRTC_GAP_RESERVE");
  video_gap_compensation_ = ini_->GetBoolValue(section_, "video_gap_compensation",
      !gap_override || std::strcmp(gap_override, "0") != 0);
  if (rc < 0) {
    std::error_code error;
    if (std::filesystem::exists(config_path_, error) || error) {
      // An unreadable existing configuration must not silently disable access
      // restrictions or overwrite the user's settings with default values.
      trusted_devices_only_.store(true);
      discover_paired_shortcuts_.store(false);
      LOG_ERROR("Cannot read existing configuration; restricting incoming connections");
      return -1;
    }
    Save();
    return -1;
  }

  bool persist_config_migration = false;
  // Hardware codecs are always preferred, with software fallback in MiniRTC.
  persist_config_migration |= ini_->Delete(section_, "hardware_video_codec");
  // These options now belong only to the active remote connection. Discard
  // legacy local defaults so they cannot affect this host or new connections.
  persist_config_migration |= ini_->Delete(section_, "video_quality");
  persist_config_migration |= ini_->Delete(section_, "video_frame_rate");
  persist_config_migration |= ini_->Delete(section_, "video_adaptation_policy");
  persist_config_migration |= ini_->Delete(section_, "video_content_type");
  persist_config_migration |= ini_->Delete(section_, "screen_content");
  persist_config_migration |=
      ini_->Delete(section_, "enable_desktop_quality_optimization");
  persist_config_migration |=
      ini_->Delete(section_, "enable_minimize_to_tray");
  // Automatic screen lock on disconnect was removed. Drop the legacy key on
  // load so a stored `true` is ignored and cannot survive the next rewrite.
  persist_config_migration |=
      ini_->Delete(section_, "lock_on_disconnect");
  silent_autostart_ = ini_->GetBoolValue(section_, "silent_autostart", true);
  automatic_update_checks_ = ini_->GetBoolValue(section_, "automatic_update_checks", true);
  last_update_check_minute_ = ini_->GetLongValue(section_, "last_update_check_minute", 0);
  prefer_fast_lan_route_ = ini_->GetBoolValue(section_, "prefer_fast_lan_route", true);
  discover_paired_shortcuts_.store(ini_->GetBoolValue(section_, "discover_paired_shortcuts", true));
  show_network_overlay_ = ini_->GetBoolValue(section_, "show_network_overlay", false);
  const long default_bitrate = ini_->GetLongValue(section_, "default_bitrate_mbps", 0);
  const long default_cursor = ini_->GetLongValue(section_, "default_cursor_mode", 0);
  default_bitrate_mbps_ = default_bitrate >= 0 && default_bitrate <= 100 ? static_cast<int>(default_bitrate) : 0;
  default_cursor_mode_ = default_cursor >= 0 && default_cursor <= 2 ? static_cast<int>(default_cursor) : 0;
  // The legacy global flag carries no release identity.
  persist_config_migration |=
      ini_->Delete(section_, "sponsorship_prompt_dismissed");

  const long language_value =
      ini_->GetLongValue(section_, "language", static_cast<long>(language_));
  if (language_value < static_cast<long>(LANGUAGE::CHINESE) ||
      language_value > static_cast<long>(LANGUAGE::SYSTEM)) {
    language_ = LANGUAGE::ENGLISH;
  } else {
    language_ = static_cast<LANGUAGE>(language_value);
  }

  enable_ip_direct_ = ini_->GetBoolValue(section_, "enable_ip_direct", true);
  connection_mode_ =
      enable_ip_direct_ &&
              std::strcmp(ini_->GetValue(section_, "connection_mode", "id"), "ip") == 0
          ? CONNECTION_MODE::DIRECT_IP
          : CONNECTION_MODE::DEVICE_ID;

  // Capture always follows DXGI -> WGC -> GDI; discard old forced choices.
  persist_config_migration |= ini_->Delete(section_, "screen_capture_method");

  desktop_realtime_rate_control_.store(ini_->GetBoolValue(
      section_, "desktop_realtime_rate_control", ini_->GetBoolValue(section_, "nvenc_single_pass", true)));
  if (ini_->Delete(section_, "nvenc_single_pass")) {
    ini_->SetBoolValue(section_, "desktop_realtime_rate_control", desktop_realtime_rate_control_.load());
    persist_config_migration = true;
  }
  // The default and the invalid-value fallback are the same platform codec
  // (kDefaultVideoEncodeFormat): a stored value that is present and valid wins,
  // whether it is an explicit H.264 or H.265; anything else falls back to the
  // single platform default. The SDP negotiation still falls back to H.264
  // with peers that do not offer H.265.
  const long codec = ini_->GetLongValue(
      section_, "video_encode_format",
      static_cast<long>(kDefaultVideoEncodeFormat));
  video_encode_format_ = codec >= 0 && codec <= static_cast<long>(VIDEO_ENCODE_FORMAT::H265)
      ? static_cast<VIDEO_ENCODE_FORMAT>(codec) : kDefaultVideoEncodeFormat;

  const char* turn_mode_value = ini_->GetValue(section_, "turn_mode", nullptr);
  if (turn_mode_value != nullptr && strlen(turn_mode_value) > 0) {
    const long parsed_turn_mode = ini_->GetLongValue(
        section_, "turn_mode", static_cast<long>(turn_mode_));
    if (IsValidTurnModeValue(parsed_turn_mode)) {
      turn_mode_ = static_cast<TURN_MODE>(parsed_turn_mode);
    } else {
      LOG_WARN("Invalid TURN mode [{}], using auto UDP/TCP",
               parsed_turn_mode);
      turn_mode_ = TURN_MODE::AUTO_UDP_TCP;
    }
  } else {
    const bool legacy_enable_turn = ini_->GetBoolValue(
        section_, "enable_turn", turn_mode_ != TURN_MODE::DISABLED);
    turn_mode_ = legacy_enable_turn ? TURN_MODE::AUTO_UDP_TCP
                                    : TURN_MODE::DISABLED;
    ini_->SetLongValue(section_, "turn_mode", static_cast<long>(turn_mode_));
    persist_config_migration = true;
  }
  // Migrate the former user switch. Keep true in the file for older builds,
  // while the current application always requests encrypted native media.
  if (!ini_->GetBoolValue(section_, "enable_srtp", false)) {
    ini_->SetBoolValue(section_, "enable_srtp", true);
    persist_config_migration = true;
  }
  direct_start_bitrate_bps_ = ReadStartingBitrate(
      *ini_, section_, "direct_start_bitrate_bps", kDefaultDirectStartBitrateBps);
  relay_start_bitrate_bps_ = ReadStartingBitrate(
      *ini_, section_, "relay_start_bitrate_bps", kDefaultRelayStartBitrateBps);
  disable_receiver_padding_probing_ = ini_->GetBoolValue(
      section_, "disable_receiver_padding_probing",
      kDefaultDisableReceiverPaddingProbing);
  if (!ini_->GetValue(section_, "disable_receiver_padding_probing", nullptr)) {
    ini_->SetBoolValue(section_, "disable_receiver_padding_probing",
                      disable_receiver_padding_probing_);
    persist_config_migration = true;
  }
  // Populate old configurations and repair invalid values so the file shows
  // the estimates that will actually be used for subsequent connections.
  for (const auto& entry :
       {std::make_pair("direct_start_bitrate_bps", direct_start_bitrate_bps_),
        std::make_pair("relay_start_bitrate_bps", relay_start_bitrate_bps_)}) {
    if (std::to_string(entry.second) != ini_->GetValue(section_, entry.first, "")) {
      ini_->SetLongValue(section_, entry.first, entry.second);
      persist_config_migration = true;
    }
  }
  enable_self_hosted_ =
      ini_->GetBoolValue(section_, "enable_self_hosted", enable_self_hosted_);

  const char* signal_server_host_value =
      ini_->GetValue(section_, "signal_server_host", nullptr);
  if (signal_server_host_value != nullptr &&
      strlen(signal_server_host_value) > 0) {
    signal_server_host_ = signal_server_host_value;
  } else {
    signal_server_host_ = "";
  }
  const char* signal_server_port_value =
      ini_->GetValue(section_, "signal_server_port", nullptr);
  if (signal_server_port_value != nullptr &&
      strlen(signal_server_port_value) > 0) {
    signal_server_port_ =
        static_cast<int>(ini_->GetLongValue(section_, "signal_server_port", 0));
  } else {
    signal_server_port_ = 0;
  }
  enable_autostart_ =
      ini_->GetBoolValue(section_, "enable_autostart", enable_autostart_);
  enable_daemon_ = ini_->GetBoolValue(section_, "enable_daemon", enable_daemon_);
  enable_privacy_screen_.store(
      ini_->GetBoolValue(section_, "enable_privacy_screen", true));
  privacy_local_unlock_allowed_.store(
      ini_->GetBoolValue(section_, "privacy_local_unlock_allowed", true));
  privacy_black_screen_.store(ini_->GetBoolValue(section_, "privacy_black_screen", false));
  {
    // The style key is authoritative once recognized. Profiles written before
    // the style existed only carry privacy_black_screen, which migrates to
    // the black cover; everything else keeps the historical branded cover.
    const char* style_value = ini_->GetValue(section_, "privacy_cover_style", nullptr);
    if (style_value && style_value[0] &&
        PrivacyCoverStyleFromString(style_value) == PrivacyCoverStyle::kBranded &&
        std::string(style_value) != "branded") {
      LOG_WARN("Unknown privacy_cover_style '{}', keeping migrated default",
               style_value);
    }
    const PrivacyCoverStyle loaded =
        MigratePrivacyCoverStyle(style_value, privacy_black_screen_.load());
    privacy_cover_style_.store(static_cast<int>(loaded));
    privacy_black_screen_.store(loaded == PrivacyCoverStyle::kBlack);
  }
  trusted_devices_only_.store(
      ini_->GetValue(section_, "trusted_devices_only", nullptr) != nullptr &&
      ini_->GetBoolValue(section_, "trusted_devices_only", true));
  save_remote_previews_.store(
      ini_->GetBoolValue(section_, "save_remote_previews", true));
  pause_video_when_minimized_.store(
      ini_->GetBoolValue(section_, "pause_video_when_minimized", true));
  auto read_sensitivity = [&](const char* key) {
    const long percent = ini_->GetLongValue(section_, key, 100);
    return IsValidInputSensitivity(percent) ? static_cast<int>(percent) : 100;
  };
  mouse_sensitivity_percent_ = read_sensitivity("mouse_sensitivity_percent");
  {
    // The controller-side preferred capture tier. Anything that is not a valid
    // tier (30/60/90/120/144) — a corrupt value, or one written by an older or
    // newer build — falls back to the 60 fps default rather than surviving.
    const long preferred = ini_->GetLongValue(section_, "video_frame_rate_preference", 60);
    video_frame_rate_preference_ =
        IsValidVideoFrameRate(static_cast<int>(preferred)) ? static_cast<int>(preferred) : 60;
  }
  video_true_color_444_ = ini_->GetLongValue(section_, "video_true_color_444", 0) == 1;
  legacy_wheel_sensitivity_percent_ = read_sensitivity("wheel_sensitivity_percent");
  const auto devices = nlohmann::json::parse(
      ini_->GetValue(section_, "device_wheel_sensitivity", "{}"), nullptr, false);
  device_wheel_sensitivity_.clear();
  if (devices.is_object()) {
    for (const auto& [device, value] : devices.items()) {
      if (!device.empty() && value.is_number_integer() &&
          IsValidInputSensitivity(value.get<std::int64_t>()))
        device_wheel_sensitivity_.emplace(device, value.get<int>());
    }
  }
  const auto shortcut_modes = nlohmann::json::parse(
      ini_->GetValue(section_, "device_keyboard_shortcut_mode", "{}"), nullptr, false);
  device_keyboard_shortcut_mode_.clear();
  if (shortcut_modes.is_object()) {
    for (const auto& [device, value] : shortcut_modes.items()) {
      if (!device.empty() && value.is_number_integer()) {
        const auto mode = value.get<std::int64_t>();
        if (mode >= 0 && mode <= 1) device_keyboard_shortcut_mode_.emplace(device, static_cast<int>(mode));
      }
    }
  }
  const auto ctrl_cmd_swaps = nlohmann::json::parse(
      ini_->GetValue(section_, "device_ctrl_cmd_swap", "{}"), nullptr, false);
  device_ctrl_cmd_swap_.clear();
  if (ctrl_cmd_swaps.is_object()) {
    for (const auto& [device, value] : ctrl_cmd_swaps.items()) {
      if (!device.empty() && value.is_number_integer()) {
        const auto enabled = value.get<std::int64_t>();
        if (enabled >= 0 && enabled <= 1)
          device_ctrl_cmd_swap_.emplace(device, static_cast<int>(enabled));
      }
    }
  }
  const auto bitrate_caps = nlohmann::json::parse(
      ini_->GetValue(section_, "device_video_bitrate_cap_bps", "{}"), nullptr, false);
  device_video_bitrate_cap_bps_.clear();
  if (bitrate_caps.is_object()) {
    for (const auto& [device, value] : bitrate_caps.items()) {
      if (!device.empty() && value.is_number_integer()) {
        const auto bps = value.get<std::int64_t>();
        if (bps >= 0 && bps <= 100'000'000 && (bps % 1'000'000) == 0)
          device_video_bitrate_cap_bps_.emplace(device, static_cast<int>(bps));
      }
    }
  }
  const auto cursor_modes = nlohmann::json::parse(
      ini_->GetValue(section_, "device_cursor_mode", "{}"), nullptr, false);
  device_cursor_mode_.clear();
  if (cursor_modes.is_object()) {
    for (const auto& [device, value] : cursor_modes.items()) {
      if (!device.empty() && value.is_number_integer()) {
        const auto mode = value.get<std::int64_t>();
        if (mode >= 0 && mode <= 2)
          device_cursor_mode_.emplace(device, static_cast<int>(mode));
      }
    }
  }
  bitrate_tiers_.clear();
  const auto saved_tiers = nlohmann::json::parse(
      ini_->GetValue(section_, "video_bitrate_tiers", "[]"), nullptr, false);
  if (saved_tiers.is_array()) {
    for (const auto& entry : saved_tiers) {
      if (!entry.is_object()) continue;
      const auto name = entry.value("name", std::string{});
      const auto mbps = entry.value("mbps", -1);
      if (mbps < 0 || mbps > 100) continue;
      if (bitrate_tiers_.size() >= 12) break;
      bitrate_tiers_.push_back({name, mbps});
    }
  }
  network_overlay_config_ = NetworkOverlayConfig{};
  const auto saved_overlay = nlohmann::json::parse(
      ini_->GetValue(section_, "network_overlay_config", "{}"), nullptr, false);
  network_overlay_config_ = NetworkOverlayConfigFromJson(saved_overlay);
  // Named layouts. A profile written before presets existed has no preset key;
  // its effective layout becomes the default preset so the migration never
  // changes what the user sees. Invalid/duplicate entries are dropped, not
  // turned into surprise layouts.
  network_overlay_presets_.clear();
  active_network_overlay_preset_.clear();
  const auto saved_presets = nlohmann::json::parse(
      ini_->GetValue(section_, "network_overlay_presets", "[]"), nullptr, false);
  if (saved_presets.is_array()) {
    for (const auto& entry : saved_presets) {
      if (network_overlay_presets_.size() >= kMaxNetworkOverlayPresets) break;
      if (!entry.is_object()) continue;
      if (!entry.contains("name") || !entry["name"].is_string()) continue;
      const auto name =
          NormalizeNetworkOverlayPresetName(entry["name"].get<std::string>());
      if (name.empty() || HasNetworkOverlayPresetName(network_overlay_presets_, name))
        continue;
      const auto config = entry.find("config");
      if (config == entry.end() || !config->is_object()) continue;
      network_overlay_presets_.push_back({name, NetworkOverlayConfigFromJson(*config)});
    }
  }
  bool overlay_presets_migrated = false;
  if (network_overlay_presets_.empty()) {
    network_overlay_presets_.push_back(
        {kDefaultNetworkOverlayPresetName, network_overlay_config_});
    active_network_overlay_preset_ = kDefaultNetworkOverlayPresetName;
    overlay_presets_migrated = true;
  } else {
    const std::string saved_active = NormalizeNetworkOverlayPresetName(
        ini_->GetValue(section_, "network_overlay_active_preset", ""));
    if (!saved_active.empty() &&
        HasNetworkOverlayPresetName(network_overlay_presets_, saved_active)) {
      const auto preset = std::find_if(
          network_overlay_presets_.begin(), network_overlay_presets_.end(),
          [&saved_active](const auto& entry) { return entry.name == saved_active; });
      // The active marker means "this layout is the effective layout". A
      // hand-edited file where they diverged is treated as a custom layout.
      if (preset->config == network_overlay_config_)
        active_network_overlay_preset_ = saved_active;
      else
        overlay_presets_migrated = true;
    } else if (!saved_active.empty()) {
      // An unknown active name is cleared rather than guessed.
      overlay_presets_migrated = true;
    }
  }
  if (overlay_presets_migrated) {
    const auto presets_payload = NetworkOverlayPresetsJson(network_overlay_presets_);
    ini_->SetValue(section_, "network_overlay_presets", presets_payload.dump().c_str());
    ini_->SetValue(section_, "network_overlay_active_preset",
                   active_network_overlay_preset_.c_str());
    persist_config_migration = true;
  }
  const auto port_forward_allow = nlohmann::json::parse(
      ini_->GetValue(section_, "device_port_forward_allowlist", "{}"), nullptr, false);
  device_port_forward_allowlist_.clear();
  if (port_forward_allow.is_object()) {
    for (const auto& [device, value] : port_forward_allow.items()) {
      // Persistent consent is meaningful only for a cryptographically
      // verified trusted-device key ("trusted/<public_key>"). Any other key
      // shape — a LAN device id, a signal user id, a hostname — names a
      // peer-claimed identity this host never authenticated, so the entry is
      // inert by construction: dropped at load, never written at save.
      if (device.rfind("trusted/", 0) != 0 || device.size() <= 8 ||
          !value.is_array())
        continue;
      std::set<std::uint16_t> ports;
      for (const auto& port : value) {
        if (!port.is_number_integer()) continue;
        const auto number = port.get<std::int64_t>();
        // Consent is only ever as broad as the operator wrote: invalid
        // entries drop out instead of widening or shifting meaning.
        if (number >= 1 && number <= 65535)
          ports.insert(static_cast<std::uint16_t>(number));
      }
      if (!ports.empty())
        device_port_forward_allowlist_.emplace(device, std::move(ports));
    }
  }
  const auto port_forward_rules = nlohmann::json::parse(
      ini_->GetValue(section_, "device_port_forward_rules", "{}"), nullptr, false);
  device_port_forward_rules_.clear();
  if (port_forward_rules.is_object()) {
    for (const auto& [device, value] : port_forward_rules.items()) {
      if (device.empty() || !value.is_object()) continue;
      std::map<std::uint16_t, std::uint16_t> rules;
      for (const auto& [local_text, remote] : value.items()) {
        if (!remote.is_number_integer()) continue;
        long long local = 0;
        const auto parsed = std::from_chars(local_text.data(),
            local_text.data() + local_text.size(), local);
        const auto remote_number = remote.get<long long>();
        if (parsed.ec == std::errc{} &&
            parsed.ptr == local_text.data() + local_text.size() &&
            local >= 1 && local <= 65535 && remote_number >= 1 &&
            remote_number <= 65535)
          rules.emplace(static_cast<std::uint16_t>(local),
                        static_cast<std::uint16_t>(remote_number));
      }
      if (!rules.empty())
        device_port_forward_rules_.emplace(device, std::move(rules));
    }
  }
  auto sizes = nlohmann::json::parse(
      ini_->GetValue(section_, "device_stream_window_sizes", "{}"), nullptr, false);
  ini_->stream_window_sizes = sizes.is_object() ? std::move(sizes) : nlohmann::json::object();
  portable_service_prompt_suppressed_ =
      ini_->GetBoolValue(section_, "portable_service_prompt_suppressed",
                        portable_service_prompt_suppressed_);

  const char* file_transfer_save_path_value =
      ini_->GetValue(section_, "file_transfer_save_path", nullptr);
  if (file_transfer_save_path_value != nullptr &&
      strlen(file_transfer_save_path_value) > 0) {
    file_transfer_save_path_ = file_transfer_save_path_value;
  } else {
    file_transfer_save_path_ = "";
  }

  if (persist_config_migration && CommitIni() < 0) {
    return -1;
  }

  return 0;
}

int ConfigCenter::CommitIni(bool warn_only) {
  // Write beside the destination and rename only after a complete save. A
  // failed write must not truncate the last usable configuration.
  const auto log_failure = [warn_only](const std::string& message) {
    if (warn_only) LOG_WARN("{}", message);
    else LOG_ERROR("{}", message);
  };
  static std::atomic<unsigned long> sequence{0};
  const std::string temporary = config_path_ + ".tmp-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
      "-" + std::to_string(sequence++);
  std::error_code error;
  if (ini_->SaveFile(temporary.c_str()) < 0) {
    log_failure("Failed to write configuration: " + config_path_);
    std::filesystem::remove(temporary, error);
    return -1;
  }
  const auto previous = std::filesystem::status(config_path_, error);
  if (!error && std::filesystem::is_regular_file(previous)) {
    std::filesystem::permissions(temporary, previous.permissions(), error);
    if (error) {
      log_failure("Failed to preserve configuration permissions: " + error.message());
      std::filesystem::remove(temporary, error);
      return -1;
    }
  }
  std::filesystem::rename(temporary, config_path_, error);
  if (!error) return 0;
  log_failure("Failed to replace configuration " + config_path_ + ": " + error.message());
  std::filesystem::remove(temporary, error);
  return -1;
}

int ConfigCenter::StoreValues(
    std::initializer_list<std::pair<const char*, std::string>> values) {
  std::vector<std::pair<const char*, std::optional<std::string>>> previous;
  for (const auto& value : values) {
    const char* old = ini_->GetValue(section_, value.first, nullptr);
    previous.emplace_back(value.first, old ? std::optional<std::string>(old) : std::nullopt);
    ini_->SetValue(section_, value.first, value.second.c_str());
  }
  if (CommitIni() == 0) return 0;
  for (const auto& value : previous) {
    if (value.second) ini_->SetValue(section_, value.first, value.second->c_str());
    else ini_->Delete(section_, value.first);
  }
  return -1;
}

int ConfigCenter::Save() {
  ini_->SetLongValue(section_, "language", static_cast<long>(language_));
  ini_->SetValue(section_, "connection_mode",
                connection_mode_ == CONNECTION_MODE::DIRECT_IP ? "ip" : "id");
  ini_->SetBoolValue(section_, "enable_ip_direct", enable_ip_direct_);
  ini_->SetBoolValue(section_, "prefer_fast_lan_route", prefer_fast_lan_route_);
  ini_->SetBoolValue(section_, "discover_paired_shortcuts", DiscoverPairedShortcuts());
  ini_->SetBoolValue(section_, "show_network_overlay", show_network_overlay_);
  if (!ini_->GetValue(section_, "network_overlay_presets", nullptr)) {
    const auto presets = NetworkOverlayPresetsJson(network_overlay_presets_).dump();
    ini_->SetValue(section_, "network_overlay_presets", presets.c_str());
    ini_->SetValue(section_, "network_overlay_active_preset",
                   active_network_overlay_preset_.c_str());
  }
  ini_->SetBoolValue(section_, "silent_autostart", silent_autostart_);
  ini_->SetBoolValue(section_, "automatic_update_checks", automatic_update_checks_);
  ini_->SetLongValue(section_, "default_bitrate_mbps", default_bitrate_mbps_);
  ini_->SetLongValue(section_, "default_cursor_mode", default_cursor_mode_);
  ini_->SetBoolValue(section_, "desktop_realtime_rate_control", desktop_realtime_rate_control_.load());
  ini_->SetLongValue(section_, "video_encode_format",
                    static_cast<long>(video_encode_format_));
  ini_->SetLongValue(section_, "video_frame_rate_preference",
                    static_cast<long>(video_frame_rate_preference_.load()));
  ini_->SetLongValue(section_, "video_true_color_444",
                    static_cast<long>(video_true_color_444_.load()));
  ini_->SetLongValue(section_, "turn_mode", static_cast<long>(turn_mode_));
  ini_->SetLongValue(section_, "direct_start_bitrate_bps", direct_start_bitrate_bps_);
  ini_->SetLongValue(section_, "relay_start_bitrate_bps", relay_start_bitrate_bps_);
  ini_->SetBoolValue(section_, "disable_receiver_padding_probing",
                    disable_receiver_padding_probing_);
  ini_->SetBoolValue(section_, "enable_turn",
                    turn_mode_ != TURN_MODE::DISABLED);
  ini_->SetBoolValue(section_, "enable_srtp", true);
  ini_->SetBoolValue(section_, "enable_self_hosted", enable_self_hosted_);

  // only save when self hosted
  if (enable_self_hosted_) {
    ini_->SetValue(section_, "signal_server_host", signal_server_host_.c_str());
    ini_->SetLongValue(section_, "signal_server_port",
                      static_cast<long>(signal_server_port_));
  }

  ini_->SetBoolValue(section_, "enable_autostart", enable_autostart_);
  ini_->SetBoolValue(section_, "enable_daemon", enable_daemon_);
  ini_->SetBoolValue(section_, "enable_privacy_screen",
                    enable_privacy_screen_.load());
  ini_->SetBoolValue(section_, "privacy_local_unlock_allowed",
                    privacy_local_unlock_allowed_.load());
  ini_->SetBoolValue(section_, "privacy_black_screen", privacy_black_screen_.load());
  ini_->SetValue(section_, "privacy_cover_style",
                PrivacyCoverStyleToString(
                    static_cast<PrivacyCoverStyle>(privacy_cover_style_.load())));
  ini_->SetBoolValue(section_, "trusted_devices_only", trusted_devices_only_.load());
  ini_->SetBoolValue(section_, "save_remote_previews",
                    save_remote_previews_.load());
  ini_->SetBoolValue(section_, "pause_video_when_minimized",
                    pause_video_when_minimized_.load());
  ini_->SetLongValue(section_, "mouse_sensitivity_percent", GetMouseSensitivityPercent());
  ini_->SetBoolValue(section_, "portable_service_prompt_suppressed",
                    portable_service_prompt_suppressed_);

  ini_->SetValue(section_, "file_transfer_save_path",
                file_transfer_save_path_.c_str());

  {
    nlohmann::json allowlists = nlohmann::json::object();
    for (const auto& [device, ports] : device_port_forward_allowlist_) {
      nlohmann::json values = nlohmann::json::array();
      for (const std::uint16_t port : ports) values.push_back(port);
      allowlists[device] = std::move(values);
    }
    ini_->SetValue(section_, "device_port_forward_allowlist",
                  allowlists.dump().c_str());
    nlohmann::json rule_sets = nlohmann::json::object();
    for (const auto& [device, rules] : device_port_forward_rules_) {
      nlohmann::json entries = nlohmann::json::object();
      for (const auto& [local, remote] : rules)
        entries[std::to_string(local)] = remote;
      rule_sets[device] = std::move(entries);
    }
    ini_->SetValue(section_, "device_port_forward_rules",
                  rule_sets.dump().c_str());
  }

  SI_Error rc = CommitIni();
  if (rc < 0) {
    return -1;
  }

  return 0;
}

std::string ConfigCenter::ExportSharedHostConfig() const {
  CSimpleIniA host;
  host.SetUnicode(true);
  host.SetLongValue(section_, "shared_identity_config_version", 1);
  host.SetBoolValue(section_, "enable_self_hosted", enable_self_hosted_);
  host.SetValue(section_, "signal_server_host", signal_server_host_.c_str());
  host.SetLongValue(section_, "signal_server_port", signal_server_port_);
  host.SetLongValue(section_, "turn_mode", static_cast<long>(turn_mode_));
  host.SetLongValue(section_, "direct_start_bitrate_bps", direct_start_bitrate_bps_);
  host.SetLongValue(section_, "relay_start_bitrate_bps", relay_start_bitrate_bps_);
  host.SetBoolValue(section_, "disable_receiver_padding_probing",
                    disable_receiver_padding_probing_);
  const bool realtime_rc = desktop_realtime_rate_control_.load();
  host.SetBoolValue(section_, "desktop_realtime_rate_control", realtime_rc);
  // Older persistent hosts still read the NVIDIA-only spelling.
  host.SetBoolValue(section_, "nvenc_single_pass", realtime_rc);
  host.SetLongValue(section_, "video_encode_format", static_cast<long>(video_encode_format_));
  host.SetBoolValue(section_, "trusted_devices_only", trusted_devices_only_.load());
  host.SetBoolValue(section_, "enable_privacy_screen", false);
  host.SetBoolValue(section_, "save_remote_previews", false);
  host.SetBoolValue(section_, "enable_ip_direct", false);
  std::string contents;
  host.Save(contents);
  return contents;
}

int ConfigCenter::ApplySharedHostConfig(const std::string& contents) {
  CSimpleIniA host;
  host.SetUnicode(true);
  if (host.LoadData(contents.c_str(), contents.size()) < 0 ||
      host.GetLongValue(section_, "shared_identity_config_version", 0) != 1) return -1;
  const bool self_hosted = host.GetBoolValue(section_, "enable_self_hosted", false);
  const std::string server = host.GetValue(section_, "signal_server_host", "");
  const long port = host.GetLongValue(section_, "signal_server_port", 0);
  const long turn = host.GetLongValue(section_, "turn_mode", static_cast<long>(turn_mode_));
  const bool realtime_rc = host.GetBoolValue(section_, "desktop_realtime_rate_control",
      host.GetBoolValue(section_, "nvenc_single_pass", desktop_realtime_rate_control_.load()));
  const long codec = host.GetLongValue(section_, "video_encode_format", static_cast<long>(video_encode_format_));
  const int direct_bps = ReadStartingBitrate(
      host, section_, "direct_start_bitrate_bps", kDefaultDirectStartBitrateBps);
  const int relay_bps = ReadStartingBitrate(
      host, section_, "relay_start_bitrate_bps", kDefaultRelayStartBitrateBps);
  const bool disable_receiver_padding_probing = host.GetBoolValue(
      section_, "disable_receiver_padding_probing",
      kDefaultDisableReceiverPaddingProbing);
  const bool trusted = host.GetBoolValue(section_, "trusted_devices_only", false);
  MiniRtcSignalServerAddress address{};
  if (!IsValidTurnModeValue(turn) || codec < 0 || codec > static_cast<long>(VIDEO_ENCODE_FORMAT::H265) ||
      (self_hosted && (port < 1 || port > 65535 ||
       MiniRtcParseSignalServerAddress(server.data(), server.size(), &address) != 0))) return -1;
  if (StoreValues({{"enable_self_hosted", self_hosted ? "true" : "false"},
                   {"signal_server_host", server}, {"signal_server_port", std::to_string(port)},
                   {"turn_mode", std::to_string(turn)}, {"video_encode_format", std::to_string(codec)},
                   {"desktop_realtime_rate_control", realtime_rc ? "true" : "false"},
                   {"direct_start_bitrate_bps", std::to_string(direct_bps)},
                   {"relay_start_bitrate_bps", std::to_string(relay_bps)},
                   {"disable_receiver_padding_probing",
                    disable_receiver_padding_probing ? "true" : "false"},
                   {"trusted_devices_only", trusted ? "true" : "false"}}) != 0) return -1;
  enable_self_hosted_ = self_hosted;
  signal_server_host_ = server;
  signal_server_port_ = static_cast<int>(port);
  turn_mode_ = static_cast<TURN_MODE>(turn);
  direct_start_bitrate_bps_ = direct_bps;
  relay_start_bitrate_bps_ = relay_bps;
  disable_receiver_padding_probing_ = disable_receiver_padding_probing;
  desktop_realtime_rate_control_.store(realtime_rc);
  video_encode_format_ = static_cast<VIDEO_ENCODE_FORMAT>(codec);
  trusted_devices_only_.store(trusted);
  return 0;
}

// setters

int ConfigCenter::SetLanguage(LANGUAGE language) {
  const int value = static_cast<int>(language);
  if (value < 0 || value > static_cast<int>(LANGUAGE::SYSTEM) || StoreValues({{"language", std::to_string(value)}}) != 0) return -1;
  language_ = language;
  return 0;
}

int ConfigCenter::SetAutomaticUpdateChecks(bool enabled) {
  if (enabled == automatic_update_checks_) return 0;
  if (StoreValues({{"automatic_update_checks", enabled ? "true" : "false"}}) != 0)
    return -1;
  automatic_update_checks_ = enabled;
  return 0;
}

void ConfigCenter::RecordUpdateCheckMinute(long minute) {
  if (last_update_check_minute_ != minute &&
      StoreValues({{"last_update_check_minute", std::to_string(minute)}}) == 0)
    last_update_check_minute_ = minute;
}

int ConfigCenter::SetConnectionMode(CONNECTION_MODE mode) {
  if (mode != CONNECTION_MODE::DEVICE_ID && mode != CONNECTION_MODE::DIRECT_IP) {
    return -1;
  }
  if (mode == CONNECTION_MODE::DIRECT_IP && !enable_ip_direct_) return -1;
  if (mode == connection_mode_) return 0;
  if (StoreValues({{"connection_mode",
                    mode == CONNECTION_MODE::DIRECT_IP ? "ip" : "id"}}) != 0) {
    return -1;
  }
  connection_mode_ = mode;
  return 0;
}

int ConfigCenter::SetIpDirectEnabled(bool enabled) {
  if (enabled == enable_ip_direct_) return 0;
  const auto mode = enabled ? connection_mode_ : CONNECTION_MODE::DEVICE_ID;
  // Persist availability and the fallback mode together, so a failed save
  // leaves both the current runtime and the next launch unchanged.
  if (StoreValues({{"enable_ip_direct", enabled ? "true" : "false"},
                   {"connection_mode", mode == CONNECTION_MODE::DIRECT_IP
                                           ? "ip" : "id"}}) != 0)
    return -1;
  enable_ip_direct_ = enabled;
  connection_mode_ = mode;
  return 0;
}

int ConfigCenter::SetDesktopRealtimeRateControl(bool enabled) {
  if (desktop_realtime_rate_control_.load() == enabled) return 0;
  if (StoreValues({{"desktop_realtime_rate_control", enabled ? "true" : "false"}}) != 0) return -1;
  desktop_realtime_rate_control_.store(enabled);
  return 0;
}

ConfigCenter::DesktopPreferences ConfigCenter::GetDesktopPreferences() const {
  return {prefer_fast_lan_route_, DiscoverPairedShortcuts(), show_network_overlay_,
          silent_autostart_, video_gap_compensation_, turn_mode_,
          default_bitrate_mbps_, default_cursor_mode_};
}

int ConfigCenter::SetDesktopPreferences(const DesktopPreferences& p) {
  if (!IsValidTurnModeValue(static_cast<long>(p.turn_mode)) || p.default_cursor_mode < 0 ||
      p.default_cursor_mode > 2 || p.default_bitrate_mbps < 0 || p.default_bitrate_mbps > 100)
    return -1;
  if (p.prefer_fast_lan_route == prefer_fast_lan_route_ &&
      p.discover_paired_shortcuts == DiscoverPairedShortcuts() &&
      p.show_network_overlay == show_network_overlay_ && p.silent_autostart == silent_autostart_ &&
      p.gap_compensation == video_gap_compensation_ && p.turn_mode == turn_mode_ &&
      p.default_bitrate_mbps == default_bitrate_mbps_ && p.default_cursor_mode == default_cursor_mode_)
    return 0;
  const auto boolean = [](bool value) { return value ? "true" : "false"; };
  if (StoreValues({{"prefer_fast_lan_route", boolean(p.prefer_fast_lan_route)},
                   {"discover_paired_shortcuts", boolean(p.discover_paired_shortcuts)},
                   {"show_network_overlay", boolean(p.show_network_overlay)},
                   {"silent_autostart", boolean(p.silent_autostart)},
                   {"video_gap_compensation", boolean(p.gap_compensation)},
                   {"turn_mode", std::to_string(static_cast<int>(p.turn_mode))},
                   {"enable_turn", boolean(p.turn_mode != TURN_MODE::DISABLED)},
                   {"default_bitrate_mbps", std::to_string(p.default_bitrate_mbps)},
                   {"default_cursor_mode", std::to_string(p.default_cursor_mode)}}) != 0) return -1;
  prefer_fast_lan_route_ = p.prefer_fast_lan_route;
  discover_paired_shortcuts_.store(p.discover_paired_shortcuts);
  show_network_overlay_ = p.show_network_overlay;
  silent_autostart_ = p.silent_autostart;
  video_gap_compensation_ = p.gap_compensation;
  turn_mode_ = p.turn_mode;
  default_bitrate_mbps_ = p.default_bitrate_mbps;
  default_cursor_mode_ = p.default_cursor_mode;
  return 0;
}

int ConfigCenter::SetShowNetworkOverlay(bool visible) {
  if (show_network_overlay_ == visible) return 0;
  if (StoreValues({{"show_network_overlay", visible ? "true" : "false"}}) != 0)
    return -1;
  show_network_overlay_ = visible;
  return 0;
}

int ConfigCenter::SetVideoGapCompensation(bool enabled) {
  if (video_gap_compensation_ == enabled) return 0;
  if (StoreValues({{"video_gap_compensation", enabled ? "true" : "false"}}) != 0) return -1;
  video_gap_compensation_ = enabled;
  return 0;
}

int ConfigCenter::SetVideoEncodeFormat(VIDEO_ENCODE_FORMAT format) {
  if (format > VIDEO_ENCODE_FORMAT::H265) return -1;
  if (StoreValues({{"video_encode_format", std::to_string(static_cast<int>(format))}}) != 0) return -1;
  video_encode_format_ = format;
  return 0;
}

int ConfigCenter::SetVideoFrameRatePreference(int frame_rate) {
  if (!IsValidVideoFrameRate(frame_rate)) return -1;
  if (StoreValues({{"video_frame_rate_preference", std::to_string(frame_rate)}}) != 0) return -1;
  video_frame_rate_preference_ = frame_rate;
  return 0;
}

int ConfigCenter::SetVideoTrueColor444(bool enabled) {
  const int value = enabled ? 1 : 0;
  if (video_true_color_444_.load() == value) return 0;
  if (StoreValues({{"video_true_color_444", std::to_string(value)}}) != 0) return -1;
  video_true_color_444_.store(value);
  return 0;
}

int ConfigCenter::SetTurnMode(TURN_MODE mode) {
  if (!IsValidTurnModeValue(static_cast<long>(mode))) return -1;
  if (StoreValues({{"turn_mode", std::to_string(static_cast<int>(mode))},
                   {"enable_turn", mode == TURN_MODE::DISABLED ? "false" : "true"}}) != 0) return -1;
  turn_mode_ = mode;
  return 0;
}

int ConfigCenter::SetForceRelay(bool force_relay) {
  if (force_relay == IsForceRelay()) return 0;
  if (!force_relay) {
    return SetTurnMode(TURN_MODE::AUTO_UDP_TCP);
  }
  // Use TURN/UDP by default, preserving an explicitly configured TCP relay.
  return SetTurnMode(turn_mode_ == TURN_MODE::FORCE_TCP ? TURN_MODE::FORCE_TCP
                                                     : TURN_MODE::FORCE_UDP);
}

int ConfigCenter::SetServerHost(const std::string& host) {
  MiniRtcSignalServerAddress address{};
  if (MiniRtcParseSignalServerAddress(host.data(), host.size(), &address) != 0) return -1;
  if (address.port) return SetServerEndpoint(host, address.port);
  const auto normalized = std::string(address.host) + address.target;
  if (StoreValues({{"signal_server_host", normalized}}) != 0) return -1;
  signal_server_host_ = normalized;
  return 0;
}

int ConfigCenter::SetServerEndpoint(const std::string& host, int port) {
  MiniRtcSignalServerAddress address{};
  if (MiniRtcParseSignalServerAddress(host.data(), host.size(), &address) != 0) return -1;
  if (address.port) port = address.port;
  if (port < 1 || port > 65535) return -1;
  const auto normalized = std::string(address.host) + address.target;
  if (StoreValues({{"signal_server_host", normalized},
                   {"signal_server_port", std::to_string(port)}}) != 0) return -1;
  signal_server_host_ = normalized;
  signal_server_port_ = port;
  return 0;
}

int ConfigCenter::SetServerPort(int port) {
  if (port < 1 || port > 65535 || StoreValues({{"signal_server_port", std::to_string(port)}}) != 0) return -1;
  signal_server_port_ = port;
  return 0;
}

int ConfigCenter::SetSelfHosted(bool enabled) {
  if (enabled && (signal_server_host_.empty() || signal_server_port_ < 1 || signal_server_port_ > 65535)) return -1;
  if (StoreValues({{"enable_self_hosted", enabled ? "true" : "false"}}) != 0) return -1;
  enable_self_hosted_ = enabled;
  return 0;
}

#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
namespace {
bool LegacyAutostartEnabled(const CSimpleIniA& ini) {
  return ini.GetBoolValue("Settings", "enable_autostart", false) &&
         !ini.GetBoolValue("Settings", "autostart_tray_migrated", false);
}

bool MigrateLoginEntry(bool restore_missing) {
  return platform::MigrateLegacyAutostart(platform::kMachineAppName) &&
         (!restore_missing || IsAutostartEnabled(platform::kMachineAppName) ||
          EnableAutostart(platform::kMachineAppName));
}
}  // namespace

bool ConfigCenter::MigrateAutostart() {
  const bool restore = LegacyAutostartEnabled(*ini_);
  if (!MigrateLoginEntry(restore)) return false;
  // Record success once, so later removals in the system startup manager stick.
  return !restore || StoreValues({{"autostart_tray_migrated", "true"}}) == 0;
}

bool ConfigCenter::MigrateAutostartWhileRunning(const std::string& config_path) {
  // The older running client owns config.ini. Update the system entry now and
  // let the next client holding the lease record completion.
  CSimpleIniA ini;
  ini.SetUnicode(true);
  return ini.LoadFile(config_path.c_str()) >= 0 && MigrateLoginEntry(LegacyAutostartEnabled(ini));
}
#endif

int ConfigCenter::SetAutostart(bool enabled) {
#ifdef _WIN32
  // The installed Release arms the machine service; portable and Debug builds
  // only register an ordinary per-user login entry and must never start,
  // install or reconfigure the service from a settings save. Registration
  // determines success; INI only mirrors the last applied preference.
  if (!SupportsServiceAutostart()) {
    const bool previous = IsAutostartEnabled(platform::kMachineAppName);
    // An entry written before login launches were marked must be upgraded, or
    // the saved hide-at-login preference cannot apply to it.
    if (enabled && previous &&
        !platform::MigrateLegacyAutostart(platform::kMachineAppName)) {
      LOG_ERROR("Failed to migrate the per-user autostart entry");
      return -1;
    }
    if (enabled != previous &&
        !(enabled ? EnableAutostart(platform::kMachineAppName)
                  : DisableAutostart(platform::kMachineAppName))) {
      LOG_ERROR("Cannot configure per-user autostart");
      return -1;
    }
  } else if (!ServiceAutostartMatches(enabled)) {
    std::string error;
    if (!SetServiceAutostart(enabled, error)) {
      LOG_ERROR("Cannot configure autostart: {}", error);
      return -1;
    }
  }
  enable_autostart_ = enabled;
  ini_->SetBoolValue(section_, "enable_autostart", enabled);
  // Keep both in-memory copies even if the file is temporarily unwritable,
  // so a later settings save can persist them. Never roll back the service.
  CommitIni(true);
  return 0;
#else
  const bool previous = IsAutostartEnabled(platform::kMachineAppName);
  const auto configure = [](bool value) {
    return value ? EnableAutostart(platform::kMachineAppName)
                 : DisableAutostart(platform::kMachineAppName);
  };
#if defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  if (enabled && previous &&
      !platform::MigrateLegacyAutostart(platform::kMachineAppName)) {
    LOG_ERROR("Failed to migrate the existing autostart entry");
    return -1;
  }
#endif
  if (enabled != previous && !configure(enabled)) {
    LOG_ERROR("Cannot configure autostart");
    return -1;
  }
  if (StoreValues({{"enable_autostart", enabled ? "true" : "false"},
                   {"autostart_tray_migrated", "true"}}) != 0) {
    if (enabled != previous && !configure(previous))
      LOG_ERROR("Cannot restore autostart");
    return -1;
  }
  enable_autostart_ = enabled;
  return 0;
#endif
}

int ConfigCenter::SetDaemon(bool enabled) {
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  const bool previous = enable_daemon_;
#endif
  if (StoreValues({{"enable_daemon", enabled ? "true" : "false"}}) != 0) return -1;
  enable_daemon_ = enabled;
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  std::string error;
#ifdef _WIN32
  auto& daemon = platform::WindowsRuntimeDaemon::Instance();
#elif defined(__APPLE__)
  auto& daemon = platform::MacRuntimeDaemon::Instance();
#else
  auto& daemon = platform::LinuxRuntimeDaemon::Instance();
#endif
  if (!daemon.SetEnabled(enabled, error)) {
    LOG_ERROR("Cannot apply daemon setting: {}", error);
    if (StoreValues({{"enable_daemon", previous ? "true" : "false"}}) == 0) {
      enable_daemon_ = previous;
    } else {
      LOG_ERROR("Cannot restore daemon preference after startup failure");
    }
    return -1;
  }
#endif
  return 0;
}

int ConfigCenter::SetPrivacyScreen(bool enable_privacy_screen) {
  const bool previous = enable_privacy_screen_.load();
  if (previous == enable_privacy_screen) return 0;
  ini_->SetBoolValue(section_, "enable_privacy_screen", enable_privacy_screen);
  if (CommitIni() < 0) {
    ini_->SetBoolValue(section_, "enable_privacy_screen", previous);
    LOG_ERROR("Failed to save automatic privacy screen preference");
    return -1;
  }
  // RTC callbacks read only the value committed by the settings thread.
  enable_privacy_screen_.store(enable_privacy_screen);
  LOG_INFO("Privacy screen on incoming connection: {}", enable_privacy_screen);
  return 0;
}

int ConfigCenter::SetPrivacyLocalUnlock(bool allowed) {
  if (privacy_local_unlock_allowed_.load() == allowed) return 0;
  if (StoreValues({{"privacy_local_unlock_allowed", allowed ? "true" : "false"}}) != 0)
    return -1;
  privacy_local_unlock_allowed_.store(allowed);
  return 0;
}

bool ConfigCenter::IsPrivacyLocalUnlockAllowed() const {
  return privacy_local_unlock_allowed_.load();
}

int ConfigCenter::SetPrivacyBlackScreen(bool enabled) {
  if (privacy_black_screen_.load() == enabled) return 0;
  const PrivacyCoverStyle style = enabled ? PrivacyCoverStyle::kBlack
                                          : PrivacyCoverStyle::kBranded;
  if (StoreValues({{"privacy_black_screen", enabled ? "true" : "false"},
                   {"privacy_cover_style", PrivacyCoverStyleToString(style)}}) != 0)
    return -1;
  privacy_black_screen_.store(enabled);
  // The legacy toggle only ever moves between branded and black; a wallpaper
  // pick is exclusively owned by SetPrivacyCoverStyle.
  privacy_cover_style_.store(static_cast<int>(style));
  return 0;
}

int ConfigCenter::SetPrivacyCoverStyle(int style) {
  if (!PrivacyCoverStyleValid(style)) return -1;
  if (privacy_cover_style_.load() == style) return 0;
  const auto value = static_cast<PrivacyCoverStyle>(style);
  const bool black = value == PrivacyCoverStyle::kBlack;
  if (StoreValues({{"privacy_cover_style", PrivacyCoverStyleToString(value)},
                   {"privacy_black_screen", black ? "true" : "false"}}) != 0)
    return -1;
  privacy_cover_style_.store(style);
  privacy_black_screen_.store(black);
  LOG_INFO("Privacy cover style: {}", PrivacyCoverStyleToString(value));
  return 0;
}

int ConfigCenter::SetTrustedDevicesOnly(bool enabled) {
  if (StoreValues({{"trusted_devices_only", enabled ? "true" : "false"}}) != 0) return -1;
  trusted_devices_only_.store(enabled);
  return 0;
}
bool ConfigCenter::IsTrustedDevicesOnly() const { return trusted_devices_only_.load(); }

int ConfigCenter::SetSaveRemotePreviews(bool enabled) {
  if (StoreValues({{"save_remote_previews", enabled ? "true" : "false"}}) != 0) {
    return -1;
  }
  save_remote_previews_.store(enabled);
  return 0;
}

bool ConfigCenter::IsSaveRemotePreviews() const {
  return save_remote_previews_.load();
}

int ConfigCenter::SetPauseVideoWhenMinimized(bool enabled) {
  if (StoreValues({{"pause_video_when_minimized", enabled ? "true" : "false"}}) != 0) {
    return -1;
  }
  pause_video_when_minimized_.store(enabled);
  return 0;
}

bool ConfigCenter::IsPauseVideoWhenMinimized() const {
  return pause_video_when_minimized_.load();
}

int ConfigCenter::GetWheelSensitivityPercent(const std::string& device) const {
  const auto found = device_wheel_sensitivity_.find(device);
  return found == device_wheel_sensitivity_.end() ? legacy_wheel_sensitivity_percent_
                                                 : found->second;
}

int ConfigCenter::SetInputSensitivity(const std::string& device,
                                     int mouse_percent, int wheel_percent) {
  if (device.empty() || !IsValidInputSensitivity(mouse_percent) ||
      !IsValidInputSensitivity(wheel_percent)) return -1;

  const auto mouse = std::make_pair("mouse_sensitivity_percent", std::to_string(mouse_percent));
  if (wheel_percent != GetWheelSensitivityPercent(device)) {
    auto devices = device_wheel_sensitivity_;
    devices[device] = wheel_percent;
    if (StoreValues({mouse, {"device_wheel_sensitivity", nlohmann::json(devices).dump()}}) != 0)
      return -1;
    device_wheel_sensitivity_ = std::move(devices);
  } else if (mouse_percent != GetMouseSensitivityPercent() && StoreValues({mouse}) != 0) {
    return -1;
  }
  mouse_sensitivity_percent_.store(mouse_percent);
  return 0;
}

int ConfigCenter::GetKeyboardShortcutMode(const std::string& device) const {
  const auto found = device_keyboard_shortcut_mode_.find(device);
  return found == device_keyboard_shortcut_mode_.end() ? 0 : found->second;
}

bool ConfigCenter::IsCtrlCommandSwapEnabled(const std::string& device) const {
  const auto found = device_ctrl_cmd_swap_.find(device);
  return found != device_ctrl_cmd_swap_.end() && found->second == 1;
}

int ConfigCenter::SetCtrlCommandSwapEnabled(const std::string& device,
                                            bool enabled) {
  if (device.empty()) return -1;
  if (enabled == IsCtrlCommandSwapEnabled(device)) return 0;
  auto devices = device_ctrl_cmd_swap_;
  devices[device] = enabled ? 1 : 0;
  if (StoreValues({{"device_ctrl_cmd_swap", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_ctrl_cmd_swap_ = std::move(devices);
  return 0;
}

int ConfigCenter::SetKeyboardShortcutMode(const std::string& device, int mode) {
  if (device.empty() || mode < 0 || mode > 1) return -1;
  if (mode == GetKeyboardShortcutMode(device)) return 0;
  auto devices = device_keyboard_shortcut_mode_;
  devices[device] = mode;
  if (StoreValues({{"device_keyboard_shortcut_mode", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_keyboard_shortcut_mode_ = std::move(devices);
  return 0;
}

int ConfigCenter::GetVideoBitrateCapBps(const std::string& device) const {
  const auto found = device_video_bitrate_cap_bps_.find(device);
  return found == device_video_bitrate_cap_bps_.end() ? default_bitrate_mbps_ * 1'000'000 : found->second;
}

int ConfigCenter::GetDeviceCursorMode(const std::string& device) const {
  const auto found = device_cursor_mode_.find(device);
  return found == device_cursor_mode_.end() ? default_cursor_mode_ : found->second;
}

int ConfigCenter::SetDeviceCursorMode(const std::string& device, int mode) {
  if (device.empty() || mode < 0 || mode > 2) return -1;
  const auto existing = device_cursor_mode_.find(device);
  if (existing != device_cursor_mode_.end() && existing->second == mode) return 0;
  auto modes = device_cursor_mode_;
  modes[device] = mode;
  if (StoreValues({{"device_cursor_mode", nlohmann::json(modes).dump()}}) != 0)
    return -1;
  device_cursor_mode_ = std::move(modes);
  return 0;
}

int ConfigCenter::SetVideoBitrateCapBps(const std::string& device, int bps) {
  // Allow 0 (Auto) or any integer Mbps ceiling in [1, 100] Mbps so user-edited
  // tiers persist cleanly alongside the built-in defaults.
  if (device.empty() || bps < 0 || bps > 100'000'000) return -1;
  if (bps != 0 && (bps < 1'000'000 || (bps % 1'000'000) != 0)) return -1;
  const auto existing = device_video_bitrate_cap_bps_.find(device);
  if (existing != device_video_bitrate_cap_bps_.end() && existing->second == bps) return 0;
  auto devices = device_video_bitrate_cap_bps_;
  devices[device] = bps;
  if (StoreValues({{"device_video_bitrate_cap_bps", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_video_bitrate_cap_bps_ = std::move(devices);
  return 0;
}

std::vector<ConfigCenter::BitrateTierConfig> ConfigCenter::GetBitrateTiers() const {
  if (!bitrate_tiers_.empty()) return bitrate_tiers_;
  return {
      {"自动（原画）", 0},
      {"原画", 30},
      {"超清", 14},
      {"高清", 8},
  };
}

int ConfigCenter::SetBitrateTiers(const std::vector<BitrateTierConfig>& tiers) {
  if (tiers.empty() || tiers.size() > 12) return -1;
  std::vector<BitrateTierConfig> normalized;
  normalized.reserve(tiers.size());
  bool has_auto = false;
  for (const auto& t : tiers) {
    if (t.mbps < 0 || t.mbps > 100) return -1;
    if (t.mbps == 0) {
      if (has_auto) continue;
      has_auto = true;
      normalized.push_back({t.name.empty() ? "自动（原画）" : t.name, 0});
    } else {
      normalized.push_back({t.name.empty() ? "自定义" : t.name, t.mbps});
    }
  }
  if (!has_auto) {
    normalized.insert(normalized.begin(), {"自动（原画）", 0});
  }
  nlohmann::json payload = nlohmann::json::array();
  for (const auto& t : normalized) {
    payload.push_back({{"name", t.name}, {"mbps", t.mbps}});
  }
  if (StoreValues({{"video_bitrate_tiers", payload.dump()}}) != 0) return -1;
  bitrate_tiers_ = std::move(normalized);
  return 0;
}

std::string ConfigCenter::NormalizeNetworkOverlayPresetName(
    const std::string& name) {
  std::string normalized = TrimAsciiWhitespace(name);
  if (normalized.empty() ||
      normalized.size() > kMaxNetworkOverlayPresetNameBytes)
    return {};
  for (const unsigned char c : normalized) {
    // Names are user-visible single-line labels; reject control characters
    // (including embedded newlines) but keep arbitrary UTF-8 bytes.
    if (c < 0x20 || c == 0x7f) return {};
  }
  return normalized;
}

ConfigCenter::NetworkOverlayConfig ConfigCenter::GetNetworkOverlayConfig() const {
  return network_overlay_config_;
}

std::vector<ConfigCenter::NetworkOverlayPreset>
ConfigCenter::GetNetworkOverlayPresets() const {
  return network_overlay_presets_;
}

std::string ConfigCenter::GetActiveNetworkOverlayPreset() const {
  return active_network_overlay_preset_;
}

int ConfigCenter::SetNetworkOverlayConfig(const NetworkOverlayConfig& config) {
  const NetworkOverlayConfig clamped = ClampNetworkOverlayConfig(config);
  bool clear_active = false;
  if (!active_network_overlay_preset_.empty()) {
    const auto active = std::find_if(
        network_overlay_presets_.begin(), network_overlay_presets_.end(),
        [this](const auto& preset) {
          return preset.name == active_network_overlay_preset_;
        });
    // The marker means "this preset is the effective layout". A direct
    // stream-editor change makes the layout custom, so it is cleared rather
    // than leaving a preset falsely highlighted.
    clear_active = active == network_overlay_presets_.end() ||
                   !(active->config == clamped);
  }
  if (clamped == network_overlay_config_ && !clear_active) return 0;
  const auto payload = NetworkOverlayConfigJson(clamped).dump();
  const int stored = clear_active
      ? StoreValues({{"network_overlay_config", payload},
                     {"network_overlay_active_preset", ""}})
      : StoreValues({{"network_overlay_config", payload}});
  if (stored != 0) return -1;
  network_overlay_config_ = clamped;
  if (clear_active) active_network_overlay_preset_.clear();
  return 0;
}

int ConfigCenter::SetNetworkOverlayPresetState(
    const std::vector<NetworkOverlayPreset>& presets,
    const std::string& active_name) {
  std::vector<NetworkOverlayPreset> normalized;
  normalized.reserve(std::min(presets.size(), kMaxNetworkOverlayPresets));
  for (const auto& preset : presets) {
    if (normalized.size() >= kMaxNetworkOverlayPresets) return -1;
    auto name = NormalizeNetworkOverlayPresetName(preset.name);
    if (name.empty() || HasNetworkOverlayPresetName(normalized, name)) return -1;
    normalized.push_back({std::move(name), ClampNetworkOverlayConfig(preset.config)});
  }
  std::string active = NormalizeNetworkOverlayPresetName(active_name);
  if (normalized.empty()) {
    // Never persist an empty picker: keep one meaningful default captured
    // from the layout the user is currently seeing.
    normalized.push_back({kDefaultNetworkOverlayPresetName, network_overlay_config_});
    active = kDefaultNetworkOverlayPresetName;
  } else if (!active.empty() && !HasNetworkOverlayPresetName(normalized, active)) {
    return -1;
  }
  NetworkOverlayConfig effective = network_overlay_config_;
  if (!active.empty()) {
    const auto preset = std::find_if(
        normalized.begin(), normalized.end(),
        [&active](const auto& entry) { return entry.name == active; });
    effective = preset->config;
  }
  if (normalized == network_overlay_presets_ &&
      active == active_network_overlay_preset_ &&
      effective == network_overlay_config_)
    return 0;
  const auto presets_payload = NetworkOverlayPresetsJson(normalized).dump();
  const int stored = active.empty()
      ? StoreValues({{"network_overlay_presets", presets_payload},
                     {"network_overlay_active_preset", ""}})
      : StoreValues({{"network_overlay_presets", presets_payload},
                     {"network_overlay_active_preset", active},
                     {"network_overlay_config",
                      NetworkOverlayConfigJson(effective).dump()}});
  if (stored != 0) return -1;
  network_overlay_presets_ = std::move(normalized);
  active_network_overlay_preset_ = std::move(active);
  network_overlay_config_ = effective;
  return 0;
}

std::optional<ConfigCenter::StreamWindowSize> ConfigCenter::GetStreamWindowSize(
    const std::string& device) const {
  const auto& sizes = ini_->stream_window_sizes;
  const auto it = sizes.find(device);
  if (it == sizes.end() || !it->is_array() || it->size() != 2 ||
      !(*it)[0].is_number_integer() || !(*it)[1].is_number_integer())
    return std::nullopt;
  const auto width = (*it)[0].get<std::int64_t>();
  const auto height = (*it)[1].get<std::int64_t>();
  if (!ValidStreamWindowSize(width, height)) return std::nullopt;
  return StreamWindowSize{static_cast<int>(width), static_cast<int>(height)};
}

int ConfigCenter::SetStreamWindowSize(const std::string& device, StreamWindowSize size) {
  if (device.empty() || !ValidStreamWindowSize(size.width, size.height)) return -1;
  if (GetStreamWindowSize(device) == size) return 0;
  auto sizes = ini_->stream_window_sizes;
  sizes[device] = {size.width, size.height};
  if (StoreValues({{"device_stream_window_sizes", sizes.dump()}}) != 0) return -1;
  ini_->stream_window_sizes = std::move(sizes);
  return 0;
}

int ConfigCenter::SetPortableServicePromptSuppressed(bool suppressed) {
  portable_service_prompt_suppressed_ = suppressed;
  ini_->SetBoolValue(section_, "portable_service_prompt_suppressed",
                    portable_service_prompt_suppressed_);
  SI_Error rc = CommitIni();
  if (rc < 0) {
    return -1;
  }

  return 0;
}

// getters

ConfigCenter::LANGUAGE ConfigCenter::GetLanguage() const { return language_; }

ConfigCenter::CONNECTION_MODE ConfigCenter::GetConnectionMode() const {
  return connection_mode_;
}

bool ConfigCenter::IsIpDirectEnabled() const { return enable_ip_direct_; }

ConfigCenter::VIDEO_ENCODE_FORMAT ConfigCenter::GetVideoEncodeFormat() const {
  return video_encode_format_;
}

ConfigCenter::TURN_MODE ConfigCenter::GetTurnMode() const {
  return turn_mode_;
}

int ConfigCenter::GetDirectStartBitrateBps() const {
  return direct_start_bitrate_bps_;
}

int ConfigCenter::GetRelayStartBitrateBps() const {
  return relay_start_bitrate_bps_;
}

bool ConfigCenter::IsReceiverPaddingProbingDisabled() const {
  return disable_receiver_padding_probing_;
}

bool ConfigCenter::IsForceRelay() const {
  return turn_mode_ == TURN_MODE::FORCE_UDP || turn_mode_ == TURN_MODE::FORCE_TCP;
}

bool ConfigCenter::IsEnableSrtp() const { return true; }

std::string ConfigCenter::GetSignalServerHost() const {
  return signal_server_host_;
}

int ConfigCenter::GetSignalServerPort() const { return signal_server_port_; }

std::string ConfigCenter::GetDefaultServerHost() const {
  return signal_server_host_default_;
}

int ConfigCenter::GetDefaultSignalServerPort() const {
  return server_port_default_;
}

bool ConfigCenter::IsSelfHosted() const { return enable_self_hosted_; }

bool ConfigCenter::IsEnableAutostart() const {
#ifdef _WIN32
  // The installed Release reports the machine service registration. Portable
  // and Debug builds have only the per-user login entry, which Windows startup
  // settings or the user can remove independently of config.ini.
  return SupportsServiceAutostart()
             ? IsServiceAutostartEnabled()
             : IsAutostartEnabled(platform::kMachineAppName);
#elif defined(__linux__) && !defined(__OHOS__)
  // Uninstalling or desktop startup settings can remove the registration while
  // leaving config.ini intact. Report the actual entry, not the saved intent.
  return IsAutostartEnabled(platform::kMachineAppName);
#else
  return enable_autostart_;
#endif
}

bool ConfigCenter::IsEnableDaemon() const { return enable_daemon_; }

bool ConfigCenter::IsEnablePrivacyScreen() const {
  return enable_privacy_screen_.load();
}

bool ConfigCenter::IsPortableServicePromptSuppressed() const {
  return portable_service_prompt_suppressed_;
}

int ConfigCenter::SetFileTransferSavePath(const std::string& path) {
  if (path.size() >= 512 || std::any_of(path.begin(), path.end(), [](unsigned char c) { return c < 32 || c == 127; })) return -1;
  std::lock_guard<std::mutex> lock(file_path_mutex_);
  if (StoreValues({{"file_transfer_save_path", path}}) != 0) return -1;
  file_transfer_save_path_ = path;
  return 0;
}

std::string ConfigCenter::GetFileTransferSavePath() const {
  std::lock_guard<std::mutex> lock(file_path_mutex_);
  return file_transfer_save_path_;
}
std::set<std::uint16_t> ConfigCenter::GetPortForwardAllowlist(
    const std::string& device) const {
  const auto found = device_port_forward_allowlist_.find(device);
  return found == device_port_forward_allowlist_.end()
             ? std::set<std::uint16_t>{}
             : found->second;
}

int ConfigCenter::SetPortForwardAllowlist(
    const std::string& device, const std::set<std::uint16_t>& ports) {
  if (device.empty()) return -1;
  for (const std::uint16_t port : ports)
    if (!port) return -1;
  auto updated = device_port_forward_allowlist_;
  if (ports.empty()) updated.erase(device);
  else updated[device] = ports;
  nlohmann::json json = nlohmann::json::object();
  for (const auto& [id, saved] : updated) {
    nlohmann::json values = nlohmann::json::array();
    for (const std::uint16_t port : saved) values.push_back(port);
    json[id] = std::move(values);
  }
  if (StoreValues({{"device_port_forward_allowlist", json.dump()}}) != 0)
    return -1;
  device_port_forward_allowlist_ = std::move(updated);
  return 0;
}

std::map<std::uint16_t, std::uint16_t> ConfigCenter::GetPortForwardRules(
    const std::string& device) const {
  const auto found = device_port_forward_rules_.find(device);
  return found == device_port_forward_rules_.end()
             ? std::map<std::uint16_t, std::uint16_t>{}
             : found->second;
}

int ConfigCenter::SetPortForwardRules(
    const std::string& device,
    const std::map<std::uint16_t, std::uint16_t>& rules) {
  if (device.empty()) return -1;
  for (const auto& [local, remote] : rules)
    if (!local || !remote) return -1;
  auto updated = device_port_forward_rules_;
  if (rules.empty()) updated.erase(device);
  else updated[device] = rules;
  nlohmann::json json = nlohmann::json::object();
  for (const auto& [id, saved] : updated) {
    nlohmann::json entries = nlohmann::json::object();
    for (const auto& [local, remote] : saved)
      entries[std::to_string(local)] = remote;
    json[id] = std::move(entries);
  }
  if (StoreValues({{"device_port_forward_rules", json.dump()}}) != 0)
    return -1;
  device_port_forward_rules_ = std::move(updated);
  return 0;
}

}  // namespace crossdesk

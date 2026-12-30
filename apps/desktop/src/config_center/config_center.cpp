#include "config_center.h"

#include <display_resolution_preferences.h>
#include <video_frame_rate.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <vector>

#include "SimpleIni.h"
#include "autostart.h"
#include "gui/features/gallery/gallery_stream_settings.h"
#include "portable_preferences.h"
#include "preference_files.h"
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
  nlohmann::json recent_aliases = nlohmann::json::object();
  nlohmann::json foreground_shortcuts = nlohmann::json::object();
};

namespace {

using portable_preferences::DeviceSelector;
using portable_preferences::Json;
using portable_preferences::ReadPreferencesFile;
using portable_preferences::ValidDeviceSelector;
using portable_preferences::WritePreferencesAtomically;
constexpr std::size_t kMaxLegacyPreferencesBytes = 8 * 1024 * 1024;

bool SameSignalAuthority(const std::string& first, int first_port,
                         const std::string& second, int second_port) {
  MiniRtcSignalServerAddress a{}, b{};
  if (MiniRtcParseSignalServerAddress(first.data(), first.size(), &a) != 0 ||
      MiniRtcParseSignalServerAddress(second.data(), second.size(), &b) != 0)
    return false;
  const std::string_view first_host(a.host), second_host(b.host);
  return first_host.size() == second_host.size() &&
         std::equal(first_host.begin(), first_host.end(), second_host.begin(),
             [](unsigned char a, unsigned char b) {
               if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
               if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
               return a == b;
             }) && (a.port ? a.port : first_port) == (b.port ? b.port : second_port);
}

void RemoveUnusedManagedCert(const std::string& path) {
  std::error_code error;
  std::filesystem::remove(path, error);
  if (error) LOG_WARN("Cannot remove unused trusted server certificate: {}", error.message());
}

Json ReadLegacyObject(const std::filesystem::path& path) {
  std::string contents, error;
  if (!ReadPreferencesFile(path, kMaxLegacyPreferencesBytes, contents, error)) return {};
  auto saved = Json::parse(contents, nullptr, false);
  return saved.is_object() ? std::move(saved) : Json{};
}

template <typename ParseValue>
auto ReadDeviceMap(const Json& saved, ParseValue parse, bool strict,
                   const char* field) {
  using MapValue = typename decltype(parse(saved))::value_type;
  std::map<std::string, MapValue> result;
  if (!saved.is_object()) {
    portable_preferences::Require(!strict, field);
    return result;
  }
  for (const auto& [device, entry] : saved.items()) {
    auto value = parse(entry);
    if (device.empty() || !value || (strict && !ValidDeviceSelector(device))) {
      portable_preferences::Require(!strict, field);
      continue;
    }
    if (ValidDeviceSelector(device)) result.insert_or_assign(device, std::move(*value));
    else result.try_emplace(DeviceSelector(device), std::move(*value));
  }
  return result;
}

auto ParseDeviceNumber(int lower, int upper, int multiple = 1) {
  return [=](const Json& value) -> std::optional<int> {
    if (!value.is_number_integer() ||
        (value.is_number_unsigned() && value.get<std::uint64_t>() > static_cast<std::uint64_t>(upper)))
      return std::nullopt;
    const auto number = value.get<std::int64_t>();
    if (number < lower || number > upper || number % multiple != 0) return std::nullopt;
    return static_cast<int>(number);
  };
}

bool ValidForegroundShortcuts(const Json& shortcuts) {
  // USB keyboard usages and modifier bits (Control, Alt, Shift, Command).
  using Chord = std::pair<int, int>;
  constexpr std::pair<std::string_view, Chord> defaults[] = {
      {"fullscreen", {3, 0x28}}, {"next_display", {3, 0x11}},
      {"watch", {3, 0x19}}, {"small_window", {3, 0x18}},
      {"toolbar", {1, 0x31}},
  };
  if (!shortcuts.is_object()) return false;
  std::set<Chord> used;
  const auto add = [&](const Json& value) {
    if (!value.is_array() || value.size() != 2) return false;
    const auto mods = ParseDeviceNumber(1, 15)(value[0]);
    const auto key = ParseDeviceNumber(0x04, 0x52)(value[1]);
    if (!mods || *mods == 4 || !key) return false;
    // Letters, digits, common controls/punctuation, function and arrow keys.
    if (*key > 0x38 && !(*key >= 0x3a && *key <= 0x45) &&
        !(*key >= 0x49 && *key <= 0x52)) return false;
    // Escape always remains available for closing dialogs/menus.
    return *key != 0x29 && used.emplace(*mods, *key).second;
  };
  std::size_t known = 0;
  for (const auto& [action, chord] : defaults) {
    const auto it = shortcuts.find(action);
    if (it == shortcuts.end()) {
      if (!used.insert(chord).second) return false;
    } else {
      ++known;
      if (!add(*it)) return false;
    }
  }
  if (const auto local = shortcuts.find("local"); local != shortcuts.end()) {
    ++known;
    if (!local->is_array() || local->size() > 16) return false;
    for (const auto& chord : *local) {
      if (!add(chord)) return false;
    }
  }
  return known == shortcuts.size();
}

std::optional<std::vector<DisplayResolutionPreference>> ParseDisplayResolutions(const Json& value) {
  std::vector<DisplayResolutionPreference> result;
  if (!ReadDisplayResolutionPreferences(value, result)) return std::nullopt;
  return result;
}

auto DisplayResolutionsJson(const std::map<std::string, std::vector<DisplayResolutionPreference>>& devices) {
  auto result = Json::object();
  for (const auto& [device, displays] : devices)
    result[device] = DisplayResolutionPreferencesJson(displays);
  return result;
}

auto PortableDisplayResolutionsJson(
    const std::map<std::string, std::vector<DisplayResolutionPreference>>& devices) {
  auto result = DisplayResolutionsJson(devices);
  for (auto& [_, displays] : result.items()) {
    for (auto& display : displays)
      display["display_key"] = DeviceSelector(display["display_key"].get_ref<const std::string&>());
  }
  return result;
}

std::optional<std::string> ParseConnectionModeValue(const Json& value) {
  if (!value.is_string()) return std::nullopt;
  const auto& mode = value.get_ref<const std::string&>();
  if (mode == "auto" || mode == "direct" || mode == "p2p" || mode == "relay") {
    return mode;
  }
  return std::nullopt;
}

std::optional<std::string> ParseLanAddressValue(const Json& value) {
  if (!value.is_string()) return std::nullopt;
  const auto& addr = value.get_ref<const std::string&>();
  if (addr.empty() || addr.size() > 255 || addr.find('\0') != std::string::npos) {
    return std::nullopt;
  }
  return addr;
}

std::optional<Json> ParseWindowSize(const Json& size) {
  if (!size.is_array() || size.size() != 2 ||
      !ParseDeviceNumber(640, 32768)(size[0]) || !ParseDeviceNumber(360, 32768)(size[1]))
    return std::nullopt;
  return size;
}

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
  config.x_ratio = std::isfinite(config.x_ratio) ? std::clamp(config.x_ratio, 0.0f, 1.0f) : 1.0f;
  config.y_ratio = std::isfinite(config.y_ratio) ? std::clamp(config.y_ratio, 0.0f, 1.0f) : 1.0f;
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

ConfigCenter::NetworkOverlayConfig ReadPortableOverlay(const Json& saved) {
  namespace prefs = portable_preferences;
  constexpr char field[] = "Invalid network overlay layout";
  constexpr const char* booleans[] = {"show_clock", "show_transport", "show_fps",
      "show_bitrate", "show_rtt", "show_frame_latency", "show_loss",
      "show_resolution_tier", "show_codec", "show_endpoints", "editable"};
  prefs::Require(saved.is_object() && saved.size() ==
      7 + std::size(booleans) + saved.contains("x_logical") + saved.contains("y_logical"), field);
  for (const auto* key : {"x_ratio", "y_ratio"}) prefs::Number(saved.at(key), 0, 1, field);
  for (const auto* key : {"x_logical", "y_logical"}) {
    if (saved.contains(key)) prefs::Number(saved.at(key), 0, std::numeric_limits<float>::max(), field);
  }
  prefs::Integer(saved.at("width"), 88, 460, field);
  prefs::Integer(saved.at("height"), 36, 460, field);
  prefs::Integer(saved.at("font_size"), 8, 24, field);
  prefs::Integer(saved.at("opacity_percent"), 20, 100, field);
  prefs::Integer(saved.at("layout_mode"), 0, 1, field);
  for (const auto* key : booleans) prefs::Boolean(saved.at(key), field);
  return NetworkOverlayConfigFromJson(saved);
}

std::vector<ConfigCenter::NetworkOverlayPreset> ReadPortableOverlayPresets(const Json& saved) {
  namespace prefs = portable_preferences;
  constexpr char field[] = "Invalid network overlay presets";
  prefs::Require(saved.is_array() && !saved.empty() &&
                 saved.size() <= ConfigCenter::kMaxNetworkOverlayPresets, field);
  std::vector<ConfigCenter::NetworkOverlayPreset> presets;
  presets.reserve(saved.size());
  for (const auto& entry : saved) {
    prefs::Require(entry.is_object() && entry.size() == 2, field);
    auto name = entry.at("name").get<std::string>();
    prefs::Require(!name.empty() && ConfigCenter::NormalizeNetworkOverlayPresetName(name) == name &&
                   !HasNetworkOverlayPresetName(presets, name), field);
    presets.push_back({std::move(name), ReadPortableOverlay(entry.at("config"))});
  }
  return presets;
}

bool ValidThemeMode(std::string_view value) {
  return value == "system" || value == "light" || value == "dark";
}

bool ValidAccentColor(std::string_view value) {
  return value == "signalOrange" || value == "mikuTeal" || value == "indigo" ||
         value == "glacierBlue" || value == "sakuraRose" || value == "graphite";
}

constexpr std::size_t kMaxBitrateTiers = 12;

void NormalizeBitrateTiers(std::vector<ConfigCenter::BitrateTierConfig>& tiers) {
  const auto automatic = std::find_if(tiers.begin(), tiers.end(),
      [](const auto& tier) { return tier.mbps == 0; });
  if (automatic == tiers.end()) {
    tiers.insert(tiers.begin(), {"自动", 0});
  } else {
    std::rotate(tiers.begin(), automatic, automatic + 1);
    tiers.erase(std::remove_if(tiers.begin() + 1, tiers.end(),
                    [](const auto& tier) { return tier.mbps == 0; }),
                tiers.end());
    if (tiers.front().name.empty()) tiers.front().name = "自动";
  }
  if (tiers.size() > kMaxBitrateTiers) tiers.resize(kMaxBitrateTiers);
  for (auto& tier : tiers) {
    if (tier.name.empty()) tier.name = "自定义";
  }
}

}  // namespace

ConfigCenter::ConfigCenter(const std::string& config_path)
    : config_path_(config_path), ini_(std::make_unique<IniStorage>()) {
  ini_->SetUnicode(true);
  Load();
}

ConfigCenter::~ConfigCenter() {}

int ConfigCenter::Load() {
  std::lock_guard lock(preferences_mutex_);
  std::error_code status_error;
  const std::filesystem::path path(config_path_);
  const auto status = std::filesystem::symlink_status(path, status_error);
  const bool missing = status.type() == std::filesystem::file_type::not_found;
  auto loaded = std::make_unique<IniStorage>();
  loaded->SetUnicode(true);
  if (!missing && (status_error || !std::filesystem::is_regular_file(status) ||
                  loaded->LoadFile(config_path_.c_str()) < 0 || !loaded->GetSection(section_))) {
    // Refuse to overwrite an existing profile that could not be read.
    writable_ = false;
    trusted_devices_only_.store(true);
    remote_assist_allowed_.store(false);
    confirm_incoming_connections_.store(true);
    allow_same_account_control_.store(false);
    host_file_transfer_allowed_.store(false);
    share_lan_wake_mac_.store(false);
    discover_paired_shortcuts_.store(false);
    LOG_ERROR("Cannot read existing configuration; restricting incoming connections");
    return -1;
  }
  writable_ = true;
  ini_ = std::move(loaded);
  const char* gap_override = std::getenv("MINIRTC_GAP_RESERVE");
  video_gap_compensation_ = ini_->GetBoolValue(section_, "video_gap_compensation",
      gap_override && gap_override[0] != '\0' && std::strcmp(gap_override, "0") != 0);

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
  const auto* theme = ini_->GetValue(section_, "flutter_theme_mode", "light");
  const auto* accent = ini_->GetValue(section_, "flutter_accent_color", "glacierBlue");
  frontend_preferences_ = {
      ValidThemeMode(theme) ? theme : "light",
      ValidAccentColor(accent) ? accent : "glacierBlue",
      ini_->GetBoolValue(section_, "flutter_open_at_login", false),
      ini_->GetBoolValue(section_, "capture_prevent_sleep", true),
      ini_->GetBoolValue(section_, "flutter_drag_drop_prompt", true),
      ini_->GetBoolValue(section_, "flutter_clipboard_assist_detect", false),
  };
  // A broken explicit proxy must never turn into a direct connection. Keep
  // its mode editable and clear unusable (possibly credential-bearing) input.
  const std::string_view proxy_mode = ini_->GetValue(section_, "network_proxy_mode", "0");
  using ProxyMode = NetworkProxy::Mode;
  if (proxy_mode == "0" || proxy_mode == "1") {
    network_proxy_ = {proxy_mode == "0" ? ProxyMode::direct : ProxyMode::system, {}, 0};
  } else {
    const auto mode = proxy_mode == "3" ? ProxyMode::socks5 : ProxyMode::http;
    network_proxy_ = {mode, {}, 0};
    const long port = ini_->GetLongValue(section_, "network_proxy_port", 0);
    if ((proxy_mode == "2" || proxy_mode == "3") && port > 0 && port <= 65535) {
      NetworkProxy saved{mode, ini_->GetValue(section_, "network_proxy_host", ""), static_cast<int>(port)};
      if (saved.IsValid()) network_proxy_ = std::move(saved);
    }
  }
  // AcquireHost creates the service INI from the machine snapshot. The GUI
  // imports only shared device settings and keeps its own local proxy choice.
  if (ini_->GetLongValue(section_, "shared_identity_config_version", 0) == 1)
    network_proxy_.service_system_routes =
        !ini_->GetBoolValue(section_, "bypass_tunnels", true);
  update_channel_.reset();
  if (const char* channel = ini_->GetValue(section_, "update_channel", nullptr)) {
    if (std::strcmp(channel, "stable") == 0) {
      update_channel_ = UPDATE_CHANNEL::STABLE;
    } else if (std::strcmp(channel, "beta") == 0) {
      update_channel_ = UPDATE_CHANNEL::BETA;
    } else {
      persist_config_migration |= ini_->Delete(section_, "update_channel");
    }
  }
  last_update_check_minute_ = ini_->GetLongValue(section_, "last_update_check_minute", 0);
  prefer_fast_lan_route_ = ini_->GetBoolValue(section_, "prefer_fast_lan_route", true);
  discover_paired_shortcuts_.store(ini_->GetBoolValue(section_, "discover_paired_shortcuts", true));
  show_network_overlay_ = ini_->GetBoolValue(section_, "show_network_overlay", false);
  mac_permission_prompt_dismissed_ =
      ini_->GetBoolValue(section_, "mac_permission_prompt_dismissed", false);
  const long default_bitrate = ini_->GetLongValue(section_, "default_bitrate_mbps", 0);
  const long default_cursor = ini_->GetLongValue(section_, "default_cursor_mode", 0);
  default_bitrate_mbps_ = default_bitrate >= 0 && default_bitrate <= 500 ? static_cast<int>(default_bitrate) : 0;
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
  const char* signal_server_ca_cert_value =
      ini_->GetValue(section_, "signal_server_ca_cert", nullptr);
  if (signal_server_ca_cert_value != nullptr &&
      strlen(signal_server_ca_cert_value) > 0) {
    std::filesystem::path ca_path(signal_server_ca_cert_value);
    if (ca_path.is_relative() && !config_path_.empty()) {
      ca_path = std::filesystem::path(config_path_).parent_path() / ca_path;
    }
    signal_server_ca_cert_ = ca_path.string();
  } else {
    signal_server_ca_cert_.clear();
  }
  enable_autostart_ =
      ini_->GetBoolValue(section_, "enable_autostart", enable_autostart_);
  enable_daemon_ = ini_->GetBoolValue(section_, "enable_daemon", enable_daemon_);
  enable_privacy_screen_.store(
      ini_->GetBoolValue(section_, "enable_privacy_screen", true));
  privacy_local_unlock_allowed_.store(
      ini_->GetBoolValue(section_, "privacy_local_unlock_allowed", true));
  privacy_black_screen_.store(ini_->GetBoolValue(section_, "privacy_black_screen", false));
  const long stored_cover_color =
      ini_->GetLongValue(section_, "privacy_cover_color_rgb", 0);
  if (stored_cover_color < 0 || stored_cover_color > 0x00ffffff) {
    privacy_cover_color_rgb_.store(0);
    if (ini_->GetValue(section_, "privacy_cover_color_rgb", nullptr)) {
      ini_->SetLongValue(section_, "privacy_cover_color_rgb", 0);
      persist_config_migration = true;
    }
  } else {
    privacy_cover_color_rgb_.store(static_cast<std::uint32_t>(stored_cover_color));
  }
  const char* image_path_value =
      ini_->GetValue(section_, "privacy_cover_image_path", nullptr);
  const std::string image_path = image_path_value ? image_path_value : "";
  if (image_path.empty() || PrivacyCoverImagePathValid(image_path)) {
    privacy_cover_image_path_ = image_path;
  } else {
    privacy_cover_image_path_.clear();
    ini_->SetValue(section_, "privacy_cover_image_path", "");
    persist_config_migration = true;
    LOG_WARN("Ignoring invalid local privacy cover image path");
  }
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
    PrivacyCoverStyle loaded =
        MigratePrivacyCoverStyle(style_value, privacy_black_screen_.load());
    if (loaded == PrivacyCoverStyle::kCustomImage && privacy_cover_image_path_.empty()) {
      LOG_WARN("Invalid local privacy cover image selection; using black cover");
      loaded = PrivacyCoverStyle::kBlack;
      ini_->SetValue(section_, "privacy_cover_style", "black");
      persist_config_migration = true;
    }
    privacy_cover_style_.store(static_cast<int>(loaded));
    privacy_black_screen_.store(loaded == PrivacyCoverStyle::kBlack);
  }
  trusted_devices_only_.store(
      ini_->GetValue(section_, "trusted_devices_only", nullptr) != nullptr &&
      ini_->GetBoolValue(section_, "trusted_devices_only", true));
  // Only a missing key inherits the default. Fail closed on malformed values.
  const std::string_view assistance = ini_->GetValue(section_, "flutter_remote_assist_allowed", "true");
  remote_assist_allowed_.store(assistance == "true" || assistance == "1");
  const char* confirmation = ini_->GetValue(section_, "confirm_incoming_connections", nullptr);
  confirm_incoming_connections_.store(confirmation && std::string_view(confirmation) != "false");
  // Active interactive remote sessions and same-account devices allow file
  // transfer out of the box unless explicitly disabled; malformed values fail closed.
  const char* host_ft = ini_->GetValue(section_, "host_file_transfer_allowed", nullptr);
  host_file_transfer_allowed_.store(!host_ft || std::string_view(host_ft) == "true");
  // Profiles predating the preference keep the original direct-LAN behavior.
  // A malformed explicit value cannot accidentally opt a host into sharing.
  const char* share_lan_wake_mac = ini_->GetValue(section_, "share_lan_wake_mac", nullptr);
  share_lan_wake_mac_.store(!share_lan_wake_mac ||
                           std::string_view(share_lan_wake_mac) == "true");
  headless_virtual_display_ = std::string_view(
      ini_->GetValue(section_, "headless_virtual_display", "")) == "true";
  account_auto_trust_enabled_.store(
      ini_->GetBoolValue(section_, "account_auto_trust_enabled", true));
  const char* allow_same = ini_->GetValue(section_, "allow_same_account_control", nullptr);
  allow_same_account_control_.store(!allow_same || std::string_view(allow_same) == "true");
  save_remote_previews_.store(
      ini_->GetBoolValue(section_, "save_remote_previews", true));
  remote_preview_screenshot_.store(std::string_view(
      ini_->GetValue(section_, "remote_preview_source", "wallpaper")) == "screenshot");
  pause_video_when_minimized_.store(
      ini_->GetBoolValue(section_, "pause_video_when_minimized", true));
  if (const auto* text = ini_->GetValue(section_, "foreground_shortcuts", nullptr)) {
    auto shortcuts = Json::parse(text, nullptr, false);
    if (ValidForegroundShortcuts(shortcuts)) ini_->foreground_shortcuts = std::move(shortcuts);
  }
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
  video_true_color_444_ = ini_->GetLongValue(section_, "video_true_color_444", 1) == 1;
  legacy_wheel_sensitivity_percent_ = read_sensitivity("wheel_sensitivity_percent");
  const auto read_device_numbers = [&](const char* key, int min, int max, int multiple = 1) {
    const char* text = ini_->GetValue(section_, key, nullptr);
    if (!text) return std::map<std::string, int>{};
    const auto saved = Json::parse(text, nullptr, false);
    auto numbers = ReadDeviceMap(saved, ParseDeviceNumber(min, max, multiple), false, key);
    const Json canonical = numbers;
    if (canonical != saved) {
      ini_->SetValue(section_, key, canonical.dump().c_str());
      persist_config_migration = true;
    }
    return numbers;
  };
  device_wheel_sensitivity_ = read_device_numbers("device_wheel_sensitivity", 10, 500);
  device_keyboard_shortcut_mode_ = read_device_numbers("device_keyboard_shortcut_mode", 0, 1);
  device_ctrl_cmd_swap_ = read_device_numbers("device_ctrl_cmd_swap", 0, 1);
  device_video_bitrate_cap_bps_ = read_device_numbers("device_video_bitrate_cap_bps", 0, 500'000'000, 1'000'000);
  device_custom_bitrate_enabled_ = read_device_numbers("device_custom_bitrate_enabled", 0, 1);
  device_custom_bitrate_mbps_ = read_device_numbers("device_custom_bitrate_mbps", 1, 500);
  device_video_quality_preset_ = read_device_numbers("device_video_quality_preset", 0, 4);
  device_adaptive_resolution_ = read_device_numbers("device_adaptive_resolution", 0, 1);
  device_cursor_mode_ = read_device_numbers("device_cursor_mode", 0, 2);
  device_selected_display_ = read_device_numbers("device_selected_display", 0, 31);
  device_video_frame_rate_ = read_device_numbers("device_video_frame_rate", 15, 240);
  for (auto it = device_video_frame_rate_.begin(); it != device_video_frame_rate_.end();) {
    if (!IsValidCustomVideoFrameRate(it->second)) {
      it = device_video_frame_rate_.erase(it);
    } else {
      ++it;
    }
  }
  device_window_scale_actual_ = read_device_numbers("device_window_scale_actual", 0, 1);
  device_watch_mode_ = read_device_numbers("device_watch_mode", 0, 1);
  device_stream_fullscreen_ = read_device_numbers("device_stream_fullscreen", 0, 1);
  device_audio_enabled_ = read_device_numbers("device_audio_enabled", 0, 1);
  device_audio_volume_percent_ = read_device_numbers("device_audio_volume_percent", 0, 100);
  device_host_mute_enabled_ = read_device_numbers("device_host_mute_enabled", 0, 1);
  device_privacy_mode_ = read_device_numbers("device_privacy_mode", 0, 1);
  device_invert_scroll_ = read_device_numbers("device_invert_scroll", 0, 1);
  device_trackpad_pinch_zoom_ = read_device_numbers("device_trackpad_pinch_zoom", 0, 1);
  device_floating_ball_docked_right_ = read_device_numbers("device_floating_ball_docked_right", 0, 1);
  device_floating_ball_pos_y_ = read_device_numbers("device_floating_ball_pos_y", 12, 4096);
  device_preferred_lan_port_ = read_device_numbers("device_preferred_lan_port", 1, 65535);
  {
    const char* text = ini_->GetValue(section_, "device_connection_mode", nullptr);
    device_connection_mode_.clear();
    if (text) {
      const auto saved = Json::parse(text, nullptr, false);
      device_connection_mode_ = ReadDeviceMap(saved, ParseConnectionModeValue, false, "device_connection_mode");
    }
  }
  {
    const char* text = ini_->GetValue(section_, "device_preferred_lan_address", nullptr);
    device_preferred_lan_address_.clear();
    if (text) {
      const auto saved = Json::parse(text, nullptr, false);
      device_preferred_lan_address_ = ReadDeviceMap(saved, ParseLanAddressValue, false, "device_preferred_lan_address");
    }
  }
  bitrate_tiers_.clear();
  const auto saved_tiers = nlohmann::json::parse(
      ini_->GetValue(section_, "video_bitrate_tiers", "[]"), nullptr, false);
  if (saved_tiers.is_array()) {
    for (const auto& entry : saved_tiers) {
      if (!entry.is_object()) continue;
      const auto mbps_entry = entry.find("mbps");
      if (mbps_entry == entry.end() || !mbps_entry->is_number_integer()) continue;
      const auto mbps = mbps_entry->get<std::int64_t>();
      if (mbps < 0 || mbps > 500) continue;
      const auto name = entry.find("name");
      bitrate_tiers_.push_back({name != entry.end() && name->is_string()
                                   ? name->get<std::string>() : std::string{},
                               static_cast<int>(mbps)});
      if (bitrate_tiers_.size() == kMaxBitrateTiers) break;
    }
  }
  if (!bitrate_tiers_.empty()) NormalizeBitrateTiers(bitrate_tiers_);
  // Migrate untouched legacy default tier names that collided with resolution
  // presets ("原画/超清/高清"), while leaving any customized tiers intact.
  static const std::vector<BitrateTierConfig> kLegacyDefaultTiers = {
      {"自动（原画）", 0},
      {"原画", 30},
      {"超清", 14},
      {"高清", 8},
  };
  if (bitrate_tiers_ == kLegacyDefaultTiers) {
    bitrate_tiers_.clear();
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
  const auto sizes = Json::parse(ini_->GetValue(section_, "device_stream_window_sizes", "{}"), nullptr, false);
  ini_->stream_window_sizes = ReadDeviceMap(sizes, ParseWindowSize, false, "device_stream_window_sizes");
  if (ini_->stream_window_sizes != sizes) {
    ini_->SetValue(section_, "device_stream_window_sizes", ini_->stream_window_sizes.dump().c_str());
    persist_config_migration = true;
  }

  // An explicit empty collection prevents a later import from reviving legacy data.
  const auto read_or_migrate = [&](const char* key, const auto& legacy) {
    if (const char* saved = ini_->GetValue(section_, key, nullptr))
      return Json::parse(saved, nullptr, false);
    auto value = legacy();
    ini_->SetValue(section_, key, value.dump().c_str());
    persist_config_migration = true;
    return value;
  };
  const auto parent = path.parent_path();
  const auto resolutions = read_or_migrate("device_display_resolutions", [&] {
    auto previous = ReadLegacyObject(parent / "remote_display_resolutions.json");
    if (previous.is_object() && previous.value("version", Json{}) == 1 && previous.contains("devices"))
      return DisplayResolutionsJson(ReadDeviceMap(previous["devices"], ParseDisplayResolutions, false,
                                                   "device_display_resolutions"));
    return Json::object();
  });
  remote_display_preferences_ = ReadDeviceMap(resolutions, ParseDisplayResolutions, false,
                                              "device_display_resolutions");
  Json legacy_workspace;
  if (!ini_->GetValue(section_, "deskhub_workspace", nullptr) ||
      !ini_->GetValue(section_, "deskhub_stream_settings", nullptr))
    legacy_workspace = ReadLegacyObject(parent / "deskhub.json");
  const auto stream_settings = gallery::StreamSettings::FromJson(
      read_or_migrate("deskhub_stream_settings", [&] {
        const auto settings = legacy_workspace.find("stream_settings");
        return settings == legacy_workspace.end() ? gallery::StreamSettings{}.ToJson()
            : gallery::StreamSettings::FromJson(*settings).ToJson();
      }));
  deskhub_resolution_ = stream_settings.resolution;
  deskhub_frame_rate_ = stream_settings.frame_rate;
  deskhub_bandwidth_mbps_ = stream_settings.bandwidth_mbps;
  read_or_migrate("deskhub_workspace", [&] {
    if (legacy_workspace.is_object()) legacy_workspace.erase("stream_settings");
    return std::move(legacy_workspace);
  });
  read_or_migrate("window_layout", [&] { return ReadLegacyObject(parent / "deskhub.json.window"); });
  const auto aliases = read_or_migrate("recent_connection_aliases", [&] {
    auto legacy = ReadLegacyObject(parent / "recent_connection_aliases.json");
    const auto wrapped = legacy.find("aliases");
    if (wrapped != legacy.end() && wrapped->is_object()) return Json(*wrapped);
    return legacy.is_object() ? std::move(legacy) : Json::object();
  });
  if (aliases.is_object()) {
    for (const auto& [id, alias] : aliases.items()) {
      if (!id.empty() && alias.is_string() && !alias.get_ref<const std::string&>().empty())
        ini_->recent_aliases[id] = alias;
    }
  }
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

  if ((missing || persist_config_migration) && CommitIni() < 0) return -1;
  return missing ? -1 : 0;
}

int ConfigCenter::CommitIni(bool warn_only) {
  if (!writable_) return -1;
  std::string contents;
  if (ini_->Save(contents, true) >= 0 && WritePreferencesAtomically(config_path_, contents))
    return 0;
  if (warn_only) LOG_WARN("Failed to save configuration: {}", config_path_);
  else LOG_ERROR("Failed to save configuration: {}", config_path_);
  return -1;
}

int ConfigCenter::StoreValues(std::initializer_list<SettingValue> values) {
  std::lock_guard lock(preferences_mutex_);
  return StoreValuesLocked(values.begin(), values.size());
}

int ConfigCenter::StoreValuesLocked(const SettingValue* values, std::size_t size) {
  if (!writable_) return -1;
  std::vector<std::pair<const char*, std::optional<std::string>>> previous;
  previous.reserve(size);
  bool stored = true;
  for (std::size_t i = 0; i < size; ++i) {
    const auto& [key, value] = values[i];
    if (const char* old = ini_->GetValue(section_, key, nullptr))
      previous.emplace_back(key, std::string(old));
    else
      previous.emplace_back(key, std::nullopt);
    if (ini_->SetValue(section_, key, value.c_str()) < 0) {
      stored = false;
      break;
    }
  }
  if (stored && CommitIni() == 0) return 0;
  for (const auto& value : previous) {
    if (value.second) ini_->SetValue(section_, value.first, value.second->c_str());
    else ini_->Delete(section_, value.first);
  }
  return -1;
}

int ConfigCenter::Save() {
  std::lock_guard lock(preferences_mutex_);
  if (!writable_) return -1;
  ini_->SetLongValue(section_, "language", static_cast<long>(language_));
  ini_->SetValue(section_, "connection_mode",
                connection_mode_ == CONNECTION_MODE::DIRECT_IP ? "ip" : "id");
  ini_->SetBoolValue(section_, "enable_ip_direct", enable_ip_direct_);
  ini_->SetBoolValue(section_, "prefer_fast_lan_route", prefer_fast_lan_route_);
  ini_->SetBoolValue(section_, "discover_paired_shortcuts", DiscoverPairedShortcuts());
  ini_->SetBoolValue(section_, "share_lan_wake_mac", ShareLanWakeMac());
  ini_->SetBoolValue(section_, "show_network_overlay", show_network_overlay_);
  ini_->SetBoolValue(section_, "mac_permission_prompt_dismissed",
                    mac_permission_prompt_dismissed_);
  if (!ini_->GetValue(section_, "network_overlay_presets", nullptr)) {
    const auto presets = NetworkOverlayPresetsJson(network_overlay_presets_).dump();
    ini_->SetValue(section_, "network_overlay_presets", presets.c_str());
    ini_->SetValue(section_, "network_overlay_active_preset",
                   active_network_overlay_preset_.c_str());
  }
  ini_->SetBoolValue(section_, "silent_autostart", silent_autostart_);
  ini_->SetBoolValue(section_, "automatic_update_checks", automatic_update_checks_);
  if (update_channel_) {
    ini_->SetValue(section_, "update_channel",
                   *update_channel_ == UPDATE_CHANNEL::STABLE ? "stable" : "beta");
  } else {
    ini_->Delete(section_, "update_channel");
  }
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

  ini_->SetValue(section_, "signal_server_ca_cert", signal_server_ca_cert_.c_str());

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
  ini_->SetLongValue(section_, "privacy_cover_color_rgb",
                     static_cast<long>(privacy_cover_color_rgb_.load()));
  ini_->SetValue(section_, "privacy_cover_image_path",
                 privacy_cover_image_path_.c_str());
  ini_->SetBoolValue(section_, "trusted_devices_only", trusted_devices_only_.load());
  ini_->SetBoolValue(section_, "flutter_remote_assist_allowed", IsRemoteAssistAllowed());
  ini_->SetBoolValue(section_, "confirm_incoming_connections", ConfirmIncomingConnections());
  ini_->SetBoolValue(section_, "host_file_transfer_allowed", HostFileTransferAllowed());
  ini_->SetBoolValue(section_, "headless_virtual_display", headless_virtual_display_.load());
  ini_->SetBoolValue(section_, "account_auto_trust_enabled",
                     account_auto_trust_enabled_.load());
  ini_->SetBoolValue(section_, "allow_same_account_control", AllowSameAccountControl());
  ini_->SetBoolValue(section_, "save_remote_previews",
                    save_remote_previews_.load());
  ini_->SetValue(section_, "remote_preview_source", GetRemotePreviewSource());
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
    ini_->SetValue(section_, "device_connection_mode",
                  nlohmann::json(device_connection_mode_).dump().c_str());
    ini_->SetValue(section_, "device_preferred_lan_address",
                  nlohmann::json(device_preferred_lan_address_).dump().c_str());
    ini_->SetValue(section_, "device_preferred_lan_port",
                  nlohmann::json(device_preferred_lan_port_).dump().c_str());
  }

  SI_Error rc = CommitIni();
  if (rc < 0) {
    return -1;
  }

  return 0;
}

std::string ConfigCenter::ExportSharedHostConfig() const {
  std::lock_guard lock(preferences_mutex_);
  CSimpleIniA host;
  host.SetUnicode(true);
  host.SetLongValue(section_, "shared_identity_config_version", 1);
  host.SetBoolValue(section_, "bypass_tunnels", network_proxy_.BypassTunnels());
  host.SetBoolValue(section_, "enable_self_hosted", enable_self_hosted_);
  host.SetValue(section_, "signal_server_host", signal_server_host_.c_str());
  host.SetLongValue(section_, "signal_server_port", signal_server_port_);
  host.SetValue(section_, "signal_server_ca_cert", signal_server_ca_cert_.c_str());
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
  host.SetBoolValue(section_, "flutter_remote_assist_allowed", IsRemoteAssistAllowed());
  host.SetBoolValue(section_, "confirm_incoming_connections", ConfirmIncomingConnections());
  host.SetBoolValue(section_, "account_auto_trust_enabled",
                    account_auto_trust_enabled_.load());
  host.SetBoolValue(section_, "allow_same_account_control", AllowSameAccountControl());
  host.SetBoolValue(section_, "enable_privacy_screen", false);
  host.SetBoolValue(section_, "save_remote_previews", false);
  host.SetBoolValue(section_, "enable_ip_direct", false);
  std::string contents;
  host.Save(contents);
  return contents;
}

int ConfigCenter::ApplySharedHostConfig(const std::string& contents) {
  std::lock_guard lock(preferences_mutex_);
  CSimpleIniA host;
  host.SetUnicode(true);
  if (host.LoadData(contents.c_str(), contents.size()) < 0 ||
      host.GetLongValue(section_, "shared_identity_config_version", 0) != 1) return -1;
  const bool self_hosted = host.GetBoolValue(section_, "enable_self_hosted", false);
  const std::string server = host.GetValue(section_, "signal_server_host", "");
  const long port = host.GetLongValue(section_, "signal_server_port", 0);
  std::filesystem::path ca_path(host.GetValue(section_, "signal_server_ca_cert", ""));
  if (!ca_path.empty() && ca_path.is_relative())
    ca_path = std::filesystem::path(config_path_).parent_path() / ca_path;
  const std::string ca_cert = ca_path.string();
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
  const bool allow_assistance = std::string_view(host.GetValue(section_,
      "flutter_remote_assist_allowed", IsRemoteAssistAllowed() ? "true" : "false")) == "true";
  const bool confirm_incoming = std::string_view(host.GetValue(section_,
      "confirm_incoming_connections", ConfirmIncomingConnections() ? "true" : "false")) != "false";
  const bool account_auto_trust =
      host.GetBoolValue(section_, "account_auto_trust_enabled", true);
  const bool allow_account_control = std::string_view(host.GetValue(
      section_, "allow_same_account_control", AllowSameAccountControl() ? "true" : "false")) == "true";
  MiniRtcSignalServerAddress address{};
  if (!IsValidTurnModeValue(turn) || codec < 0 || codec > static_cast<long>(VIDEO_ENCODE_FORMAT::H265) ||
      (self_hosted && (port < 1 || port > 65535 ||
       MiniRtcParseSignalServerAddress(server.data(), server.size(), &address) != 0))) return -1;
  if (StoreValues({{"enable_self_hosted", self_hosted ? "true" : "false"},
                   {"signal_server_host", server}, {"signal_server_port", std::to_string(port)},
                   {"signal_server_ca_cert", ca_cert},
                   {"turn_mode", std::to_string(turn)}, {"video_encode_format", std::to_string(codec)},
                   {"desktop_realtime_rate_control", realtime_rc ? "true" : "false"},
                   {"direct_start_bitrate_bps", std::to_string(direct_bps)},
                   {"relay_start_bitrate_bps", std::to_string(relay_bps)},
                   {"disable_receiver_padding_probing",
                    disable_receiver_padding_probing ? "true" : "false"},
                   {"trusted_devices_only", trusted ? "true" : "false"},
                   {"flutter_remote_assist_allowed", allow_assistance ? "true" : "false"},
                   {"confirm_incoming_connections", confirm_incoming ? "true" : "false"},
                   {"allow_same_account_control", allow_account_control ? "true" : "false"},
                   {"account_auto_trust_enabled",
                    account_auto_trust ? "true" : "false"}}) != 0) return -1;
  const auto old_managed_cert = IsManagedSignalServerCaCert() && signal_server_ca_cert_ != ca_cert
      ? signal_server_ca_cert_ : std::string{};
  enable_self_hosted_ = self_hosted;
  signal_server_host_ = server;
  signal_server_port_ = static_cast<int>(port);
  signal_server_ca_cert_ = ca_cert;
  if (!old_managed_cert.empty()) RemoveUnusedManagedCert(old_managed_cert);
  turn_mode_ = static_cast<TURN_MODE>(turn);
  direct_start_bitrate_bps_ = direct_bps;
  relay_start_bitrate_bps_ = relay_bps;
  disable_receiver_padding_probing_ = disable_receiver_padding_probing;
  desktop_realtime_rate_control_.store(realtime_rc);
  video_encode_format_ = static_cast<VIDEO_ENCODE_FORMAT>(codec);
  trusted_devices_only_.store(trusted);
  remote_assist_allowed_.store(allow_assistance);
  confirm_incoming_connections_.store(confirm_incoming);
  account_auto_trust_enabled_.store(account_auto_trust);
  allow_same_account_control_.store(allow_account_control);
  return 0;
}

// setters

int ConfigCenter::SetLanguage(LANGUAGE language) {
  std::lock_guard lock(preferences_mutex_);
  const int value = static_cast<int>(language);
  if (value < 0 || value > static_cast<int>(LANGUAGE::SYSTEM) || StoreValues({{"language", std::to_string(value)}}) != 0) return -1;
  language_ = language;
  return 0;
}

int ConfigCenter::SetAutomaticUpdateChecks(bool enabled) {
  std::lock_guard lock(preferences_mutex_);
  if (enabled == automatic_update_checks_) return 0;
  if (StoreValues({{"automatic_update_checks", enabled ? "true" : "false"}}) != 0)
    return -1;
  automatic_update_checks_ = enabled;
  return 0;
}

int ConfigCenter::SetUpdateChannel(UPDATE_CHANNEL channel) {
  std::lock_guard lock(preferences_mutex_);
  if (channel != UPDATE_CHANNEL::STABLE && channel != UPDATE_CHANNEL::BETA)
    return -1;
  if (update_channel_ == channel) return 0;
  if (StoreValues({{"update_channel", channel == UPDATE_CHANNEL::STABLE
                                          ? "stable" : "beta"}}) != 0)
    return -1;
  update_channel_ = channel;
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
  std::lock_guard lock(preferences_mutex_);
  if (desktop_realtime_rate_control_.load() == enabled) return 0;
  if (StoreValues({{"desktop_realtime_rate_control", enabled ? "true" : "false"}}) != 0) return -1;
  desktop_realtime_rate_control_.store(enabled);
  return 0;
}

ConfigCenter::DesktopPreferences ConfigCenter::GetDesktopPreferences() const {
  std::lock_guard lock(preferences_mutex_);
  return {prefer_fast_lan_route_, DiscoverPairedShortcuts(), show_network_overlay_,
          silent_autostart_, video_gap_compensation_, turn_mode_,
          default_bitrate_mbps_, default_cursor_mode_};
}

int ConfigCenter::SetDesktopPreferences(const DesktopPreferences& p) {
  std::lock_guard lock(preferences_mutex_);
  if (!IsValidTurnModeValue(static_cast<long>(p.turn_mode)) || p.default_cursor_mode < 0 ||
      p.default_cursor_mode > 2 || p.default_bitrate_mbps < 0 || p.default_bitrate_mbps > 500)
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
  std::lock_guard lock(preferences_mutex_);
  if (show_network_overlay_ == visible) return 0;
  if (StoreValues({{"show_network_overlay", visible ? "true" : "false"}}) != 0)
    return -1;
  show_network_overlay_ = visible;
  return 0;
}

ConfigCenter::FrontendPreferences ConfigCenter::GetFrontendPreferences() const {
  std::lock_guard lock(preferences_mutex_);
  return frontend_preferences_;
}

int ConfigCenter::SetFrontendPreferences(const FrontendPreferences& p) {
  if (!ValidThemeMode(p.theme_mode) || !ValidAccentColor(p.accent_color)) return -1;
  std::lock_guard lock(preferences_mutex_);
  if (p == frontend_preferences_) return 0;
  const auto boolean = [](bool value) { return value ? "true" : "false"; };
  if (StoreValues({{"flutter_theme_mode", p.theme_mode},
                   {"flutter_accent_color", p.accent_color},
                   {"flutter_open_at_login", boolean(p.open_at_login)},
                   {"capture_prevent_sleep", boolean(p.capture_prevent_sleep)},
                   {"flutter_drag_drop_prompt", boolean(p.drag_drop_prompt)},
                   {"flutter_clipboard_assist_detect", boolean(p.clipboard_assist_detect)}}) != 0)
    return -1;
  frontend_preferences_ = p;
  return 0;
}

bool ConfigCenter::NetworkProxy::IsValid() const {
  if (mode == Mode::direct || mode == Mode::system) return host.empty() && port == 0;
  if (mode != Mode::http && mode != Mode::socks5) return false;
  if (port < 1 || port > 65535 || host.empty() || host.size() > 253 ||
      host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:[]") !=
          std::string::npos) return false;
  MiniRtcSignalServerAddress parsed{};
  return MiniRtcParseSignalServerAddress(host.data(), host.size(), &parsed) == 0 &&
         host == parsed.host;
}

ConfigCenter::NetworkProxy ConfigCenter::GetNetworkProxy() const {
  std::lock_guard lock(preferences_mutex_);
  return network_proxy_;
}

int ConfigCenter::SetNetworkProxy(const NetworkProxy& p) {
  if (!p.IsValid()) return -1;
  std::lock_guard lock(preferences_mutex_);
  if (p == network_proxy_) return 0;
  if (StoreValues({{"network_proxy_mode", std::to_string(static_cast<int>(p.mode))},
                   {"network_proxy_host", p.host},
                   {"network_proxy_port", std::to_string(p.port)}}) != 0) return -1;
  network_proxy_ = p;
  return 0;
}

int ConfigCenter::SetVideoGapCompensation(bool enabled) {
  std::lock_guard lock(preferences_mutex_);
  if (video_gap_compensation_ == enabled) return 0;
  if (StoreValues({{"video_gap_compensation", enabled ? "true" : "false"}}) != 0) return -1;
  video_gap_compensation_ = enabled;
  return 0;
}

int ConfigCenter::SetVideoEncodeFormat(VIDEO_ENCODE_FORMAT format) {
  std::lock_guard lock(preferences_mutex_);
  if (format > VIDEO_ENCODE_FORMAT::H265) return -1;
  if (StoreValues({{"video_encode_format", std::to_string(static_cast<int>(format))}}) != 0) return -1;
  video_encode_format_ = format;
  return 0;
}

int ConfigCenter::SetVideoFrameRatePreference(int frame_rate) {
  std::lock_guard lock(preferences_mutex_);
  if (!IsValidVideoFrameRate(frame_rate)) return -1;
  if (StoreValues({{"video_frame_rate_preference", std::to_string(frame_rate)}}) != 0) return -1;
  video_frame_rate_preference_ = frame_rate;
  return 0;
}

int ConfigCenter::SetVideoTrueColor444(bool enabled) {
  std::lock_guard lock(preferences_mutex_);
  const int value = enabled ? 1 : 0;
  if (video_true_color_444_.load() == value) return 0;
  if (StoreValues({{"video_true_color_444", std::to_string(value)}}) != 0) return -1;
  video_true_color_444_.store(value);
  return 0;
}

int ConfigCenter::SetTurnMode(TURN_MODE mode) {
  std::lock_guard lock(preferences_mutex_);
  if (!IsValidTurnModeValue(static_cast<long>(mode))) return -1;
  if (StoreValues({{"turn_mode", std::to_string(static_cast<int>(mode))},
                   {"enable_turn", mode == TURN_MODE::DISABLED ? "false" : "true"}}) != 0) return -1;
  turn_mode_ = mode;
  return 0;
}

int ConfigCenter::SetForceRelay(bool force_relay) {
  std::lock_guard lock(preferences_mutex_);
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
  std::lock_guard lock(preferences_mutex_);
  if (signal_server_port_ > 0) return SetServerEndpoint(host, signal_server_port_);
  if (StoreValues({{"signal_server_host", normalized}}) != 0) return -1;
  signal_server_host_ = normalized;
  return 0;
}

int ConfigCenter::BindInitialServerEndpoint(const std::string& host, int port) {
  std::lock_guard lock(preferences_mutex_);
  if (enable_self_hosted_ || !signal_server_host_.empty() || signal_server_port_ != 0 ||
      !signal_server_ca_cert_.empty() || !signal_server_host_default_.empty()) return -1;
  MiniRtcSignalServerAddress parsed{};
  if (port < 1 || port > 65535 ||
      MiniRtcParseSignalServerAddress(host.data(), host.size(), &parsed) != 0 ||
      parsed.port || std::string(parsed.host) + parsed.target != host) return -1;
  if (StoreValues({{"signal_server_host", host}, {"signal_server_port", std::to_string(port)},
                   {"enable_self_hosted", "true"}}) != 0) return -1;
  signal_server_host_ = host;
  signal_server_port_ = port;
  enable_self_hosted_ = true;
  return 0;
}

int ConfigCenter::SetServerEndpoint(const std::string& host, int port) {
  MiniRtcSignalServerAddress address{};
  if (MiniRtcParseSignalServerAddress(host.data(), host.size(), &address) != 0) return -1;
  if (address.port) port = address.port;
  if (port < 1 || port > 65535) return -1;
  const auto normalized = std::string(address.host) + address.target;
  std::lock_guard lock(preferences_mutex_);
  const bool clear_managed = IsManagedSignalServerCaCert() &&
      !SameSignalAuthority(signal_server_host_, signal_server_port_, normalized, port);
  const auto cert = clear_managed ? std::string{} : signal_server_ca_cert_;
  if (StoreValues({{"signal_server_host", normalized},
                   {"signal_server_port", std::to_string(port)},
                   {"signal_server_ca_cert", cert}}) != 0) return -1;
  const auto old_cert = signal_server_ca_cert_;
  signal_server_host_ = normalized;
  signal_server_port_ = port;
  signal_server_ca_cert_ = cert;
  if (clear_managed) RemoveUnusedManagedCert(old_cert);
  return 0;
}

int ConfigCenter::SetServerPort(int port) {
  std::lock_guard lock(preferences_mutex_);
  if (!signal_server_host_.empty()) return SetServerEndpoint(signal_server_host_, port);
  if (port < 1 || port > 65535 || StoreValues({{"signal_server_port", std::to_string(port)}}) != 0) return -1;
  signal_server_port_ = port;
  return 0;
}

int ConfigCenter::SetSignalServerCaCertPath(const std::string& path) {
  std::lock_guard lock(preferences_mutex_);
  std::filesystem::path ca_path(path);
  if (!ca_path.empty()) {
    if (ca_path.is_relative()) ca_path = std::filesystem::path(config_path_).parent_path() / ca_path;
    std::error_code error;
    ca_path = std::filesystem::absolute(ca_path, error).lexically_normal();
    if (error) return -1;
  }
  const auto normalized = ca_path.string();
  const auto old_managed_cert = IsManagedSignalServerCaCert() && signal_server_ca_cert_ != normalized
      ? signal_server_ca_cert_ : std::string{};
  if (StoreValues({{"signal_server_ca_cert", normalized}}) != 0) return -1;
  signal_server_ca_cert_ = normalized;
  if (!old_managed_cert.empty()) RemoveUnusedManagedCert(old_managed_cert);
  return 0;
}

int ConfigCenter::ClearSignalServerCaCertPath() {
  return SetSignalServerCaCertPath({});
}

std::filesystem::path ConfigCenter::ManagedTrustedCertsDir() const {
  return std::filesystem::path(config_path_).parent_path() / "trusted-server-certs";
}

bool ConfigCenter::IsManagedSignalServerCaCert() const {
  std::lock_guard lock(preferences_mutex_);
  if (signal_server_ca_cert_.empty()) return false;
  std::error_code error;
  const auto directory = std::filesystem::weakly_canonical(ManagedTrustedCertsDir(), error);
  if (error) return false;
  const auto path = std::filesystem::weakly_canonical(signal_server_ca_cert_, error);
  if (error) return false;
  const auto relative = path.lexically_relative(directory);
  return !relative.empty() && relative != "." && !relative.is_absolute() &&
         *relative.begin() != "..";
}

int ConfigCenter::SetSelfHosted(bool enabled) {
  std::lock_guard lock(preferences_mutex_);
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
  std::lock_guard lock(preferences_mutex_);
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
  std::lock_guard lock(preferences_mutex_);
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
  const PrivacyCoverStyle desired_style =
      enabled ? PrivacyCoverStyle::kBlack : PrivacyCoverStyle::kBranded;
  if (privacy_black_screen_.load() == enabled &&
      privacy_cover_style_.load() == static_cast<int>(desired_style)) return 0;
  const PrivacyCoverStyle style = desired_style;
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
  std::lock_guard lock(preferences_mutex_);
  if (!PrivacyCoverStyleValid(style)) return -1;
  const auto value = static_cast<PrivacyCoverStyle>(style);
  if (value == PrivacyCoverStyle::kCustomImage && privacy_cover_image_path_.empty())
    return -1;
  if (privacy_cover_style_.load() == style) return 0;
  const bool black = value == PrivacyCoverStyle::kBlack;
  if (StoreValues({{"privacy_cover_style", PrivacyCoverStyleToString(value)},
                   {"privacy_black_screen", black ? "true" : "false"}}) != 0)
    return -1;
  privacy_cover_style_.store(style);
  privacy_black_screen_.store(black);
  LOG_INFO("Privacy cover style: {}", PrivacyCoverStyleToString(value));
  return 0;
}

int ConfigCenter::SetPrivacyCoverColorRgb(std::uint32_t color_rgb) {
  if (color_rgb > 0x00ffffffu) return -1;
  std::lock_guard lock(preferences_mutex_);
  if (privacy_cover_color_rgb_.load() == color_rgb) return 0;
  if (StoreValues({{"privacy_cover_color_rgb", std::to_string(color_rgb)}}) != 0)
    return -1;
  privacy_cover_color_rgb_.store(color_rgb);
  return 0;
}

int ConfigCenter::SetPrivacyCoverImagePath(const std::string& path) {
  if (!path.empty() && !PrivacyCoverImagePathValid(path)) return -1;
  std::lock_guard lock(preferences_mutex_);
  if (path.empty() && privacy_cover_style_.load() ==
                          static_cast<int>(PrivacyCoverStyle::kCustomImage))
    return -1;
  if (privacy_cover_image_path_ == path) return 0;
  if (StoreValues({{"privacy_cover_image_path", path}}) != 0) return -1;
  privacy_cover_image_path_ = path;
  return 0;
}

std::string ConfigCenter::GetPrivacyCoverImagePath() const {
  std::lock_guard lock(preferences_mutex_);
  return privacy_cover_image_path_;
}

int ConfigCenter::SetTrustedDevicesOnly(bool enabled) {
  if (StoreValues({{"trusted_devices_only", enabled ? "true" : "false"}}) != 0) return -1;
  trusted_devices_only_.store(enabled);
  return 0;
}
bool ConfigCenter::IsTrustedDevicesOnly() const { return trusted_devices_only_.load(); }
int ConfigCenter::SetRemoteAssistAllowed(bool enabled) {
  std::lock_guard lock(preferences_mutex_);
  const SettingValue entry{"flutter_remote_assist_allowed", enabled ? "true" : "false"};
  if (StoreValuesLocked(&entry, 1) != 0) return -1;
  remote_assist_allowed_.store(enabled);
  return 0;
}
int ConfigCenter::SetConfirmIncomingConnections(bool enabled) {
  std::lock_guard lock(preferences_mutex_);
  const SettingValue entry{"confirm_incoming_connections", enabled ? "true" : "false"};
  if (StoreValuesLocked(&entry, 1) != 0) return -1;
  confirm_incoming_connections_.store(enabled);
  return 0;
}
int ConfigCenter::SetHostFileTransferAllowed(bool allowed) {
  std::lock_guard lock(preferences_mutex_);
  const SettingValue entry{"host_file_transfer_allowed", allowed ? "true" : "false"};
  if (StoreValuesLocked(&entry, 1) != 0) return -1;
  host_file_transfer_allowed_.store(allowed);
  return 0;
}
int ConfigCenter::SetShareLanWakeMac(bool enabled) {
  std::lock_guard lock(preferences_mutex_);
  const SettingValue entry{"share_lan_wake_mac", enabled ? "true" : "false"};
  if (StoreValuesLocked(&entry, 1) != 0) return -1;
  share_lan_wake_mac_.store(enabled);
  return 0;
}
int ConfigCenter::SetHeadlessVirtualDisplay(bool enabled) {
  std::lock_guard lock(preferences_mutex_);
  const SettingValue entry{"headless_virtual_display", enabled ? "true" : "false"};
  if (StoreValuesLocked(&entry, 1) != 0) return -1;
  headless_virtual_display_.store(enabled);
  return 0;
}
int ConfigCenter::SetAccountAutoTrustEnabled(bool enabled) {
  if (StoreValues({{"account_auto_trust_enabled",
                    enabled ? "true" : "false"}}) != 0)
    return -1;
  account_auto_trust_enabled_.store(enabled);
  return 0;
}
bool ConfigCenter::IsAccountAutoTrustEnabled() const {
  return account_auto_trust_enabled_.load();
}
int ConfigCenter::SetAllowSameAccountControl(bool allowed) {
  std::lock_guard lock(preferences_mutex_);
  const SettingValue entry{"allow_same_account_control", allowed ? "true" : "false"};
  if (StoreValuesLocked(&entry, 1) != 0) return -1;
  allow_same_account_control_.store(allowed);
  return 0;
}

int ConfigCenter::SetRemotePreviewSettings(bool enabled, const std::string& source) {
  if (source != "wallpaper" && source != "screenshot") return -2;
  std::lock_guard lock(preferences_mutex_);
  if (StoreValues({{"save_remote_previews", enabled ? "true" : "false"},
                   {"remote_preview_source", source}}) != 0) return -1;
  // A combined change must not briefly enable a previously selected screenshot.
  if (!enabled) save_remote_previews_.store(false);
  remote_preview_screenshot_.store(source == "screenshot");
  if (enabled) save_remote_previews_.store(true);
  return 0;
}

bool ConfigCenter::IsSaveRemotePreviews() const {
  return save_remote_previews_.load();
}

int ConfigCenter::SetPauseVideoWhenMinimized(bool enabled) {
  std::lock_guard lock(preferences_mutex_);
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
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_wheel_sensitivity_.find(DeviceSelector(device));
  return found == device_wheel_sensitivity_.end() ? legacy_wheel_sensitivity_percent_
                                                 : found->second;
}

int ConfigCenter::SetInputSensitivity(const std::string& device,
                                     int mouse_percent, int wheel_percent) {
  if (device.empty() || !IsValidInputSensitivity(mouse_percent) ||
      !IsValidInputSensitivity(wheel_percent)) return -1;
  std::lock_guard lock(preferences_mutex_);

  const auto mouse = std::make_pair("mouse_sensitivity_percent", std::to_string(mouse_percent));
  if (wheel_percent != GetWheelSensitivityPercent(device)) {
    auto devices = device_wheel_sensitivity_;
    devices[DeviceSelector(device)] = wheel_percent;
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
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_keyboard_shortcut_mode_.find(DeviceSelector(device));
  return found == device_keyboard_shortcut_mode_.end() ? 0 : found->second;
}

bool ConfigCenter::IsCtrlCommandSwapEnabled(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_ctrl_cmd_swap_.find(DeviceSelector(device));
  return found != device_ctrl_cmd_swap_.end() && found->second == 1;
}

int ConfigCenter::SetCtrlCommandSwapEnabled(const std::string& device,
                                            bool enabled) {
  if (device.empty()) return -1;
  std::lock_guard lock(preferences_mutex_);
  if (enabled == IsCtrlCommandSwapEnabled(device)) return 0;
  auto devices = device_ctrl_cmd_swap_;
  devices[DeviceSelector(device)] = enabled ? 1 : 0;
  if (StoreValues({{"device_ctrl_cmd_swap", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_ctrl_cmd_swap_ = std::move(devices);
  return 0;
}

nlohmann::json ConfigCenter::GetForegroundShortcuts() const {
  std::lock_guard lock(preferences_mutex_);
  return ini_->foreground_shortcuts;
}

int ConfigCenter::SetForegroundShortcuts(const nlohmann::json& shortcuts) {
  if (!ValidForegroundShortcuts(shortcuts)) return -2;
  std::lock_guard lock(preferences_mutex_);
  if (shortcuts == ini_->foreground_shortcuts) return 0;
  if (StoreValues({{"foreground_shortcuts", shortcuts.dump()}}) != 0) return -1;
  ini_->foreground_shortcuts = shortcuts;
  return 0;
}

int ConfigCenter::SetKeyboardShortcutMode(const std::string& device, int mode) {
  if (device.empty() || mode < 0 || mode > 1) return -1;
  std::lock_guard lock(preferences_mutex_);
  if (mode == GetKeyboardShortcutMode(device)) return 0;
  auto devices = device_keyboard_shortcut_mode_;
  devices[DeviceSelector(device)] = mode;
  if (StoreValues({{"device_keyboard_shortcut_mode", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_keyboard_shortcut_mode_ = std::move(devices);
  return 0;
}

int ConfigCenter::GetVideoBitrateCapBps(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_video_bitrate_cap_bps_.find(DeviceSelector(device));
  return found == device_video_bitrate_cap_bps_.end() ? default_bitrate_mbps_ * 1'000'000 : found->second;
}

int ConfigCenter::GetDeviceCursorMode(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_cursor_mode_.find(DeviceSelector(device));
  return found == device_cursor_mode_.end() ? default_cursor_mode_ : found->second;
}

int ConfigCenter::SetDeviceCursorMode(const std::string& device, int mode) {
  if (device.empty() || mode < 0 || mode > 2) return -1;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_cursor_mode_.find(selector);
  if (existing != device_cursor_mode_.end() && existing->second == mode) return 0;
  auto modes = device_cursor_mode_;
  modes[selector] = mode;
  if (StoreValues({{"device_cursor_mode", nlohmann::json(modes).dump()}}) != 0)
    return -1;
  device_cursor_mode_ = std::move(modes);
  return 0;
}

int ConfigCenter::SetVideoBitrateCapBps(const std::string& device, int bps) {
  // Allow 0 (Auto) or any integer Mbps ceiling in [1, 500] Mbps so user-edited
  // tiers and custom bitrates persist cleanly alongside the built-in defaults.
  if (device.empty() || bps < 0 || bps > 500'000'000) return -1;
  if (bps != 0 && (bps < 1'000'000 || (bps % 1'000'000) != 0)) return -1;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_video_bitrate_cap_bps_.find(selector);
  if (existing != device_video_bitrate_cap_bps_.end() && existing->second == bps) return 0;
  auto devices = device_video_bitrate_cap_bps_;
  devices[selector] = bps;
  if (StoreValues({{"device_video_bitrate_cap_bps", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_video_bitrate_cap_bps_ = std::move(devices);
  return 0;
}

int ConfigCenter::SetSessionBitrate(const std::string& device, int bps, bool custom) {
  if (device.empty() || bps < 0 || bps > 500'000'000 || bps % 1'000'000 != 0 ||
      (custom && bps == 0)) return -1;
  std::lock_guard lock(preferences_mutex_);
  const auto key = DeviceSelector(device);
  const auto has = [&](const auto& map, int value) {
    const auto it = map.find(key);
    return it != map.end() && it->second == value;
  };
  if (has(device_video_bitrate_cap_bps_, bps) &&
      has(device_custom_bitrate_enabled_, custom ? 1 : 0) &&
      (!custom || has(device_custom_bitrate_mbps_, bps / 1'000'000))) return 0;
  auto caps = device_video_bitrate_cap_bps_;
  auto modes = device_custom_bitrate_enabled_;
  caps[key] = bps;
  modes[key] = custom ? 1 : 0;
  SettingValue values[] = {
      {"device_video_bitrate_cap_bps", Json(caps).dump()},
      {"device_custom_bitrate_enabled", Json(modes).dump()},
      {"device_custom_bitrate_mbps", {}},
  };
  auto custom_caps = custom ? device_custom_bitrate_mbps_ : std::map<std::string, int>{};
  if (custom) {
    custom_caps[key] = bps / 1'000'000;
    values[2].second = Json(custom_caps).dump();
  }
  if (StoreValuesLocked(values, custom ? 3 : 2) != 0) return -1;
  device_video_bitrate_cap_bps_ = std::move(caps);
  device_custom_bitrate_enabled_ = std::move(modes);
  if (custom) device_custom_bitrate_mbps_ = std::move(custom_caps);
  return 0;
}

bool ConfigCenter::IsCustomBitrateEnabled(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_custom_bitrate_enabled_.find(DeviceSelector(device));
  return found != device_custom_bitrate_enabled_.end() && found->second != 0;
}

int ConfigCenter::SetCustomBitrateEnabled(const std::string& device, bool enabled) {
  if (device.empty()) return -1;
  const int value = enabled ? 1 : 0;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_custom_bitrate_enabled_.find(selector);
  if (existing != device_custom_bitrate_enabled_.end() && existing->second == value) return 0;
  auto devices = device_custom_bitrate_enabled_;
  devices[selector] = value;
  if (StoreValues({{"device_custom_bitrate_enabled", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_custom_bitrate_enabled_ = std::move(devices);
  return 0;
}

int ConfigCenter::GetCustomBitrateMbps(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_custom_bitrate_mbps_.find(DeviceSelector(device));
  return found == device_custom_bitrate_mbps_.end() ? 50 : found->second;
}

int ConfigCenter::SetCustomBitrateMbps(const std::string& device, int mbps) {
  if (device.empty() || mbps < 1 || mbps > 500) return -1;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_custom_bitrate_mbps_.find(selector);
  if (existing != device_custom_bitrate_mbps_.end() && existing->second == mbps) return 0;
  auto devices = device_custom_bitrate_mbps_;
  devices[selector] = mbps;
  if (StoreValues({{"device_custom_bitrate_mbps", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_custom_bitrate_mbps_ = std::move(devices);
  return 0;
}

int ConfigCenter::GetVideoQualityPreset(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_video_quality_preset_.find(DeviceSelector(device));
  return found == device_video_quality_preset_.end() ? 0 : found->second;
}

int ConfigCenter::SetVideoQualityPreset(const std::string& device, int preset) {
  if (device.empty() || preset < 0 || preset > 4) return -1;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_video_quality_preset_.find(selector);
  if (existing != device_video_quality_preset_.end() && existing->second == preset) return 0;
  auto devices = device_video_quality_preset_;
  devices[selector] = preset;
  if (StoreValues({{"device_video_quality_preset", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_video_quality_preset_ = std::move(devices);
  return 0;
}

bool ConfigCenter::IsAdaptiveResolutionEnabled(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_adaptive_resolution_.find(DeviceSelector(device));
  return found != device_adaptive_resolution_.end() && found->second != 0;
}

int ConfigCenter::SetAdaptiveResolutionEnabled(const std::string& device, bool enabled) {
  if (device.empty()) return -1;
  const int value = enabled ? 1 : 0;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_adaptive_resolution_.find(selector);
  if (existing != device_adaptive_resolution_.end() && existing->second == value) return 0;
  auto devices = device_adaptive_resolution_;
  devices[selector] = value;
  if (StoreValues({{"device_adaptive_resolution", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_adaptive_resolution_ = std::move(devices);
  return 0;
}

int ConfigCenter::GetSelectedDisplay(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_selected_display_.find(DeviceSelector(device));
  return found == device_selected_display_.end() ? -1 : found->second;
}

int ConfigCenter::SetSelectedDisplay(const std::string& device, int display_index) {
  if (device.empty() || display_index < 0 || display_index > 31) return -1;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_selected_display_.find(selector);
  if (existing != device_selected_display_.end() && existing->second == display_index) return 0;
  auto devices = device_selected_display_;
  devices[selector] = display_index;
  if (StoreValues({{"device_selected_display", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_selected_display_ = std::move(devices);
  return 0;
}

int ConfigCenter::GetDeviceVideoFrameRatePreference(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_video_frame_rate_.find(DeviceSelector(device));
  if (found != device_video_frame_rate_.end() && IsValidCustomVideoFrameRate(found->second)) {
    return found->second;
  }
  return video_frame_rate_preference_.load();
}

int ConfigCenter::SetDeviceVideoFrameRatePreference(const std::string& device, int fps) {
  if (!IsValidCustomVideoFrameRate(fps)) return -1;
  if (device.empty()) return SetVideoFrameRatePreference(fps);
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_video_frame_rate_.find(selector);
  const bool same_device = existing != device_video_frame_rate_.end() && existing->second == fps;
  if (same_device) return 0;
  auto devices = device_video_frame_rate_;
  devices[selector] = fps;
  if (StoreValues({{"device_video_frame_rate", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_video_frame_rate_ = std::move(devices);
  return 0;
}

bool ConfigCenter::IsWindowScaleActual(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_window_scale_actual_.find(DeviceSelector(device));
  return found != device_window_scale_actual_.end() && found->second != 0;
}

int ConfigCenter::SetWindowScaleActual(const std::string& device, bool actual) {
  if (device.empty()) return -1;
  const int value = actual ? 1 : 0;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_window_scale_actual_.find(selector);
  if (existing != device_window_scale_actual_.end() && existing->second == value) return 0;
  auto devices = device_window_scale_actual_;
  devices[selector] = value;
  if (StoreValues({{"device_window_scale_actual", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_window_scale_actual_ = std::move(devices);
  return 0;
}

bool ConfigCenter::IsWatchModeEnabled(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_watch_mode_.find(DeviceSelector(device));
  return found != device_watch_mode_.end() && found->second != 0;
}

int ConfigCenter::SetWatchModeEnabled(const std::string& device, bool enabled) {
  if (device.empty()) return -1;
  const int value = enabled ? 1 : 0;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_watch_mode_.find(selector);
  if (existing != device_watch_mode_.end() && existing->second == value) return 0;
  auto devices = device_watch_mode_;
  devices[selector] = value;
  if (StoreValues({{"device_watch_mode", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_watch_mode_ = std::move(devices);
  return 0;
}

bool ConfigCenter::IsStreamFullscreenEnabled(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_stream_fullscreen_.find(DeviceSelector(device));
  return found != device_stream_fullscreen_.end() && found->second != 0;
}

int ConfigCenter::SetStreamFullscreenEnabled(const std::string& device, bool enabled) {
  if (device.empty()) return -1;
  const int value = enabled ? 1 : 0;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_stream_fullscreen_.find(selector);
  if (existing != device_stream_fullscreen_.end() && existing->second == value) return 0;
  auto devices = device_stream_fullscreen_;
  devices[selector] = value;
  if (StoreValues({{"device_stream_fullscreen", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_stream_fullscreen_ = std::move(devices);
  return 0;
}

bool ConfigCenter::IsRemoteAudioEnabled(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_audio_enabled_.find(DeviceSelector(device));
  return found == device_audio_enabled_.end() ? true : found->second != 0;
}

int ConfigCenter::SetRemoteAudioEnabled(const std::string& device, bool enabled) {
  if (device.empty()) return -1;
  const int value = enabled ? 1 : 0;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_audio_enabled_.find(selector);
  if (existing != device_audio_enabled_.end() && existing->second == value) return 0;
  auto devices = device_audio_enabled_;
  devices[selector] = value;
  if (StoreValues({{"device_audio_enabled", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_audio_enabled_ = std::move(devices);
  return 0;
}

int ConfigCenter::GetAudioVolumePercent(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_audio_volume_percent_.find(DeviceSelector(device));
  return found == device_audio_volume_percent_.end() ? 100 : found->second;
}

int ConfigCenter::SetAudioVolumePercent(const std::string& device, int percent) {
  if (device.empty() || percent < 0 || percent > 100) return -1;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_audio_volume_percent_.find(selector);
  if (existing != device_audio_volume_percent_.end() && existing->second == percent) return 0;
  auto devices = device_audio_volume_percent_;
  devices[selector] = percent;
  if (StoreValues({{"device_audio_volume_percent", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_audio_volume_percent_ = std::move(devices);
  return 0;
}

bool ConfigCenter::IsHostMuteEnabled(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_host_mute_enabled_.find(DeviceSelector(device));
  return found != device_host_mute_enabled_.end() && found->second != 0;
}

int ConfigCenter::SetHostMuteEnabled(const std::string& device, bool enabled) {
  if (device.empty()) return -1;
  const int value = enabled ? 1 : 0;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_host_mute_enabled_.find(selector);
  if (existing != device_host_mute_enabled_.end() && existing->second == value) return 0;
  auto devices = device_host_mute_enabled_;
  devices[selector] = value;
  if (StoreValues({{"device_host_mute_enabled", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_host_mute_enabled_ = std::move(devices);
  return 0;
}

std::optional<bool> ConfigCenter::GetDevicePrivacyMode(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_privacy_mode_.find(DeviceSelector(device));
  if (found == device_privacy_mode_.end()) return std::nullopt;
  return found->second != 0;
}

int ConfigCenter::SetDevicePrivacyMode(const std::string& device, bool enabled) {
  if (device.empty()) return -1;
  const int value = enabled ? 1 : 0;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_privacy_mode_.find(selector);
  if (existing != device_privacy_mode_.end() && existing->second == value) return 0;
  auto devices = device_privacy_mode_;
  devices[selector] = value;
  if (StoreValues({{"device_privacy_mode", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_privacy_mode_ = std::move(devices);
  return 0;
}

bool ConfigCenter::IsInvertScrollEnabled(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_invert_scroll_.find(DeviceSelector(device));
  return found != device_invert_scroll_.end() && found->second != 0;
}

int ConfigCenter::SetInvertScrollEnabled(const std::string& device, bool enabled) {
  if (device.empty()) return -1;
  const int value = enabled ? 1 : 0;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_invert_scroll_.find(selector);
  if (existing != device_invert_scroll_.end() && existing->second == value) return 0;
  auto devices = device_invert_scroll_;
  devices[selector] = value;
  if (StoreValues({{"device_invert_scroll", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_invert_scroll_ = std::move(devices);
  return 0;
}

bool ConfigCenter::IsTrackpadPinchZoomEnabled(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_trackpad_pinch_zoom_.find(DeviceSelector(device));
  return found == device_trackpad_pinch_zoom_.end() ? true : found->second != 0;
}

int ConfigCenter::SetTrackpadPinchZoomEnabled(const std::string& device, bool enabled) {
  if (device.empty()) return -1;
  const int value = enabled ? 1 : 0;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_trackpad_pinch_zoom_.find(selector);
  if (existing != device_trackpad_pinch_zoom_.end() && existing->second == value) return 0;
  auto devices = device_trackpad_pinch_zoom_;
  devices[selector] = value;
  if (StoreValues({{"device_trackpad_pinch_zoom", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_trackpad_pinch_zoom_ = std::move(devices);
  return 0;
}

bool ConfigCenter::IsFloatingBallDockedRight(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_floating_ball_docked_right_.find(DeviceSelector(device));
  return found == device_floating_ball_docked_right_.end() ? true : found->second != 0;
}

int ConfigCenter::SetFloatingBallDockedRight(const std::string& device, bool docked_right) {
  if (device.empty()) return -1;
  const int value = docked_right ? 1 : 0;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_floating_ball_docked_right_.find(selector);
  if (existing != device_floating_ball_docked_right_.end() && existing->second == value) return 0;
  auto devices = device_floating_ball_docked_right_;
  devices[selector] = value;
  if (StoreValues({{"device_floating_ball_docked_right", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_floating_ball_docked_right_ = std::move(devices);
  return 0;
}

std::optional<int> ConfigCenter::GetFloatingBallPosY(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = device_floating_ball_pos_y_.find(DeviceSelector(device));
  if (found == device_floating_ball_pos_y_.end()) return std::nullopt;
  return found->second;
}

int ConfigCenter::SetFloatingBallPosY(const std::string& device, int pos_y) {
  if (device.empty() || pos_y < 12 || pos_y > 4096) return -1;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto existing = device_floating_ball_pos_y_.find(selector);
  if (existing != device_floating_ball_pos_y_.end() && existing->second == pos_y) return 0;
  auto devices = device_floating_ball_pos_y_;
  devices[selector] = pos_y;
  if (StoreValues({{"device_floating_ball_pos_y", nlohmann::json(devices).dump()}}) != 0)
    return -1;
  device_floating_ball_pos_y_ = std::move(devices);
  return 0;
}

std::vector<ConfigCenter::BitrateTierConfig> ConfigCenter::GetBitrateTiers() const {
  std::lock_guard lock(preferences_mutex_);
  if (!bitrate_tiers_.empty()) return bitrate_tiers_;
  return {
      {"自动", 0},
      {"高", 30},
      {"中", 14},
      {"低", 8},
  };
}

int ConfigCenter::SetBitrateTiers(const std::vector<BitrateTierConfig>& tiers) {
  std::lock_guard lock(preferences_mutex_);
  if (tiers.empty() || tiers.size() > kMaxBitrateTiers ||
      std::any_of(tiers.begin(), tiers.end(),
                  [](const auto& tier) { return tier.mbps < 0 || tier.mbps > 500; }) ||
      (tiers.size() == kMaxBitrateTiers &&
       std::none_of(tiers.begin(), tiers.end(),
                    [](const auto& tier) { return tier.mbps == 0; }))) {
    return -1;
  }
  auto normalized = tiers;
  NormalizeBitrateTiers(normalized);
  return CommitBitrateTiers(std::move(normalized));
}

int ConfigCenter::MoveBitrateTier(int from, int to) {
  if (from <= 0 || to <= 0) return -1;
  std::lock_guard lock(preferences_mutex_);
  auto tiers = GetBitrateTiers();
  if (from >= static_cast<int>(tiers.size()) || to >= static_cast<int>(tiers.size()))
    return -1;
  if (from == to) return 0;
  const auto begin = tiers.begin();
  if (from < to) {
    std::rotate(begin + from, begin + from + 1, begin + to + 1);
  } else {
    std::rotate(begin + to, begin + from, begin + from + 1);
  }
  return CommitBitrateTiers(std::move(tiers));
}

int ConfigCenter::CommitBitrateTiers(std::vector<BitrateTierConfig> normalized) {
  std::lock_guard lock(preferences_mutex_);
  if (normalized == bitrate_tiers_) return 0;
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
  std::lock_guard lock(preferences_mutex_);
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
  std::lock_guard lock(preferences_mutex_);
  const auto& sizes = ini_->stream_window_sizes;
  const auto it = sizes.find(DeviceSelector(device));
  if (it == sizes.end()) return std::nullopt;
  return StreamWindowSize{(*it)[0].get<int>(), (*it)[1].get<int>()};
}

int ConfigCenter::SetStreamWindowSize(const std::string& device, StreamWindowSize size) {
  if (device.empty() || !ValidStreamWindowSize(size.width, size.height)) return -1;
  std::lock_guard lock(preferences_mutex_);
  if (GetStreamWindowSize(device) == size) return 0;
  auto sizes = ini_->stream_window_sizes;
  sizes[DeviceSelector(device)] = {size.width, size.height};
  if (StoreValues({{"device_stream_window_sizes", sizes.dump()}}) != 0) return -1;
  ini_->stream_window_sizes = std::move(sizes);
  return 0;
}

bool ConfigCenter::MatchesDisplayPreferenceKey(std::string_view native, std::string_view saved) {
  return native == saved || (ValidDeviceSelector(saved) && DeviceSelector(native) == saved);
}

std::vector<DisplayResolutionPreference> ConfigCenter::GetRemoteDisplayPreferences(
    const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  const auto found = remote_display_preferences_.find(DeviceSelector(device));
  return found == remote_display_preferences_.end()
      ? std::vector<DisplayResolutionPreference>{} : found->second;
}

bool ConfigCenter::RememberRemoteDisplayPreference(
    const std::string& device, const DisplayResolutionPreference& preference) {
  if (device.empty() || !ValidDisplayResolutionPreference(preference)) return false;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  auto updated = GetRemoteDisplayPreferences(selector);
  const auto found = std::find_if(updated.begin(), updated.end(), [&](const auto& saved) {
    return MatchesDisplayPreferenceKey(preference.display_key, saved.display_key);
  });
  if (found != updated.end()) {
    if (found->resolution == preference.resolution && found->display_key == preference.display_key)
      return true;
    *found = preference;
  } else {
    if (updated.size() == kMaxResolutionDisplays) updated.erase(updated.begin());
    updated.push_back(preference);
  }
  auto devices = DisplayResolutionsJson(remote_display_preferences_);
  devices[selector] = DisplayResolutionPreferencesJson(updated);
  if (StoreValues({{"device_display_resolutions", devices.dump()}}) != 0) return false;
  remote_display_preferences_.insert_or_assign(selector, std::move(updated));
  return true;
}

bool ConfigCenter::ForgetRemoteDisplayPreference(const std::string& device,
                                                 const std::string& key) {
  if (device.empty()) return true;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  const auto found = remote_display_preferences_.find(selector);
  if (found == remote_display_preferences_.end()) return true;
  const auto matches = [&](const auto& saved) {
    return MatchesDisplayPreferenceKey(key, saved.display_key);
  };
  if (std::none_of(found->second.begin(), found->second.end(), matches)) return true;
  auto updated = found->second;
  updated.erase(std::remove_if(updated.begin(), updated.end(), matches), updated.end());
  auto devices = DisplayResolutionsJson(remote_display_preferences_);
  if (updated.empty()) devices.erase(selector);
  else devices[selector] = DisplayResolutionPreferencesJson(updated);
  if (StoreValues({{"device_display_resolutions", devices.dump()}}) != 0) return false;
  if (updated.empty()) remote_display_preferences_.erase(found);
  else found->second = std::move(updated);
  return true;
}

gallery::StreamSettings ConfigCenter::GetDeskHubStreamSettings() const {
  std::lock_guard lock(preferences_mutex_);
  return {deskhub_resolution_, deskhub_frame_rate_, deskhub_bandwidth_mbps_};
}

int ConfigCenter::SetDeskHubStreamSettings(const gallery::StreamSettings& settings) {
  if (!settings.Valid()) return -1;
  std::lock_guard lock(preferences_mutex_);
  if (settings.resolution == deskhub_resolution_ && settings.frame_rate == deskhub_frame_rate_ &&
      settings.bandwidth_mbps == deskhub_bandwidth_mbps_) return 0;
  if (StoreValues({{"deskhub_stream_settings", settings.ToJson().dump()}}) != 0) return -1;
  deskhub_resolution_ = settings.resolution;
  deskhub_frame_rate_ = settings.frame_rate;
  deskhub_bandwidth_mbps_ = settings.bandwidth_mbps;
  return 0;
}

std::string ConfigCenter::GetDeskHubWorkspace() const {
  std::lock_guard lock(preferences_mutex_);
  return ini_->GetValue(section_, "deskhub_workspace", "null");
}

int ConfigCenter::SetDeskHubWorkspace(const std::string& workspace) {
  return StoreValues({{"deskhub_workspace", workspace}});
}

std::string ConfigCenter::GetWindowLayout() const {
  std::lock_guard lock(preferences_mutex_);
  return ini_->GetValue(section_, "window_layout", "null");
}

int ConfigCenter::SetWindowLayout(const std::string& layout) {
  return StoreValues({{"window_layout", layout}});
}

std::string ConfigCenter::GetRecentConnectionAlias(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  return ini_->recent_aliases.value(device, std::string{});
}

int ConfigCenter::SetRecentConnectionAlias(const std::string& device, const std::string& alias) {
  std::lock_guard lock(preferences_mutex_);
  if (device.empty()) return -1;
  if (ini_->recent_aliases.value(device, std::string{}) == alias) return 0;
  auto updated = ini_->recent_aliases;
  if (alias.empty()) updated.erase(device);
  else updated[device] = alias;
  if (StoreValues({{"recent_connection_aliases", updated.dump()}}) != 0) return -1;
  ini_->recent_aliases = std::move(updated);
  return 0;
}

int ConfigCenter::SetPortableServicePromptSuppressed(bool suppressed) {
  std::lock_guard lock(preferences_mutex_);
  if (StoreValues({{"portable_service_prompt_suppressed", suppressed ? "true" : "false"}}) != 0)
    return -1;
  portable_service_prompt_suppressed_ = suppressed;
  return 0;
}

int ConfigCenter::SetMacPermissionPromptDismissed(bool dismissed) {
  std::lock_guard lock(preferences_mutex_);
  if (StoreValues({{"mac_permission_prompt_dismissed", dismissed ? "true" : "false"}}) != 0)
    return -1;
  mac_permission_prompt_dismissed_ = dismissed;
  return 0;
}

std::string ConfigCenter::GetDeviceConnectionMode(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  if (device.empty()) return "auto";
  const auto found = device_connection_mode_.find(DeviceSelector(device));
  return found == device_connection_mode_.end() ? std::string("auto") : found->second;
}

int ConfigCenter::SetDeviceConnectionMode(const std::string& device, const std::string& mode) {
  if (device.empty()) return -1;
  if (mode != "auto" && mode != "direct" && mode != "p2p" && mode != "relay") return -1;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  if (GetDeviceConnectionMode(selector) == mode) return 0;
  auto modes = device_connection_mode_;
  if (mode == "auto") modes.erase(selector);
  else modes[selector] = mode;
  if (StoreValues({{"device_connection_mode", nlohmann::json(modes).dump()}}) != 0) return -1;
  device_connection_mode_ = std::move(modes);
  return 0;
}

std::string ConfigCenter::GetDevicePreferredLanAddress(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  if (device.empty()) return "";
  const auto found = device_preferred_lan_address_.find(DeviceSelector(device));
  return found == device_preferred_lan_address_.end() ? std::string{} : found->second;
}

int ConfigCenter::SetDevicePreferredLanAddress(const std::string& device, const std::string& address) {
  if (device.empty() || address.size() > 255 || address.find('\0') != std::string::npos) return -1;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  if (GetDevicePreferredLanAddress(selector) == address) return 0;
  auto addrs = device_preferred_lan_address_;
  if (address.empty()) addrs.erase(selector);
  else addrs[selector] = address;
  if (StoreValues({{"device_preferred_lan_address", nlohmann::json(addrs).dump()}}) != 0) return -1;
  device_preferred_lan_address_ = std::move(addrs);
  return 0;
}

int ConfigCenter::GetDevicePreferredLanPort(const std::string& device) const {
  std::lock_guard lock(preferences_mutex_);
  if (device.empty()) return 52888;
  const auto found = device_preferred_lan_port_.find(DeviceSelector(device));
  return found == device_preferred_lan_port_.end() ? 52888 : found->second;
}

int ConfigCenter::SetDevicePreferredLanPort(const std::string& device, int port) {
  if (device.empty() || port < 1 || port > 65535) return -1;
  std::lock_guard lock(preferences_mutex_);
  const auto selector = DeviceSelector(device);
  if (GetDevicePreferredLanPort(selector) == port) return 0;
  auto ports = device_preferred_lan_port_;
  ports[selector] = port;
  if (StoreValues({{"device_preferred_lan_port", nlohmann::json(ports).dump()}}) != 0) return -1;
  device_preferred_lan_port_ = std::move(ports);
  return 0;
}

// getters

ConfigCenter::LANGUAGE ConfigCenter::GetLanguage() const { return language_; }

std::optional<ConfigCenter::UPDATE_CHANNEL> ConfigCenter::GetUpdateChannel() const {
  std::lock_guard lock(preferences_mutex_);
  return update_channel_;
}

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

ConfigCenter::SignalEndpoint ConfigCenter::GetActiveSignalEndpoint() const {
  std::lock_guard lock(preferences_mutex_);
  if (enable_self_hosted_) return {signal_server_host_, signal_server_port_, signal_server_ca_cert_};
  return {signal_server_host_default_, server_port_default_, {}};
}

std::string ConfigCenter::GetSignalServerHost() const {
  std::lock_guard lock(preferences_mutex_);
  return signal_server_host_;
}

int ConfigCenter::GetSignalServerPort() const {
  std::lock_guard lock(preferences_mutex_);
  return signal_server_port_;
}
std::string ConfigCenter::GetSignalServerCaCertPath() const {
  std::lock_guard lock(preferences_mutex_);
  return signal_server_ca_cert_;
}

std::string ConfigCenter::GetDefaultServerHost() const {
  std::lock_guard lock(preferences_mutex_);
  return signal_server_host_default_;
}

int ConfigCenter::GetDefaultSignalServerPort() const {
  std::lock_guard lock(preferences_mutex_);
  return server_port_default_;
}

bool ConfigCenter::IsSelfHosted() const {
  std::lock_guard lock(preferences_mutex_);
  return enable_self_hosted_;
}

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

bool ConfigCenter::IsMacPermissionPromptDismissed() const {
  return mac_permission_prompt_dismissed_;
}

int ConfigCenter::SetFileTransferSavePath(const std::string& path) {
  if (path.size() >= 512 || std::any_of(path.begin(), path.end(), [](unsigned char c) { return c < 32 || c == 127; })) return -1;
  std::lock_guard lock(preferences_mutex_);
  if (StoreValues({{"file_transfer_save_path", path}}) != 0) return -1;
  file_transfer_save_path_ = path;
  return 0;
}

std::string ConfigCenter::GetFileTransferSavePath() const {
  std::lock_guard lock(preferences_mutex_);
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

bool ConfigCenter::ExportPortablePreferences(std::string& payload, std::string& error) {
  return TransferPortablePreferences({}, &payload, error);
}

bool ConfigCenter::ImportPortablePreferences(std::string_view payload, std::string& error) {
  return TransferPortablePreferences(payload, nullptr, error);
}

bool ConfigCenter::ExportPortablePreferencesFile(const std::filesystem::path& path,
                                                 std::string& error) {
  std::error_code ec;
  for (const auto* name : {"remote_display_resolutions.json", "deskhub.json",
                           "deskhub.json.window", "recent_connection_aliases.json"}) {
    if (std::filesystem::equivalent(path, std::filesystem::path(config_path_).parent_path() / name, ec)) {
      error = "Choose a separate file for exported settings";
      return false;
    }
  }
  auto extension = path.extension().native();
  std::transform(extension.begin(), extension.end(), extension.begin(), [](auto c) {
    return c >= 'A' && c <= 'Z' ? static_cast<decltype(c)>(c + 'a' - 'A') : c;
  });
  if (extension != std::filesystem::path(".json").native() ||
      std::filesystem::equivalent(path, config_path_, ec)) {
    error = "Choose a separate .json file for exported settings";
    return false;
  }
  const auto status = std::filesystem::symlink_status(path, ec);
  if (status.type() != std::filesystem::file_type::not_found) {
    // A chosen destination may be a LAN identity, recent record or other
    // JSON state. Overwrite only an existing Farlink preference snapshot.
    std::string previous;
    if (ec || !std::filesystem::is_regular_file(status) ||
        !ReadPreferencesFile(path, kMaxPortablePreferencesBytes, previous, error)) {
      error = "Cannot replace selected settings file";
      return false;
    }
    const auto existing = Json::parse(previous, nullptr, false);
    if (!existing.is_object() || !existing.contains("format") ||
        existing["format"] != portable_preferences::kFormat) {
      error = "Choose a separate file for exported settings";
      return false;
    }
  }
  std::string payload;
  if (!ExportPortablePreferences(payload, error)) return false;
  if (WritePreferencesAtomically(path, payload)) return true;
  error = "Cannot write settings file";
  return false;
}

bool ConfigCenter::ImportPortablePreferencesFile(const std::filesystem::path& path,
                                                 std::string& error) {
  std::string payload;
  return ReadPreferencesFile(path, kMaxPortablePreferencesBytes, payload, error) &&
         ImportPortablePreferences(payload, error);
}

bool ConfigCenter::TransferPortablePreferences(std::string_view payload,
                                               std::string* output, std::string& error) {
  namespace prefs = portable_preferences;
  error.clear();
  try {
    Json document;
    const Json* settings = nullptr;
    if (!output) {
      prefs::Require(!payload.empty() && payload.size() <= kMaxPortablePreferencesBytes,
                     "Settings payload is empty or too large");
      document = prefs::Parse(payload);
      prefs::Require(document.is_object() && document.size() == 3 &&
                         document.contains("format") && document["format"] == prefs::kFormat &&
                         document.contains("version") && document.contains("preferences"),
                     "Invalid settings document");
      prefs::Integer(document["version"], prefs::kVersion, prefs::kVersion,
                     "Unsupported settings version");
      settings = &document["preferences"];
    }

    std::lock_guard lock(preferences_mutex_);
    prefs::Require(writable_, "Cannot use unreadable local settings");
    prefs::Codec codec(settings);
    codec.IntegerField("language", language_, 0, static_cast<int>(LANGUAGE::SYSTEM));
    codec.BooleanField("automatic_update_checks", automatic_update_checks_);
    codec.BooleanField("prefer_fast_lan_route", prefer_fast_lan_route_);
    codec.BooleanField("show_network_overlay", show_network_overlay_);
    codec.BooleanField("silent_autostart", silent_autostart_);
    codec.BooleanField("video_gap_compensation", video_gap_compensation_);
    codec.BooleanField("desktop_realtime_rate_control", desktop_realtime_rate_control_);
    codec.BooleanField("save_remote_previews", save_remote_previews_);
    if (!codec.Importing()) {
      codec.Output()["remote_preview_source"] = GetRemotePreviewSource();
    } else if (settings->contains("remote_preview_source")) {
      const auto& source = codec.Member("remote_preview_source");
      prefs::Require(source == "wallpaper" || source == "screenshot", "Invalid preview source");
      codec.Write("remote_preview_source", source.get<std::string>());
      codec.Publish(remote_preview_screenshot_, source == "screenshot");
    }
    codec.BooleanField("pause_video_when_minimized", pause_video_when_minimized_);
    if (codec.Importing()) {
      // Portable preferences intentionally carry only the built-in cover
      // choice. Local colors and paths must never leave this device.
      const auto cover = prefs::Integer(codec.Member("privacy_cover_style"), 0, 2,
                                        "Invalid privacy cover style");
      codec.Write("privacy_cover_style", PrivacyCoverStyleToString(
          static_cast<PrivacyCoverStyle>(cover)));
      const bool black = cover == static_cast<int>(PrivacyCoverStyle::kBlack);
      codec.Write("privacy_black_screen", black ? "true" : "false");
      codec.Publish(privacy_cover_style_, cover);
      codec.Publish(privacy_black_screen_, black);
    } else {
      const int cover_style = GetPrivacyCoverStyle();
      codec.Output()["privacy_cover_style"] = cover_style <=
              static_cast<int>(PrivacyCoverStyle::kWallpaper)
          ? cover_style
          : static_cast<int>(PrivacyCoverStyle::kBranded);
    }
    codec.IntegerField("video_encode_format", video_encode_format_, 0,
                       static_cast<int>(VIDEO_ENCODE_FORMAT::H265));
    codec.IntegerField("turn_mode", turn_mode_, 0, static_cast<int>(TURN_MODE::FORCE_TCP));
    codec.IntegerField("direct_start_bitrate_bps", direct_start_bitrate_bps_, 300'000, 80'000'000);
    codec.IntegerField("relay_start_bitrate_bps", relay_start_bitrate_bps_, 300'000, 80'000'000);
    codec.BooleanField("disable_receiver_padding_probing", disable_receiver_padding_probing_);
    codec.IntegerField("default_bitrate_mbps", default_bitrate_mbps_, 0, 500);
    codec.IntegerField("default_cursor_mode", default_cursor_mode_, 0, 2);
    codec.IntegerField("mouse_sensitivity_percent", mouse_sensitivity_percent_, 10, 500);
    codec.IntegerField("wheel_sensitivity_percent", legacy_wheel_sensitivity_percent_, 10, 500);
    codec.IntegerField("video_true_color_444", video_true_color_444_, 0, 1);
    codec.Scalar("video_frame_rate_preference", video_frame_rate_preference_, [](const Json& value) {
      const auto fps = prefs::Integer(value, 30, 144, "Invalid preferred frame rate");
      prefs::Require(IsValidVideoFrameRate(fps), "Invalid preferred frame rate");
      return fps;
    });

    const auto device_numbers = [&](const char* key, auto& values, int min, int max, int multiple = 1) {
      codec.Object(key, key, values, [](const auto& v) { return Json(v); },
          [&](const Json& v) { return ReadDeviceMap(v, ParseDeviceNumber(min, max, multiple), true, key); });
    };
    device_numbers("device_wheel_sensitivity", device_wheel_sensitivity_, 10, 500);
    device_numbers("device_keyboard_shortcut_mode", device_keyboard_shortcut_mode_, 0, 1);
    device_numbers("device_ctrl_cmd_swap", device_ctrl_cmd_swap_, 0, 1);
    device_numbers("device_video_bitrate_cap_bps", device_video_bitrate_cap_bps_, 0, 100'000'000, 1'000'000);
    device_numbers("device_video_quality_preset", device_video_quality_preset_, 0, 4);
    device_numbers("device_adaptive_resolution", device_adaptive_resolution_, 0, 1);
    device_numbers("device_cursor_mode", device_cursor_mode_, 0, 2);
    codec.Object("device_stream_window_sizes", "device_stream_window_sizes", ini_->stream_window_sizes,
        [](const Json& sizes) -> const Json& { return sizes; }, [](const Json& values) {
          return Json(ReadDeviceMap(values, ParseWindowSize, true, "Invalid stream window size"));
        });
    codec.Object("device_display_resolutions", "device_display_resolutions", remote_display_preferences_,
        PortableDisplayResolutionsJson, [](const Json& values) {
          return ReadDeviceMap(values, [](const Json& entries) {
            if (entries.is_array()) {
              for (const auto& entry : entries)
                prefs::Require(entry.is_object() && entry.size() == 3 &&
                               entry.contains("display_key") && entry["display_key"].is_string() &&
                               ValidDeviceSelector(entry["display_key"].get_ref<const std::string&>()),
                               "Invalid display resolution settings");
            }
            return ParseDisplayResolutions(entries);
          }, true, "Invalid display resolution settings");
        });
    codec.Object("bitrate_tiers", "video_bitrate_tiers", bitrate_tiers_,
        [&](const auto& tiers) {
          auto encoded = Json::array();
          const auto write = [&](const auto& entries) {
            for (const auto& tier : entries) encoded.push_back({{"name", tier.name}, {"mbps", tier.mbps}});
          };
          if (tiers.empty()) write(GetBitrateTiers());
          else write(tiers);
          return encoded;
        }, [](const Json& values) {
          prefs::Require(values.is_array() && !values.empty() && values.size() <= kMaxBitrateTiers,
                         "Invalid bitrate tiers");
          std::vector<BitrateTierConfig> tiers;
          tiers.reserve(values.size());
          for (const auto& row : values) {
            prefs::Require(row.is_object() && row.size() == 2, "Invalid bitrate tier");
            const auto name = row.at("name").get<std::string>();
            prefs::Require(!name.empty(), "Invalid bitrate tier name");
            const auto mbps = prefs::Integer(row.at("mbps"), 0, 500, "Invalid bitrate cap");
            prefs::Require(tiers.empty() ? mbps == 0 : mbps != 0, "Auto bitrate tier must be first");
            tiers.push_back({name, mbps});
          }
          return tiers;
        });

    codec.Object("network_overlay_config", "network_overlay_config", network_overlay_config_,
                 NetworkOverlayConfigJson, ReadPortableOverlay);
    codec.Object("network_overlay_presets", "network_overlay_presets", network_overlay_presets_,
                 NetworkOverlayPresetsJson, ReadPortableOverlayPresets);
    if (codec.Importing()) {
      const auto active = codec.Member("network_overlay_active_preset").get<std::string>();
      if (!active.empty()) {
        const auto& presets = settings->at("network_overlay_presets");
        const auto preset = std::find_if(presets.begin(), presets.end(), [&](const auto& entry) {
          return entry.at("name") == active;
        });
        prefs::Require(preset != presets.end() &&
            ReadPortableOverlay(preset->at("config")) == ReadPortableOverlay(settings->at("network_overlay_config")),
            "Active overlay preset must match the overlay layout");
      }
      const auto& wall = codec.Member("deskhub_stream_settings");
      prefs::Require(wall.is_object() && wall.size() == 3, "Invalid DeskHub stream settings");
      gallery::StreamSettings stream{
          prefs::Integer(wall.at("resolution"), 0, 7, "Invalid DeskHub resolution"),
          prefs::Integer(wall.at("frame_rate"), 0, 60, "Invalid DeskHub frame rate"),
          prefs::Integer(wall.at("bandwidth_mbps"), 2, 100, "Invalid DeskHub bandwidth")};
      prefs::Require(stream.Valid(), "Invalid DeskHub stream settings");
      codec.Write("deskhub_stream_settings", stream.ToJson().dump());
      codec.Publish(deskhub_resolution_, stream.resolution);
      codec.Publish(deskhub_frame_rate_, stream.frame_rate);
      codec.Publish(deskhub_bandwidth_mbps_, stream.bandwidth_mbps);
      codec.Write("network_overlay_active_preset", active);
      codec.Publish(active_network_overlay_preset_, active);
      codec.Write("enable_turn", settings->at("turn_mode") == 0 ? "false" : "true");
      codec.CheckComplete();
      prefs::Require(StoreValuesLocked(codec.Settings().data(), codec.Settings().size()) == 0,
                     "Cannot save local settings");
      codec.Commit();
    } else {
      auto& encoded = codec.Output();
      encoded["network_overlay_active_preset"] = active_network_overlay_preset_;
      encoded["deskhub_stream_settings"] = GetDeskHubStreamSettings().ToJson();
      auto bytes = Json{{"format", prefs::kFormat}, {"version", prefs::kVersion},
                        {"preferences", std::move(encoded)}}.dump();
      prefs::Require(bytes.size() <= kMaxPortablePreferencesBytes, "Settings payload is too large");
      *output = std::move(bytes);
    }
    return true;
  } catch (const prefs::Invalid& invalid) {
    error = invalid.what();
  } catch (const Json::exception&) {
    error = "Invalid settings document";
  }
  return false;
}

}  // namespace crossdesk

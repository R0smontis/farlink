#include <remote_action.h>
#include <display_resolution_preferences.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>

#include <nlohmann/json.hpp>

namespace crossdesk {
namespace {

using json = nlohmann::json;

json DisplayResolutionsJson(const std::vector<DisplayResolutionInfo>& displays) {
  json result = json::array();
  for (const auto& display : displays) {
    json modes = json::array();
    for (size_t i = 0; i < display.modes.size(); ++i) {
      const auto& mode = display.modes[i];
      modes.push_back({{"width", mode.width}, {"height", mode.height}});
      if (display.pixel_modes.size() == display.modes.size()) {
        const auto& pixels = display.pixel_modes[i];
        if (pixels != mode) {
          modes.back()["pixel_width"] = pixels.width;
          modes.back()["pixel_height"] = pixels.height;
        }
      }
    }
    result.push_back({{"display_id", display.display_id},
                      {"display_key", display.display_key},
                      {"width", display.current.width},
                      {"height", display.current.height}, {"modes", modes}});
    if (display.is_virtual.has_value())
      result.back()["is_virtual"] = *display.is_virtual;
    if (display.source_selectable) result.back()["source_selectable"] = true;
    if (display.scale_percent > 0) result.back()["scale_percent"] = display.scale_percent;
    if (!display.scales.empty()) result.back()["scales"] = display.scales;
    if (display.refresh_hz > 0) result.back()["refresh_hz"] = display.refresh_hz;
    if (!display.refresh_rates.empty()) result.back()["refresh_rates"] = display.refresh_rates;
  }
  return result;
}

bool ReadInteger(const json& object, const char* key, int64_t min,
                 int64_t max, int64_t& result) {
  const auto& value = object.at(key);
  if (!value.is_number_integer() ||
      (value.is_number_unsigned() && value.get<uint64_t>() > uint64_t(max)))
    return false;
  result = value.get<int64_t>();
  return result >= min && result <= max;
}

bool ReadVirtualMode(const json& value, SessionVirtualMode& mode) {
  if (!value.is_array() || value.size() != mode.size()) return false;
  for (size_t i = 0; i < mode.size(); ++i) {
    if (!value[i].is_number_integer() || value[i] < 1 || value[i] > 32768) return false;
    mode[i] = value[i].get<int>();
  }
  return ValidVirtualMode(mode);
}

bool ReadResolution(const json& object, DisplayResolution& result) {
  int64_t width = 0, height = 0;
  if (!ReadInteger(object, "width", 1, 32768, width) ||
      !ReadInteger(object, "height", 1, 32768, height)) return false;
  result = {int(width), int(height)};
  return true;
}

bool ReadDisplayKey(const json& object, int& id, std::string& key) {
  int64_t index = 0;
  if (!ReadInteger(object, "display_id", 0, kMaxResolutionDisplays - 1, index))
    return false;
  key = object.at("display_key").get<std::string>();
  if (key.empty() || key.size() > 1024 || key.find('\0') != std::string::npos)
    return false;
  id = int(index);
  return true;
}

bool ReadDisplayResolutions(const json& values,
                            std::vector<DisplayResolutionInfo>& result) {
  result.clear();
  if (!values.is_array() || values.size() > kMaxResolutionDisplays) return false;
  for (const auto& value : values) {
    DisplayResolutionInfo display;
    if (!ReadDisplayKey(value, display.display_id, display.display_key) ||
        !ReadResolution(value, display.current)) return false;
    if (std::any_of(result.begin(), result.end(), [&](const auto& existing) {
          return existing.display_id == display.display_id;
        })) return false;
    const auto kind = value.find("is_virtual");
    if (kind != value.end() && kind->is_boolean())
      display.is_virtual = kind->get<bool>();
    display.source_selectable = value.contains("source_selectable") &&
                                value["source_selectable"] == true;
    if (value.contains("scale_percent")) {
      int64_t percent = 0;
      if (!ReadInteger(value, "scale_percent", 25, 500, percent)) return false;
      display.scale_percent = static_cast<int>(percent);
    }
    if (const auto scales = value.find("scales"); scales != value.end()) {
      if (!display.source_selectable || !display.scale_percent || !scales->is_array() ||
          scales->size() > 32) return false;
      for (const auto& scale : *scales) {
        if (!scale.is_number_integer() || scale < 25 || scale > 500) return false;
        display.scales.push_back(scale.get<int>());
      }
    }
    if (value.contains("refresh_hz")) {
      int64_t hz = 0;
      if (!ReadInteger(value, "refresh_hz", 1, 1000, hz)) return false;
      display.refresh_hz = static_cast<int>(hz);
    }
    if (const auto rates = value.find("refresh_rates"); rates != value.end()) {
      if (!rates->is_array() || rates->size() > 64) return false;
      for (const auto& hz : *rates) {
        if (!hz.is_number_integer() || hz < 1 || hz > 1000) return false;
        display.refresh_rates.push_back(hz.get<int>());
      }
    }
    const auto& modes = value.at("modes");
    if (!modes.is_array() || modes.size() > kMaxDisplayResolutionModes) return false;
    for (const auto& mode : modes) {
      DisplayResolution parsed;
      if (!ReadResolution(mode, parsed)) return false;
      int64_t width = 0, height = 0;
      const bool have_pixels = mode.contains("pixel_width") || mode.contains("pixel_height");
      if (have_pixels && (!ReadInteger(mode, "pixel_width", 1, 32768, width) ||
                          !ReadInteger(mode, "pixel_height", 1, 32768, height))) return false;
      if (std::find(display.modes.begin(), display.modes.end(), parsed) != display.modes.end()) continue;
      if (have_pixels && display.pixel_modes.empty()) display.pixel_modes = display.modes;
      if (have_pixels || !display.pixel_modes.empty())
        display.pixel_modes.push_back(have_pixels ? DisplayResolution{int(width), int(height)} : parsed);
      display.modes.push_back(parsed);
    }
    result.push_back(std::move(display));
  }
  return true;
}

void ResetHostInfo(HostInfo& info) {
  info.host_name[0] = '\0';
  info.host_name_size = 0;
  info.app_version[0] = '\0';
  info.capture_method[0] = '\0';
  info.platform = HostPlatform::Unknown;
  info.display_list = nullptr;
  info.display_num = 0;
  info.left = nullptr;
  info.top = nullptr;
  info.right = nullptr;
  info.bottom = nullptr;
  info.supports_privacy_screen = false;
  info.supports_session_virtual_display = false;
  info.supports_native_virtual_mode = false;
  info.session_virtual_display_limit = 0;
  info.supports_display_mode_restore = false;
  info.supports_video_settings = false;
  info.supports_video_codec_status = false;
  info.supports_text_input = false;
  info.supports_deskhub_preview = false;
  info.data_only = false;
  info.supports_deskhub_resolution = false;
  info.supports_deskhub_fps15 = false;
  info.supports_deskhub_bandwidth = false;
  info.supports_high_bitrate = false;
  info.supports_high_fps = false;
  info.supports_file_browser = false;
  info.supports_file_pause = false;
  info.supports_lan_file_stream = false;
  info.supports_shell_file_drag = false;
  info.supports_file_clipboard = false;
  info.file_clipboard_version = 0;
  info.supports_relative_mouse = false;
  info.trackpad_backend = 0;
  info.supports_clipboard_image = false;
  info.supports_clipboard_image_ack = false;
  info.mac_address[0] = '\0';
  info.supports_host_mute = false;
  info.accepts_host_mute_status = false;
  info.supports_port_forward = false;
  info.supports_settings_sync = false;
  info.supports_binary_input = false;
  info.supports_mouse_side_buttons = false;
  info.supports_cursor_modes = false;
  info.supports_cursor_image = false;
  info.supports_cursor_motion = false;
  info.voice_route = 0;
  info.gamepad_ticket = 0;
  info.supports_microphone_playback = false;
  info.microphone_playback_allowed = false;
  info.true_color_444_ready = false;
  info.supports_super_screen = false;
  info.supports_power_actions = false;
}

void CopyHostName(HostInfo& info, const std::string& host_name) {
  std::size_t size = std::min(
      {host_name.size(), host_name.find('\0'), sizeof(info.host_name) - 1});
  // Keep the fixed-size UTF-8 field from ending inside a multibyte character.
  while (size > 0 && size < host_name.size() &&
         (static_cast<unsigned char>(host_name[size]) & 0xC0) == 0x80) {
    --size;
  }
  std::memcpy(info.host_name, host_name.data(), size);
  info.host_name[size] = '\0';
  info.host_name_size = size;
}

bool AllocateHostDisplays(HostInfo& info, std::size_t count) {
  if (count == 0) return true;

  info.display_list = static_cast<char**>(std::calloc(count, sizeof(char*)));
  info.left = static_cast<int*>(std::malloc(count * sizeof(int)));
  info.top = static_cast<int*>(std::malloc(count * sizeof(int)));
  info.right = static_cast<int*>(std::malloc(count * sizeof(int)));
  info.bottom = static_cast<int*>(std::malloc(count * sizeof(int)));
  return info.display_list && info.left && info.top && info.right &&
         info.bottom;
}

char* DuplicateString(const std::string& value) {
  char* copy = static_cast<char*>(std::malloc(value.size() + 1));
  if (copy == nullptr) return nullptr;
  std::memcpy(copy, value.data(), value.size());
  copy[value.size()] = '\0';
  return copy;
}

}  // namespace

bool ParseDisplayResolutionPreferences(
    const std::string& text, std::vector<DisplayResolutionPreference>& result) {
  return text.size() <= 65536 &&
      ReadDisplayResolutionPreferences(json::parse(text, nullptr, false), result);
}

const char* HostPlatformName(HostPlatform platform) {
  switch (platform) {
    case HostPlatform::Windows: return "windows";
    case HostPlatform::MacOS: return "macos";
    case HostPlatform::Linux: return "linux";
    case HostPlatform::IOS: return "ios";
    case HostPlatform::Android: return "android";
    case HostPlatform::HarmonyOS: return "harmonyos";
    default: return "unknown";
  }
}

HostPlatform ParseHostPlatform(const std::string& platform) {
  if (platform == "windows") return HostPlatform::Windows;
  if (platform == "macos") return HostPlatform::MacOS;
  if (platform == "linux") return HostPlatform::Linux;
  if (platform == "ios") return HostPlatform::IOS;
  if (platform == "android") return HostPlatform::Android;
  if (platform == "harmonyos") return HostPlatform::HarmonyOS;
  return HostPlatform::Unknown;
}

RemoteAction MakeHostInformation(const std::string& host_name,
                                 const std::vector<HostDisplay>& displays,
                                 bool supports_privacy_screen,
                                 const std::string& app_version,
                                 HostPlatform platform) {
  RemoteAction action{};
  action.type = ControlType::host_infomation;
  ResetHostInfo(action.i);

  const std::size_t count = displays.size();
  if (AllocateHostDisplays(action.i, count)) {
    action.i.display_num = count;
    for (std::size_t index = 0; index < count; ++index) {
      const HostDisplay& display = displays[index];
      action.i.display_list[index] = DuplicateString(display.name);
      action.i.left[index] = display.left;
      action.i.top[index] = display.top;
      action.i.right[index] = display.right;
      action.i.bottom[index] = display.bottom;
    }
  } else {
    FreeRemoteAction(action);
  }

  action.i.supports_privacy_screen = supports_privacy_screen;
  action.i.platform = platform;
  CopyHostName(action.i, host_name);
  // Never advertise a truncated version as a different, valid release.
  if (app_version.size() < sizeof(action.i.app_version) &&
      app_version.find('\0') == std::string::npos) {
    std::memcpy(action.i.app_version, app_version.c_str(), app_version.size() + 1);
  }
  return action;
}

std::string RemoteAction::to_json() const { return ToJson(*this); }

bool RemoteAction::from_json(const std::string& json_string) {
  RemoteAction temporary{};
  if (!FromJson(json_string, temporary)) return false;
  *this = temporary;
  return true;
}

std::string RemoteAction::ToJson(const RemoteAction& action) {
  if (action.type == ControlType::invalid) return {};

  json object;
  object["type"] = action.type;
  switch (action.type) {
    case ControlType::mouse:
      object["mouse"] = {{"x", action.m.x},
                         {"y", action.m.y},
                         {"s", action.m.s},
                         {"flag", action.m.flag}};
      // dx/dy are optional keys so legacy receivers (which ignore unknown
      // keys) parse the same object as before; they are meaningful only for
      // move_relative, which capability gating keeps off legacy hosts.
      if (action.m.flag == MouseFlag::move_relative) {
        object["mouse"]["dx"] = action.m.dx;
        object["mouse"]["dy"] = action.m.dy;
      }
      if (action.m.position == MousePosition::current) {
        object["mouse"]["position"] = "current";
      }
      break;
    case ControlType::text_input:
      if (action.text.empty() || action.text.size() > kMaxTextInputBytes ||
          action.text.find('\0') != std::string::npos) return {};
      object["text"] = action.text;
      break;
    case ControlType::keyboard:
      object["keyboard"] = {{"key_value", action.k.key_value},
                            {"scan_code", action.k.scan_code},
                            {"extended", action.k.extended},
                            {"flag", action.k.flag}};
      break;
    case ControlType::keyboard_state: {
      json keys = json::array();
      const std::size_t pressed_count =
          std::min(action.ks.pressed_count, kMaxKeyboardStateKeys);
      for (std::size_t index = 0; index < pressed_count; ++index) {
        keys.push_back(
            {{"key_value", action.ks.pressed_keys[index].key_value},
             {"scan_code", action.ks.pressed_keys[index].scan_code},
             {"extended", action.ks.pressed_keys[index].extended}});
      }
      object["keyboard_state"] =
          {{"seq", action.ks.seq}, {"pressed_keys", keys}};
      break;
    }
    case ControlType::cursor_state: {
      json cs =
          {{"seq", action.cs.seq},
           {"visible", action.cs.visible},
           {"shape", static_cast<int>(action.cs.shape)},
           {"position_valid", action.cs.position_valid},
           {"x", action.cs.x},
           {"y", action.cs.y},
           {"visual_offset_x", action.cs.visual_offset_x},
           {"visual_offset_y", action.cs.visual_offset_y},
           {"display_id", action.cs.display_id},
           {"position_update", action.cs.position_update},
           {"render_mode", static_cast<int>(action.cs.render_mode)},
           {"hidden_reason", static_cast<int>(action.cs.hidden_reason)}};
      if (action.cs.image_hash != 0 &&
          action.cs.image_width > 0 && action.cs.image_width <= kMaxCursorImageDim &&
          action.cs.image_height > 0 && action.cs.image_height <= kMaxCursorImageDim) {
        cs["image_hash"] = action.cs.image_hash;
        cs["image_width"] = action.cs.image_width;
        cs["image_height"] = action.cs.image_height;
        cs["hotspot_x"] = action.cs.hotspot_x;
        cs["hotspot_y"] = action.cs.hotspot_y;
        const float scale =
            (std::isfinite(action.cs.image_scale) && action.cs.image_scale >= 0.25f &&
             action.cs.image_scale <= 8.0f)
                ? action.cs.image_scale
                : 1.0f;
        cs["image_scale"] = scale;
        if (!action.cursor_image_rgba_rle_b64.empty() &&
            action.cursor_image_rgba_rle_b64.size() <= kMaxCursorImageEncodedBytes) {
          cs["image_rgba_rle_b64"] = action.cursor_image_rgba_rle_b64;
        }
      }
      object["cursor_state"] = std::move(cs);
      break;
    }
    case ControlType::video_codec_status:
      object["video_codec"] = {{"encoder", action.vcs.encoder}};
      break;
    case ControlType::microphone_request:
    case ControlType::microphone_status:
      object["microphone"] = {{"id", action.microphone.id}};
      if (action.type == ControlType::microphone_request) {
        object["microphone"]["enable"] = action.microphone.enable;
      } else {
        auto& voice = object["microphone"];
        const auto reply = action.microphone.reply;
        voice["reply"] = reply;
        if (reply == MicrophoneReply::cable_input_silent ||
            reply == MicrophoneReply::cable_output_silent ||
            reply == MicrophoneReply::cable_app_silent) {
          voice["reply"] = MicrophoneReply::no_output;
          voice["silent"] = reply == MicrophoneReply::cable_input_silent ? "input" :
                            reply == MicrophoneReply::cable_output_silent ? "output" : "app";
        }
      }
      break;
    case ControlType::super_screen_disconnect:
    case ControlType::super_screen_disconnect_status: {
      const auto& v = action.super_screen;
      if (!v.request_id) return {};
      object["super_screen"] = {{"request_id", v.request_id},
                                {"keep_on_disconnect", v.keep_on_disconnect}};
      if (action.type == ControlType::super_screen_disconnect_status)
        object["super_screen"]["accepted"] = v.accepted;
      break;
    }
    case ControlType::super_screen:
    case ControlType::super_screen_status: {
      const auto& v = action.super_screen;
      // Zero is reserved for the host's unsolicited active-session snapshot.
      if ((!v.request_id && (action.type != ControlType::super_screen_status ||
                             !v.enabled || !v.accepted)) ||
          v.driver.size() > 64 || v.error.size() > 256 ||
          v.driver.find('\0') != std::string::npos ||
          v.error.find('\0') != std::string::npos ||
          v.applied_width < 0 || v.applied_width > 16384 ||
          v.applied_height < 0 || v.applied_height > 16384 ||
          v.applied_fps < 0 || v.applied_fps > 1000) return {};
      if (action.type == ControlType::super_screen) {
        if (v.accepted || v.applied_width || v.applied_height || v.applied_fps ||
            !v.driver.empty() || !v.error.empty() ||
            (v.enabled && (v.width < 2 || v.width > 16384 || v.height < 2 ||
                           v.height > 16384 || !IsValidSuperScreenRefresh(v.fps))) ||
            (!v.enabled && (v.width || v.height || v.fps))) return {};
      } else {
        if ((v.enabled && v.accepted &&
             (v.applied_width < 2 || v.applied_height < 2 ||
              v.applied_fps < 1)) ||
            (!v.enabled && v.accepted &&
             (v.applied_width || v.applied_height || v.applied_fps))) return {};
      }
      object["super_screen"] = {{"request_id", v.request_id},
                                {"enabled", v.enabled},
                                {"width", v.width}, {"height", v.height},
                                {"fps", v.fps}};
      // Old peers reject non-tier FPS. Only explicitly tagged display timings
      // extend that contract, leaving untagged legacy validation intact.
      if (v.enabled && !IsValidVideoFrameRate(v.fps))
        object["super_screen"]["refresh_hz"] = v.fps;
      if (v.keep_on_disconnect) object["super_screen"]["keep_on_disconnect"] = true;
      if (action.type == ControlType::super_screen_status) {
        object["super_screen"].update({{"accepted", v.accepted},
                                       {"applied_width", v.applied_width},
                                       {"applied_height", v.applied_height},
                                       {"applied_fps", v.applied_fps},
                                       {"driver", v.driver},
                                       {"error", v.error}});
      }
      break;
    }
    case ControlType::session_virtual_display:
    case ControlType::session_virtual_display_status: {
      const auto& v = action.virtual_display;
      // Zero identifies a host-initiated lease restoration, never a command
      // or the completion of a locally pending create/release.
      if ((!v.request_id && (action.type != ControlType::session_virtual_display_status ||
                             !v.create || !v.accepted || v.display_key.empty())) ||
          v.display_key.size() > 1024) return {};
      object["virtual_display"] = {{"request_id", v.request_id}, {"create", v.create},
                                   {"display_key", v.display_key}};
      if (v.mode && action.type == ControlType::session_virtual_display) {
        if (!v.create || !ValidVirtualMode(*v.mode)) return {};
        object["virtual_display"]["mode"] = *v.mode;
      }
      if (!v.request_id) object["virtual_display"]["restored"] = true;
      if (action.type == ControlType::session_virtual_display_status)
        object["virtual_display"]["accepted"] = v.accepted;
      break;
    }
    case ControlType::restore_display_resolution:
    case ControlType::restore_display_resolution_status:
    case ControlType::display_scale:
    case ControlType::display_scale_status:
    case ControlType::display_resolution:
    case ControlType::display_resolution_status: {
      const auto& change = action.resolution_change;
      if (!ValidDisplayResolution(change.resolution) || change.request_id == 0 ||
          change.display_id < 0 || change.display_id >= kMaxResolutionDisplays ||
          change.display_key.empty() || change.display_key.size() > 1024 ||
          change.display_key.find('\0') != std::string::npos) return {};
      object["display_resolution"] = {
          {"display_id", change.display_id}, {"display_key", change.display_key},
          {"width", change.resolution.width}, {"height", change.resolution.height},
          {"request_id", change.request_id}, {"accepted", change.accepted}};
      if (action.type == ControlType::display_scale || action.type == ControlType::display_scale_status) {
        if (change.scale_percent < 25 || change.scale_percent > 500) return {};
        object["display_resolution"]["scale_percent"] = change.scale_percent;
      }
      if ((action.type == ControlType::display_resolution ||
           action.type == ControlType::display_resolution_status) &&
          change.refresh_hz > 0) {
        if (change.refresh_hz > 1000) return {};
        object["display_resolution"]["refresh_hz"] = change.refresh_hz;
      }
      if (action.type == ControlType::display_resolution_status ||
          action.type == ControlType::display_scale_status ||
          action.type == ControlType::restore_display_resolution_status)
        object["display_resolutions"] = DisplayResolutionsJson(action.display_resolutions);
      break;
    }
    case ControlType::video_settings:
    case ControlType::video_settings_status:
      if (!ValidVideoSettings(action.vs)) return {};
      object["video_settings"] = {{"quality", action.vs.quality},
                                  {"frame_rate", action.vs.frame_rate},
                                  {"preference", action.vs.preference},
                                  {"request_id", action.vs.request_id},
                                  {"accepted", action.vs.accepted}};
      if (action.vs.adaptive_resolution ==
          static_cast<uint8_t>(VideoAdaptiveResolutionMode::kDisabled)) {
        object["video_settings"]["adaptive_resolution"] = false;
      } else if (action.vs.adaptive_resolution ==
                 static_cast<uint8_t>(VideoAdaptiveResolutionMode::kEnabled)) {
        object["video_settings"]["adaptive_resolution"] = true;
      }
      break;
    case ControlType::audio_capture:
      object["audio_capture"] = action.a;
      break;
    case ControlType::host_mute:
      object["host_mute"] = action.a;
      break;
    case ControlType::host_mute_status:
      if (action.host_mute_state > HostMuteState::muted) return {};
      object["host_mute_status"] = static_cast<int>(action.host_mute_state);
      break;
    case ControlType::cursor_mode_request: {
      const int mode = static_cast<int>(action.cursor_mode);
      if (mode < static_cast<int>(CursorMode::smart) ||
          mode > static_cast<int>(CursorMode::host))
        return {};
      object["cursor_mode_request"] = {{"mode", mode}};
      break;
    }
    case ControlType::cursor_mode_state: {
      const int mode = static_cast<int>(action.cursor_mode);
      if (mode < static_cast<int>(CursorMode::smart) ||
          mode > static_cast<int>(CursorMode::host))
        return {};
      object["cursor_mode_state"] = {{"mode", mode},
                                     {"embedded", action.cursor_embedded}};
      break;
    }
    case ControlType::select_display_source:
    case ControlType::display_source_status: {
      const auto& source = action.resolution_change;
      if (source.display_id < 0 || source.display_id >= kMaxResolutionDisplays ||
          source.display_key.empty() || source.display_key.size() > 1024 ||
          source.display_key.find('\0') != std::string::npos || !source.request_id) return {};
      object["display_id"] = source.display_id;
      object["display_key"] = source.display_key;
      object["request_id"] = source.request_id;
      if (action.type == ControlType::display_source_status) object["accepted"] = source.accepted;
      break;
    }
    case ControlType::display_id:
      object["display_id"] = action.d;
      break;
    case ControlType::service_status:
      object["service_status"] =
          {{"available", action.ss.available},
           {"interactive_stage", action.ss.interactive_stage}};
      break;
    case ControlType::service_command:
      object["service_command"] = {{"flag", action.c.flag}};
      break;
    case ControlType::privacy_command:
      object["privacy_command"] = {{"flag", action.pc.flag},
                                   {"block_local_input", action.pc.block_local_input}};
      break;
    case ControlType::privacy_status:
      object["privacy_status"] = {{"state", action.ps.state},
          {"supported", action.ps.supported},
          {"input_block_supported", action.ps.input_block_supported},
          {"overlay_active", action.ps.overlay_active},
          {"input_blocked", action.ps.input_blocked},
          {"remote_paused", action.ps.remote_paused},
          {"revision", action.ps.revision}, {"reason", action.ps.reason},
          {"local_unlock_revision", action.ps.local_unlock_revision}};
      break;
    case ControlType::host_infomation: {
      json displays = json::array();
      for (std::size_t index = 0; index < action.i.display_num; ++index) {
        displays.push_back(
            {{"name", action.i.display_list ? action.i.display_list[index]
                                             : ""},
             {"left", action.i.left ? action.i.left[index] : 0},
             {"top", action.i.top ? action.i.top[index] : 0},
             {"right", action.i.right ? action.i.right[index] : 0},
             {"bottom", action.i.bottom ? action.i.bottom[index] : 0}});
      }
      object["host_info"] = {
          {"host_name", action.i.host_name},
          {"app_version", action.i.app_version},
          {"capture_method", action.i.capture_method},
          {"platform", HostPlatformName(action.i.platform)},
          {"display_num", action.i.display_num},
          {"displays", displays},
          {"supports_privacy_screen", action.i.supports_privacy_screen},
          {"supports_session_virtual_display", action.i.supports_session_virtual_display},
          {"supports_display_mode_restore", action.i.supports_display_mode_restore},
          {"supports_super_screen", action.i.supports_super_screen},
          {"supports_power_actions", action.i.supports_power_actions},
          {"voice_route", action.i.voice_route},
          {"gamepad_ticket", action.i.gamepad_ticket},
          {"supports_microphone_playback", action.i.supports_microphone_playback},
          {"microphone_playback_allowed", action.i.microphone_playback_allowed},
          {"true_color_444_ready", action.i.true_color_444_ready},
          {"supports_video_settings", action.i.supports_video_settings},
          {"supports_video_codec_status", action.i.supports_video_codec_status},
          {"supports_text_input", action.i.supports_text_input},
          {"supports_deskhub_preview", action.i.supports_deskhub_preview},
          {"supports_deskhub_resolution", action.i.supports_deskhub_resolution},
          {"supports_deskhub_fps15", action.i.supports_deskhub_fps15},
          {"supports_deskhub_bandwidth", action.i.supports_deskhub_bandwidth},
          {"supports_high_bitrate", action.i.supports_high_bitrate},
          {"supports_high_fps", action.i.supports_high_fps},
          {"supports_file_browser", action.i.supports_file_browser},
          {"supports_file_pause", action.i.supports_file_pause},
          {"lan_file_stream", action.i.supports_lan_file_stream},
          {"supports_shell_file_drag", action.i.supports_shell_file_drag},
          {"supports_file_clipboard", action.i.supports_file_clipboard},
          {"file_clipboard_version", action.i.file_clipboard_version},
          {"supports_relative_mouse", action.i.supports_relative_mouse},
          {"trackpad_backend", action.i.trackpad_backend},
          {"supports_clipboard_image", action.i.supports_clipboard_image},
          {"supports_clipboard_image_ack", action.i.supports_clipboard_image_ack},
          {"supports_host_mute", action.i.supports_host_mute},
          {"accepts_host_mute_status", action.i.accepts_host_mute_status},
          {"supports_port_forward", action.i.supports_port_forward},
          {"supports_settings_sync", action.i.supports_settings_sync},
          {"supports_binary_input", action.i.supports_binary_input},
          {"supports_mouse_side_buttons", action.i.supports_mouse_side_buttons},
          {"supports_cursor_modes", action.i.supports_cursor_modes},
          {"supports_cursor_motion", action.i.supports_cursor_motion},
          {"supports_cursor_image", action.i.supports_cursor_image}};
      if (action.i.supports_session_virtual_display) {
        if (action.i.supports_native_virtual_mode)
          object["host_info"]["supports_native_virtual_mode"] = true;
        if (action.i.session_virtual_display_limit)
          object["host_info"]["virtual_display_limit"] = action.i.session_virtual_display_limit;
        if (!action.session_virtual_modes.empty())
          object["host_info"]["virtual_display_modes"] = action.session_virtual_modes;
      }
      // privacy-sensitive paths never carry a meaningless key.
      if (action.i.data_only) object["host_info"]["data_only"] = true;
      if (action.i.mac_address[0] != '\0')
        object["host_info"]["mac_address"] = action.i.mac_address;
      if (!action.display_resolutions.empty())
        object["host_info"]["display_resolutions"] =
            DisplayResolutionsJson(action.display_resolutions);
      if (!action.preferred_display_resolutions.empty())
        object["host_info"]["preferred_display_resolutions"] =
            DisplayResolutionPreferencesJson(action.preferred_display_resolutions);
      break;
    }
    case ControlType::invalid:
    default:
      return {};
  }
  return object.dump();
}

bool RemoteAction::FromJson(const std::string& json_string,
                            RemoteAction& output) {
  bool owns_host_info = false;
  try {
    const json object = json::parse(json_string);
    output.display_resolutions.clear();
    output.session_virtual_modes.clear();
    output.preferred_display_resolutions.clear();
    output.cursor_image_rgba_rle_b64.clear();
    output.type = static_cast<ControlType>(object.at("type").get<int>());
    switch (output.type) {
      case ControlType::microphone_request:
      case ControlType::microphone_status: {
        const auto& value = object.at("microphone");
        int64_t id = 0;
        if (!ReadInteger(value, "id", 1, UINT32_MAX, id)) return false;
        output.microphone = {};
        output.microphone.id = static_cast<uint32_t>(id);
        if (output.type == ControlType::microphone_request) {
          const auto& enable = value.at("enable");
          if (!enable.is_boolean()) return false;
          output.microphone.enable = enable.get<bool>();
        } else {
          int64_t reply = 0;
          if (!ReadInteger(value, "reply", 0, static_cast<int>(MicrophoneReply::not_allowed), reply))
            return false;
          output.microphone.reply = static_cast<MicrophoneReply>(reply);
          if (output.microphone.reply == MicrophoneReply::no_output && value.contains("silent")) {
            const auto& reason = value.at("silent");
            if (reason == "input") output.microphone.reply = MicrophoneReply::cable_input_silent;
            if (reason == "output") output.microphone.reply = MicrophoneReply::cable_output_silent;
            if (reason == "app") output.microphone.reply = MicrophoneReply::cable_app_silent;
          }
        }
        break;
      }
      case ControlType::super_screen_disconnect:
      case ControlType::super_screen_disconnect_status: {
        const auto& value = object.at("super_screen");
        int64_t id = 0;
        if (!ReadInteger(value, "request_id", 1, UINT32_MAX, id) ||
            !value.contains("keep_on_disconnect") ||
            !value.at("keep_on_disconnect").is_boolean()) return false;
        auto& screen = output.super_screen;
        screen = {};
        screen.request_id = static_cast<uint32_t>(id);
        screen.keep_on_disconnect = value.at("keep_on_disconnect").get<bool>();
        if (output.type == ControlType::super_screen_disconnect_status) {
          if (!value.at("accepted").is_boolean()) return false;
          screen.accepted = value.at("accepted").get<bool>();
        }
        break;
      }
      case ControlType::super_screen:
      case ControlType::super_screen_status: {
        const auto& value = object.at("super_screen");
        int64_t id = 0, width = 0, height = 0, fps = 0;
        if (!ReadInteger(value, "request_id", 0, UINT32_MAX, id) ||
            !ReadInteger(value, "width", 0, 16384, width) ||
            !ReadInteger(value, "height", 0, 16384, height) ||
            !ReadInteger(value, "fps", 0, 1000, fps)) return false;
        auto& screen = output.super_screen;
        screen = {};
        screen.request_id = static_cast<uint32_t>(id);
        screen.enabled = value.at("enabled").get<bool>();
        screen.width = static_cast<int>(width);
        screen.height = static_cast<int>(height);
        screen.fps = static_cast<int>(fps);
        if (value.contains("keep_on_disconnect")) {
          if (!value.at("keep_on_disconnect").is_boolean()) return false;
          screen.keep_on_disconnect = value.at("keep_on_disconnect").get<bool>();
        }
        const bool timed = value.contains("refresh_hz");
        int64_t refresh = 0;
        if (timed && (!ReadInteger(value, "refresh_hz", 1, 1000, refresh) ||
                      !screen.enabled || refresh != fps)) return false;
        if (output.type == ControlType::super_screen) {
          if (!id || (screen.enabled &&
               (screen.width < 2 || screen.height < 2 ||
                (!timed && !IsValidVideoFrameRate(screen.fps)))) ||
              (!screen.enabled &&
               (screen.width || screen.height || screen.fps))) return false;
        } else {
          const auto& accepted = value.at("accepted");
          if (!accepted.is_boolean()) return false;
          screen.accepted = accepted.get<bool>();
          if (!id && (!screen.enabled || !screen.accepted)) return false;
          int64_t applied_width = 0, applied_height = 0, applied_fps = 0;
          if (!ReadInteger(value, "applied_width", 0, 16384, applied_width) ||
              !ReadInteger(value, "applied_height", 0, 16384, applied_height) ||
              !ReadInteger(value, "applied_fps", 0, 1000, applied_fps)) return false;
          screen.applied_width = static_cast<int>(applied_width);
          screen.applied_height = static_cast<int>(applied_height);
          screen.applied_fps = static_cast<int>(applied_fps);
          if (!value.at("driver").is_string() || !value.at("error").is_string())
            return false;
          screen.driver = value.at("driver").get<std::string>();
          screen.error = value.at("error").get<std::string>();
          if (screen.driver.size() > 64 || screen.error.size() > 256 ||
              screen.driver.find('\0') != std::string::npos ||
              screen.error.find('\0') != std::string::npos ||
              (screen.enabled && screen.accepted &&
               (screen.applied_width < 2 || screen.applied_height < 2 ||
                screen.applied_fps < 1)) ||
              (!screen.enabled && screen.accepted &&
               (screen.applied_width || screen.applied_height ||
                screen.applied_fps))) return false;
        }
        break;
      }
      case ControlType::session_virtual_display:
      case ControlType::session_virtual_display_status: {
        const auto& value = object.at("virtual_display");
        int64_t id = 0;
        if (!ReadInteger(value, "request_id", 0, UINT32_MAX, id)) return false;
        auto& v = output.virtual_display;
        v.request_id = uint32_t(id);
        v.create = value.at("create").get<bool>();
        v.mode.reset();
        if (value.contains("mode")) {
          SessionVirtualMode mode{};
          if (!v.create || output.type != ControlType::session_virtual_display ||
              !ReadVirtualMode(value.at("mode"), mode)) return false;
          v.mode = mode;
        }
        v.display_key = value.at("display_key").get<std::string>();
        v.accepted = output.type == ControlType::session_virtual_display_status && value.at("accepted").get<bool>();
        if (!id && (!v.create || !v.accepted || !value.value("restored", false))) return false;
        if (v.display_key.size() > 1024 || v.display_key.find('\0') != std::string::npos ||
            (!v.create && v.display_key.empty()) ||
            (v.create && (v.accepted == v.display_key.empty()))) return false;
        break;
      }
      case ControlType::restore_display_resolution:
      case ControlType::restore_display_resolution_status:
      case ControlType::display_scale:
      case ControlType::display_scale_status:
      case ControlType::display_resolution:
      case ControlType::display_resolution_status: {
        const auto& value = object.at("display_resolution");
        auto& change = output.resolution_change;
        int64_t request_id = 0;
        if (!ReadDisplayKey(value, change.display_id, change.display_key) ||
            !ReadResolution(value, change.resolution) ||
            !ReadInteger(value, "request_id", 1, UINT32_MAX, request_id)) return false;
        change.request_id = uint32_t(request_id);
        change.accepted = false;
        change.scale_percent = 0;
        change.refresh_hz = 0;
        change.restore = output.type == ControlType::restore_display_resolution ||
                         output.type == ControlType::restore_display_resolution_status;
        if (output.type == ControlType::display_scale || output.type == ControlType::display_scale_status) {
          int64_t percent = 0;
          if (!ReadInteger(value, "scale_percent", 25, 500, percent)) return false;
          change.scale_percent = static_cast<int>(percent);
        }
        if ((output.type == ControlType::display_resolution ||
             output.type == ControlType::display_resolution_status) &&
            value.contains("refresh_hz")) {
          int64_t hz = 0;
          if (!ReadInteger(value, "refresh_hz", 1, 1000, hz)) return false;
          change.refresh_hz = static_cast<int>(hz);
        }
        if (output.type == ControlType::display_resolution_status ||
            output.type == ControlType::display_scale_status ||
            output.type == ControlType::restore_display_resolution_status) {
          change.accepted = value.at("accepted").get<bool>();
          if (!ReadDisplayResolutions(object.at("display_resolutions"),
                                       output.display_resolutions)) return false;
        }
        break;
      }
      case ControlType::mouse: {
        const auto& mouse_object = object.at("mouse");
        output.m.position = MousePosition::legacy;
        const auto pos_it = mouse_object.find("position");
        if (pos_it != mouse_object.end() && pos_it->is_string() &&
            pos_it->get_ref<const std::string&>() == "current") {
          output.m.position = MousePosition::current;
        }
        output.m.x = mouse_object.at("x").get<float>();
        output.m.y = mouse_object.at("y").get<float>();
        output.m.s = mouse_object.at("s").get<int>();
        const auto& flag = mouse_object.at("flag");
        if (!flag.is_number_integer() || flag < static_cast<int>(MouseFlag::move) ||
            flag > static_cast<int>(MouseFlag::forward_up)) return false;
        output.m.flag = static_cast<MouseFlag>(flag.get<int>());
        output.m.dx = mouse_object.value("dx", 0.0f);
        output.m.dy = mouse_object.value("dy", 0.0f);
        if (!std::isfinite(output.m.dx) || !std::isfinite(output.m.dy) ||
            !std::isfinite(output.m.x) || !std::isfinite(output.m.y))
          return false;
        break;
      }
      case ControlType::text_input:
        output.text = object.at("text").get<std::string>();
        if (output.text.empty() || output.text.size() > kMaxTextInputBytes ||
            output.text.find('\0') != std::string::npos) return false;
        break;
      case ControlType::keyboard:
        output.k.key_value =
            object.at("keyboard").at("key_value").get<std::size_t>();
        output.k.scan_code = object.at("keyboard").value("scan_code", 0u);
        output.k.extended = object.at("keyboard").value("extended", false);
        output.k.flag = static_cast<KeyFlag>(
            object.at("keyboard").at("flag").get<int>());
        break;
      case ControlType::keyboard_state: {
        const auto& keyboard_state_object = object.at("keyboard_state");
        output.ks.seq = keyboard_state_object.value("seq", 0u);
        output.ks.pressed_count = 0;
        const auto keys =
            keyboard_state_object.value("pressed_keys", json::array());
        if (!keys.is_array()) break;
        const std::size_t count =
            std::min(keys.size(), kMaxKeyboardStateKeys);
        for (std::size_t index = 0; index < count; ++index) {
          output.ks.pressed_keys[index].key_value =
              keys[index].at("key_value").get<std::size_t>();
          output.ks.pressed_keys[index].scan_code =
              keys[index].value("scan_code", 0u);
          output.ks.pressed_keys[index].extended =
              keys[index].value("extended", false);
        }
        output.ks.pressed_count = count;
        break;
      }
      case ControlType::cursor_state: {
        const auto& cursor_state_object = object.at("cursor_state");
        const int shape = cursor_state_object.at("shape").get<int>();
        if (shape < static_cast<int>(RemoteCursorShape::default_cursor) ||
            shape > static_cast<int>(RemoteCursorShape::nwse_resize)) {
          return false;
        }
        output.cs.seq = cursor_state_object.at("seq").get<uint32_t>();
        output.cs.visible = cursor_state_object.at("visible").get<bool>();
        output.cs.shape = static_cast<RemoteCursorShape>(shape);
        const int mode = cursor_state_object.value("render_mode", 0);
        const int reason = cursor_state_object.value("hidden_reason", 0);
        // Unknown extensions from a newer peer fall back to visible/shape.
        output.cs.render_mode =
            mode >= 0 && mode <= static_cast<int>(CursorRenderMode::unknown)
                ? static_cast<CursorRenderMode>(mode)
                : CursorRenderMode::legacy;
        output.cs.hidden_reason =
            reason >= 0 &&
                    reason <= static_cast<int>(
                                  CursorHiddenReason::secure_desktop_pending)
                ? static_cast<CursorHiddenReason>(reason)
                : CursorHiddenReason::unspecified;
        output.cs.position_valid =
            cursor_state_object.value("position_valid", false);
        output.cs.x = cursor_state_object.value("x", 0.5f);
        output.cs.y = cursor_state_object.value("y", 0.5f);
        output.cs.visual_offset_x =
            cursor_state_object.value("visual_offset_x", 0.0f);
        output.cs.visual_offset_y =
            cursor_state_object.value("visual_offset_y", 0.0f);
        output.cs.display_id = cursor_state_object.value("display_id", -1);
        // Cursor state messages predating position-only echo suppression
        // always carried an authoritative position update.
        output.cs.position_update =
            cursor_state_object.value("position_update", true);
        if (!std::isfinite(output.cs.x) || !std::isfinite(output.cs.y) ||
            !std::isfinite(output.cs.visual_offset_x) ||
            !std::isfinite(output.cs.visual_offset_y)) {
          return false;
        }
        output.cs.x = std::clamp(output.cs.x, 0.0f, 1.0f);
        output.cs.y = std::clamp(output.cs.y, 0.0f, 1.0f);
        output.cs.visual_offset_x =
            std::clamp(output.cs.visual_offset_x, -1.0f, 1.0f);
        output.cs.visual_offset_y =
            std::clamp(output.cs.visual_offset_y, -1.0f, 1.0f);
        output.cs.image_hash = 0;
        output.cs.image_width = 0;
        output.cs.image_height = 0;
        output.cs.hotspot_x = 0;
        output.cs.hotspot_y = 0;
        output.cs.image_scale = 1.0f;
        output.cursor_image_rgba_rle_b64.clear();
        if (const auto hash_it = cursor_state_object.find("image_hash");
            hash_it != cursor_state_object.end() &&
            hash_it->is_number_unsigned()) {
          const uint64_t hash = hash_it->get<uint64_t>();
          const int img_w = cursor_state_object.value("image_width", 0);
          const int img_h = cursor_state_object.value("image_height", 0);
          const int hot_x = cursor_state_object.value("hotspot_x", 0);
          const int hot_y = cursor_state_object.value("hotspot_y", 0);
          const float img_scale = cursor_state_object.value("image_scale", 1.0f);
          if (hash != 0 && img_w > 0 && img_w <= kMaxCursorImageDim &&
              img_h > 0 && img_h <= kMaxCursorImageDim &&
              hot_x >= -kMaxCursorImageDim && hot_x <= kMaxCursorImageDim &&
              hot_y >= -kMaxCursorImageDim && hot_y <= kMaxCursorImageDim &&
              std::isfinite(img_scale) && img_scale >= 0.25f && img_scale <= 8.0f) {
            output.cs.image_hash = hash;
            output.cs.image_width = static_cast<uint16_t>(img_w);
            output.cs.image_height = static_cast<uint16_t>(img_h);
            output.cs.hotspot_x = static_cast<int16_t>(hot_x);
            output.cs.hotspot_y = static_cast<int16_t>(hot_y);
            output.cs.image_scale = img_scale;
            if (const auto b64_it = cursor_state_object.find("image_rgba_rle_b64");
                b64_it != cursor_state_object.end() && b64_it->is_string()) {
              const auto& payload = b64_it->get_ref<const std::string&>();
              if (payload.size() <= kMaxCursorImageEncodedBytes) {
                output.cursor_image_rgba_rle_b64 = payload;
              }
            }
          }
        }
        break;
      }
      case ControlType::video_codec_status: {
        const auto encoder = object.at("video_codec").at("encoder").get<std::string>();
        if (encoder.size() >= sizeof(output.vcs.encoder) ||
            std::any_of(encoder.begin(), encoder.end(), [](unsigned char c) {
              return c < 32 || c > 126;
            })) return false;
        std::memcpy(output.vcs.encoder, encoder.c_str(), encoder.size() + 1);
        break;
      }
      case ControlType::video_settings:
      case ControlType::video_settings_status: {
        const auto& settings = object.at("video_settings");
        for (const auto* field : {"quality", "frame_rate", "preference"}) {
          if (!settings.at(field).is_number_integer()) return false;
          const auto value = settings.at(field).get<int64_t>();
          if (value < 0 || value > kMaxVideoFrameRate) return false;
        }
        output.vs = {settings.at("quality").get<int>(),
                     settings.at("frame_rate").get<int>(),
                     settings.at("preference").get<int>(), 0, false, 0};
        if (const auto adaptive = settings.find("adaptive_resolution");
            adaptive != settings.end()) {
          if (!adaptive->is_boolean()) return false;
          output.vs.adaptive_resolution = static_cast<uint8_t>(
              adaptive->get<bool>() ? VideoAdaptiveResolutionMode::kEnabled
                                    : VideoAdaptiveResolutionMode::kDisabled);
        }
        if (!ValidVideoSettings(output.vs)) return false;
        const auto& request_id = settings.at("request_id");
        if (!request_id.is_number_integer() || request_id.get<int64_t>() < 0 ||
            request_id.get<uint64_t>() > UINT32_MAX)
          return false;
        output.vs.request_id = request_id.get<uint32_t>();
        output.vs.accepted = settings.value("accepted", false);
        break;
      }
      case ControlType::audio_capture:
        output.a = object.at("audio_capture").get<bool>();
        break;
      case ControlType::host_mute:
        output.a = object.at("host_mute").get<bool>();
        break;
      case ControlType::host_mute_status: {
        int64_t state;
        if (!ReadInteger(object, "host_mute_status", 0, static_cast<int>(HostMuteState::muted), state))
          return false;
        output.host_mute_state = static_cast<HostMuteState>(state);
        break;
      }
      case ControlType::cursor_mode_request: {
        const auto& request = object.at("cursor_mode_request");
        const auto& mode = request.at("mode");
        if (!mode.is_number_integer()) return false;
        const int64_t value = mode.get<int64_t>();
        if (value < static_cast<int64_t>(CursorMode::smart) ||
            value > static_cast<int64_t>(CursorMode::host))
          return false;
        output.cursor_mode = static_cast<CursorMode>(value);
        output.cursor_embedded = false;
        break;
      }
      case ControlType::cursor_mode_state: {
        const auto& state = object.at("cursor_mode_state");
        const auto& mode = state.at("mode");
        if (!mode.is_number_integer()) return false;
        const int64_t value = mode.get<int64_t>();
        if (value < static_cast<int64_t>(CursorMode::smart) ||
            value > static_cast<int64_t>(CursorMode::host))
          return false;
        output.cursor_mode = static_cast<CursorMode>(value);
        output.cursor_embedded = state.at("embedded").get<bool>();
        break;
      }
      case ControlType::select_display_source:
      case ControlType::display_source_status: {
        auto& source = output.resolution_change;
        int64_t request_id = 0;
        if (!ReadDisplayKey(object, source.display_id, source.display_key) ||
            !ReadInteger(object, "request_id", 1, UINT32_MAX, request_id)) return false;
        source.request_id = static_cast<uint32_t>(request_id);
        if (output.type == ControlType::display_source_status) {
          if (!object.at("accepted").is_boolean()) return false;
          source.accepted = object.at("accepted").get<bool>();
        }
        break;
      }
      case ControlType::display_id:
        output.d = object.at("display_id").get<int>();
        break;
      case ControlType::service_status: {
        const auto& service_status_object = object.at("service_status");
        output.ss.available = service_status_object.value("available", false);
        const std::string stage = service_status_object.value(
            "interactive_stage", std::string());
        std::strncpy(output.ss.interactive_stage, stage.c_str(),
                     sizeof(output.ss.interactive_stage) - 1);
        output.ss.interactive_stage[sizeof(output.ss.interactive_stage) - 1] =
            '\0';
        break;
      }
      case ControlType::service_command: {
        int64_t flag = 0;
        if (!ReadInteger(object.at("service_command"), "flag", 0,
                         static_cast<int>(ServiceCommandFlag::reboot), flag))
          return false;
        output.c.flag = static_cast<ServiceCommandFlag>(flag);
        break;
      }
      case ControlType::privacy_command: {
        const auto& command = object.at("privacy_command");
        const int flag = command.at("flag").get<int>();
        if (flag < 0 || flag > 3) return false;
        output.pc.flag = static_cast<PrivacyCommandFlag>(flag);
        output.pc.block_local_input = command.at("block_local_input").get<bool>();
        break;
      }
      case ControlType::privacy_status: {
        const auto& status = object.at("privacy_status");
        const int state = status.at("state").get<int>();
        const auto reason = status.at("reason").get<std::string>();
        if (state < 0 || state > 5 || reason.size() >= sizeof(output.ps.reason) ||
            reason.find('\0') != std::string::npos) return false;
        output.ps.state = static_cast<PrivacyState>(state);
        output.ps.supported = status.at("supported").get<bool>();
        output.ps.input_block_supported = status.at("input_block_supported").get<bool>();
        output.ps.overlay_active = status.at("overlay_active").get<bool>();
        output.ps.input_blocked = status.at("input_blocked").get<bool>();
        output.ps.remote_paused = status.at("remote_paused").get<bool>();
        output.ps.revision = status.at("revision").get<uint32_t>();
        output.ps.local_unlock_revision = 0;
        if (const auto event = status.find("local_unlock_revision"); event != status.end()) {
          if (!event->is_number_integer() || event->get<int64_t>() < 0 ||
              event->get<uint64_t>() > UINT32_MAX) return false;
          output.ps.local_unlock_revision = event->get<uint32_t>();
        }
        std::memcpy(output.ps.reason, reason.c_str(), reason.size() + 1);
        // Never render a contradictory success from a malformed peer.
        if (output.ps.state == PrivacyState::on &&
            (!output.ps.supported || !output.ps.overlay_active || output.ps.remote_paused)) return false;
        break;
      }
      case ControlType::host_infomation: {
        ResetHostInfo(output.i);
        owns_host_info = true;
        const auto& host_info_object = object.at("host_info");
        // A corrupt optional preference must not prevent a connection.
        if (const auto preferences = host_info_object.find("preferred_display_resolutions");
            preferences != host_info_object.end())
          ReadDisplayResolutionPreferences(*preferences,
                                           output.preferred_display_resolutions);
        if (const auto modes = host_info_object.find("display_resolutions");
            modes != host_info_object.end() &&
            !ReadDisplayResolutions(*modes, output.display_resolutions)) return false;
        const auto platform = host_info_object.find("platform");
        if (platform != host_info_object.end() && platform->is_string()) {
          output.i.platform =
              ParseHostPlatform(platform->get_ref<const std::string&>());
        }
        const auto app_version = host_info_object.find("app_version");
        if (app_version != host_info_object.end() && app_version->is_string()) {
          const auto& version = app_version->get_ref<const std::string&>();
          if (version.size() < sizeof(output.i.app_version) &&
              version.find('\0') == std::string::npos) {
            std::memcpy(output.i.app_version, version.c_str(), version.size() + 1);
          }
        }
        const auto capture_method = host_info_object.find("capture_method");
        if (capture_method != host_info_object.end() && capture_method->is_string()) {
          const auto& method = capture_method->get_ref<const std::string&>();
          if (method.size() < sizeof(output.i.capture_method) &&
              method.find('\0') == std::string::npos) {
            std::memcpy(output.i.capture_method, method.c_str(), method.size() + 1);
          }
        }
        const auto privacy_support =
            host_info_object.find("supports_privacy_screen");
        output.i.supports_privacy_screen =
            privacy_support != host_info_object.end() &&
            privacy_support->is_boolean() && privacy_support->get<bool>();
        output.i.supports_session_virtual_display =
            host_info_object.contains("supports_session_virtual_display") && host_info_object["supports_session_virtual_display"] == true;
        if (output.i.supports_session_virtual_display) {
          output.i.supports_native_virtual_mode =
              host_info_object.value("supports_native_virtual_mode", json{}) == true;
          int64_t limit = 0;
          if (host_info_object.contains("virtual_display_limit") &&
              ReadInteger(host_info_object, "virtual_display_limit", 1, kSessionVirtualDisplayLimit, limit))
            output.i.session_virtual_display_limit = static_cast<uint8_t>(limit);
          const auto modes = host_info_object.find("virtual_display_modes");
          if (modes != host_info_object.end() && modes->is_array() && modes->size() <= 32) {
            for (const auto& value : *modes) {
              SessionVirtualMode mode{};
              if (ReadVirtualMode(value, mode)) output.session_virtual_modes.push_back(mode);
            }
          }
        }
        output.i.supports_display_mode_restore =
            host_info_object.value("supports_display_mode_restore", json{}) == true;
        output.i.supports_super_screen =
            host_info_object.value("supports_super_screen", false);
        output.i.supports_power_actions =
            host_info_object.value("supports_power_actions", json{}) == true;
        output.i.supports_microphone_playback = host_info_object.value("supports_microphone_playback", json{}) == true;
        output.i.microphone_playback_allowed = host_info_object.value("microphone_playback_allowed", json{}) == true;
        output.i.true_color_444_ready = host_info_object.value("true_color_444_ready", json{}) == true;
        output.i.supports_text_input =
            host_info_object.value("supports_text_input", false);
        output.i.supports_video_settings =
            host_info_object.value("supports_video_settings", false);
        output.i.supports_video_codec_status =
            host_info_object.value("supports_video_codec_status", false);
        output.i.data_only = host_info_object.value("data_only", false);
        output.i.supports_deskhub_preview =
            host_info_object.value("supports_deskhub_preview", false);
        output.i.supports_deskhub_resolution =
            host_info_object.value("supports_deskhub_resolution", false);
        output.i.supports_deskhub_fps15 =
            host_info_object.value("supports_deskhub_fps15", false);
        output.i.supports_deskhub_bandwidth =
            host_info_object.value("supports_deskhub_bandwidth", false);
        output.i.supports_high_bitrate =
            host_info_object.value("supports_high_bitrate", false);
        output.i.supports_high_fps =
            host_info_object.value("supports_high_fps", false);
        output.i.supports_file_browser =
            host_info_object.value("supports_file_browser", false);
        output.i.supports_file_pause =
            host_info_object.value("supports_file_pause", false);
        output.i.supports_lan_file_stream =
            host_info_object.value("lan_file_stream", nlohmann::json{}) == true;
        output.i.supports_shell_file_drag =
            host_info_object.value("supports_shell_file_drag", false);
        output.i.supports_file_clipboard =
            host_info_object.value("supports_file_clipboard", false);
        output.i.file_clipboard_version = host_info_object.value("file_clipboard_version", 0);
        output.i.supports_relative_mouse =
            host_info_object.value("supports_relative_mouse", false);
        const auto voice = host_info_object.find("voice_route");
        output.i.voice_route = voice != host_info_object.end() && voice->is_number_unsigned() &&
            *voice <= 3 ? voice->get<uint8_t>() : 0;
        const auto ticket = host_info_object.find("gamepad_ticket");
        output.i.gamepad_ticket = ticket != host_info_object.end() && ticket->is_number_unsigned()
            ? ticket->get<uint64_t>() : 0;
        const auto pad = host_info_object.find("trackpad_backend");
        output.i.trackpad_backend = pad != host_info_object.end() && pad->is_number_unsigned() &&
            (*pad == 1 || *pad == 2) ? pad->get<uint8_t>() : 0;
        output.i.supports_clipboard_image =
            host_info_object.value("supports_clipboard_image", false);
        output.i.supports_clipboard_image_ack = output.i.supports_clipboard_image &&
            host_info_object.value("supports_clipboard_image_ack", false);
        output.i.mac_address[0] = '\0';
        if (const auto mac = host_info_object.find("mac_address");
            mac != host_info_object.end() && mac->is_string()) {
          const auto& value = mac->get_ref<const std::string&>();
          // Fixed wire field; malformed or embedded-NUL values are ignored
          // rather than failing an otherwise valid host advertisement.
          if (!value.empty() && value.size() < sizeof(output.i.mac_address) &&
              value.find('\0') == std::string::npos)
            std::memcpy(output.i.mac_address, value.c_str(), value.size() + 1);
        }
        output.i.supports_host_mute =
            host_info_object.value("supports_host_mute", false);
        if (const auto accepts = host_info_object.find("accepts_host_mute_status");
            accepts != host_info_object.end()) output.i.accepts_host_mute_status = *accepts == true;
        output.i.supports_port_forward =
            host_info_object.value("supports_port_forward", false);
        if (const auto sync = host_info_object.find("supports_settings_sync");
            sync != host_info_object.end())
          output.i.supports_settings_sync = *sync == true;
        output.i.supports_binary_input =
            host_info_object.value("supports_binary_input", false);
        output.i.supports_mouse_side_buttons =
            host_info_object.value("supports_mouse_side_buttons", false);
        output.i.supports_cursor_modes =
            host_info_object.value("supports_cursor_modes", false);
        output.i.supports_cursor_image =
            host_info_object.value("supports_cursor_image", false);
        output.i.supports_cursor_motion =
            host_info_object.value("supports_cursor_motion", false);
        const std::string host_name =
            host_info_object.at("host_name").get<std::string>();
        CopyHostName(output.i, host_name);

        const auto& displays = host_info_object.at("displays");
        if (!displays.is_array()) return false;
        output.i.display_num =
            host_info_object.at("display_num").get<std::size_t>();
        if (output.i.display_num != displays.size()) return false;
        if (!AllocateHostDisplays(output.i, output.i.display_num)) {
          FreeRemoteAction(output);
          return false;
        }

        for (std::size_t index = 0; index < output.i.display_num; ++index) {
          const std::string name =
              displays[index].at("name").get<std::string>();
          output.i.display_list[index] =
              static_cast<char*>(std::malloc(name.size() + 1));
          if (!output.i.display_list[index]) {
            FreeRemoteAction(output);
            return false;
          }
          std::memcpy(output.i.display_list[index], name.c_str(),
                      name.size() + 1);
          output.i.left[index] = displays[index].at("left").get<int>();
          output.i.top[index] = displays[index].at("top").get<int>();
          output.i.right[index] = displays[index].at("right").get<int>();
          output.i.bottom[index] = displays[index].at("bottom").get<int>();
        }
        break;
      }
      default:
        return false;
    }
    return true;
  } catch (const std::exception& exception) {
    if (owns_host_info) {
      FreeRemoteAction(output);
    }
    std::fprintf(stderr, "Failed to parse RemoteAction JSON: %s\n",
                 exception.what());
    return false;
  }
}

void FreeRemoteAction(RemoteAction& action) {
  if (action.type != ControlType::host_infomation) return;

  if (action.i.display_list) {
    for (std::size_t index = 0; index < action.i.display_num; ++index) {
      std::free(action.i.display_list[index]);
    }
  }
  std::free(action.i.display_list);
  std::free(action.i.left);
  std::free(action.i.top);
  std::free(action.i.right);
  std::free(action.i.bottom);
  ResetHostInfo(action.i);
}

}  // namespace crossdesk

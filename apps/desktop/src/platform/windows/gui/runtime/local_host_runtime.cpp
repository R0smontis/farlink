#ifdef _WIN32
#include "runtime/gui_runtime.h"

#include <SDL3/SDL_timer.h>
#include <stream_names.h>
#include <web_clipboard_protocol.h>

#include "rd_log.h"

namespace crossdesk {
namespace {
using Json = nlohmann::json;

Json DeviceInfo(const TrustedDevices::Device& device) {
  return {{"key", device.public_key}, {"name", device.name},
          {"device", device.device_id}};
}
}  // namespace

bool GuiRuntime::SendLocalHostCommand(Json message) {
  return local_host_ && local_host_->Send(message);
}

bool GuiRuntime::IsUserSessionFileFrame(std::string_view stream,
                                       const char* data, size_t size) const {
  if (stream == file_label_ || stream == file_feedback_label_ ||
      stream == kClipboardFilesStream) return true;
  if ((stream != control_data_label_ && stream != kWebControlStream) || size > 131072)
    return false;
  const std::string_view bytes(data, size);
  if (bytes.find("file_browser") == std::string_view::npos &&
      bytes.find("shell_drag") == std::string_view::npos) return false;
  const auto frame = Json::parse(bytes, nullptr, false);
  const auto type = frame.is_object() ? frame.value("type", Json{}) : Json{};
  return type == "file_browser" || type == "shell_drag";
}

bool GuiRuntime::ForwardUserSessionData(const std::string& id,
                                        const std::string& stream,
                                        const char* data, size_t size,
                                        bool trusted) {
  if (!trusted && stream != control_data_label_) return true;
  const bool user_stream = stream == file_label_ ||
                           stream == file_feedback_label_ ||
                           stream == clipboard_label_ ||
                           stream == web_clipboard::kStream ||
                           stream == kClipboardFilesStream;
  Json action;
  if ((stream == control_data_label_ || stream == kWebControlStream) &&
      size <= 131072) {
    action = Json::parse(data, data + size, nullptr, false);
  }
  const auto type = action.is_object() ? action.value("type", Json{}) : Json{};
  const bool host_info = type == static_cast<int>(ControlType::host_infomation);
  const bool preview = type == "deskhub_preview";
  const bool desktop_automation =
      type == "automation" && action.value("method", std::string{}) == "desktop";
  const bool user_control = type == "file_browser" || type == "shell_drag" ||
      desktop_automation ||
      type == static_cast<int>(ControlType::remote_annotation) ||
      type == static_cast<int>(ControlType::privacy_command);
  if (!local_gui_file_transfer_.load() &&
      (stream == file_label_ || stream == file_feedback_label_ ||
       stream == kClipboardFilesStream || type == "file_browser" || type == "shell_drag")) return true;
  const bool audio = type == static_cast<int>(ControlType::audio_capture);
  uint64_t epoch = 0;
  {
    std::lock_guard lock(local_host_state_mutex_);
    const auto found = local_controller_info_.find(id);
    if (found == local_controller_info_.end()) return user_stream || user_control;
    if (!found->second.contains("epoch")) {
      // The first status snapshot after admission carries this metadata.
      // Commands and user data must not reach the GUI before then.
      if (host_info) found->second["host_info"] = std::move(action);
      return user_stream || user_control;
    }
    if (!trusted) return true;
    epoch = found->second.at("epoch");
    if (host_info) found->second["host_info"] = action;
    if (preview) found->second["preview"] = action;
  }
  if (local_gui_ready_ && local_host_ &&
      (user_stream || user_control || host_info || preview || audio)) {
    // IPC uses the native label; the Web alias belongs to the SCTP boundary.
    const auto& forwarded_stream =
        stream == kWebControlStream ? control_data_label_ : stream;
    if (!local_host_->Send({{"op", "data"}, {"id", id}, {"epoch", epoch},
                            {"stream", forwarded_stream},
                            {"bytes", Json::binary(std::vector<uint8_t>(data,
                                                                          data + size))}})) {
      LOG_WARN(
          "Cannot forward user-session data on {}; reconnecting local frontend",
          stream);
      local_gui_ready_ = false;
      // Reset mirrored sessions so an incomplete reliable stream fails
      // explicitly. Never fall through to file/clipboard handling as SYSTEM.
      local_host_->Reconnect();
    }
  }
  return user_stream || user_control;
}

void GuiRuntime::PublishLocalHostStatus() {
  if (!local_host_ || !local_gui_ready_) return;
  Json controllers = Json::object();
  for (const auto& id : ConnectedControllers()) {
    if (!IsAuthorizedController(id)) continue;
    Json info;
    {
      std::lock_guard lock(local_host_state_mutex_);
      const auto found = local_controller_info_.find(id);
      if (found == local_controller_info_.end() || !found->second.contains("epoch"))
        continue;
      info = found->second;
    }
    if (auto device = VerifiedController(id)) info["verified"] = DeviceInfo(*device);
    controllers[id] = std::move(info);
  }
  bool password_pending = false;
  {
    std::lock_guard lock(password_change_mutex_);
    password_pending = password_change_pending_ || credential_recovery_in_progress_;
  }
  Json status{{"op", "status"}, {"online", signal_connected_.load()},
              {"disconnect_by_instance", true},
              {"allow_remote_assist", IncomingAssistanceAllowed()},
              {"identity", settings_.ActiveIdentity()},
              {"self_hosted", config_center_->IsSelfHosted()},
              {"controllers", std::move(controllers)},
              {"capture", screen_capturer_is_started_ &&
                              host_capture_tick_ != 0 &&
                              SDL_GetTicks() - host_capture_tick_.load() < 2000},
              {"cursor_owned", devices_.OwnsNativeCursor()},
              {"password_pending", password_pending}};
  const int display = selected_display_.load();
  const auto bounds = devices_.DisplayBoundsAt(display);
  status["drag_display"] =
      {display, bounds.left, bounds.top, bounds.right, bounds.bottom};

  // Settings/trust mutations invalidate this profile; reattachment sends a
  // full snapshot. Frequent heartbeats carry only changed large fields.
  const bool refresh_profile = local_host_profile_dirty_.exchange(false);
  if (refresh_profile) {
    status["config"] = config_center_->ExportSharedHostConfig();
    auto& trusted = status["trusted"] = Json::array();
    if (trusted_devices_) {
      for (const auto& device : trusted_devices_->List()) {
        if (device.source != TrustedDevices::Source::Manual) continue;
        auto entry = DeviceInfo(device);
        entry["source"] = "manual";
        trusted.push_back(std::move(entry));
      }
    }
  }
  for (const char* field : {"config", "trusted", "controllers", "drag_display"}) {
    if (status.contains(field) && local_host_status_.values.contains(field) &&
        status.at(field) == local_host_status_.values.at(field)) {
      status.erase(field);
    }
  }
  if (local_host_->Send(status)) {
    local_host_status_.values.update(status);
  } else if (refresh_profile) {
    local_host_profile_dirty_ = true;
  }
}

}  // namespace crossdesk
#endif  // _WIN32

#include <SDL3/SDL_timer.h>

#include "runtime/peer_event_handler.h"

#include <remote_action.h>
#include <input_wire.h>
#include <clipboard_image_wire.h>
#include <stream_names.h>
#include <video_frame_rate.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "device_controller.h"
#include "file_transfer.h"
#include "localization.h"
#include "network/lan/wake_on_lan.h"
#include "filesystem_utf8.h"
#include "platform.h"
#include "platform/common/desktop_wallpaper_preview.h"
#include "platform/host_annotation_overlay.h"
#ifdef _WIN32
#include "platform/windows/input/windows_touchpad.h"
#include "platform/windows/input/windows_input_injector.h"
#include "platform/windows/input/pointer_capture_evidence.h"
#include "platform/windows/input/relative_mouse_counts.h"
#elif defined(__APPLE__)
#include <ApplicationServices/ApplicationServices.h>
#endif
#include "platform/windows/service/remote_service_command.h"
#include "screen_lock.h"
#include "rd_log.h"
#include "features/update/update_session_recovery.h"
#include "runtime/gui_runtime.h"
#include "runtime/relay_quality.h"
#include "absolute_mouse_position.h"

#include "web_clipboard_protocol.h"

#if _WIN32
#include "desktop_transition_policy.h"
#include "interactive_desktop.h"
#include "service_host.h"
#include "platform/windows/screen_capturer/secure_desktop_cursor_state.h"
#include "platform/windows/windows_thread_dpi.h"
#endif

namespace crossdesk {

namespace {
#if _WIN32
constexpr uint32_t kSecureDesktopInputLogIntervalMs = 2000;

// Check only binary absolute commands. Legacy peers do not necessarily know
// how to take over with relative motion. Avoid WindowFromPoint on this path:
// a busy target can block that call in its window procedure.
bool HostRecenteredPointer(const Mouse& mouse) {
  if (mouse.position != MousePosition::absolute) return false;
  CURSORINFO cursor{};
  cursor.cbSize = sizeof(cursor);
  if (!GetCursorInfo(&cursor) ||
      (cursor.flags & (CURSOR_SHOWING | CURSOR_SUPPRESSED))) return false;
  const HWND foreground = GetForegroundWindow();
  RECT client{};
  if (!foreground || !GetClientRect(foreground, &client) || IsRectEmpty(&client))
    return false;
  POINT center{client.right / 2, client.bottom / 2};
  if (!ClientToScreen(foreground, &center)) return false;
  GUITHREADINFO gui{};
  gui.cbSize = sizeof(gui);
  const bool owns_capture = std::abs(cursor.ptScreenPos.x - center.x) <= 2 &&
      std::abs(cursor.ptScreenPos.y - center.y) <= 2 &&
      GetGUIThreadInfo(GetWindowThreadProcessId(foreground, nullptr), &gui) &&
      gui.hwndCapture == foreground;
  return RemotePointerDestinations().Recentered(
      reinterpret_cast<uintptr_t>(foreground), cursor.ptScreenPos.x,
      cursor.ptScreenPos.y, center.x, center.y, GetTickCount64(), owns_capture);
}

void LogSecureDesktopInputBlocked(uint32_t *last_tick, const char *side,
                                  const char *stage) {
  if (last_tick == nullptr) {
    return;
  }

  const uint32_t now = static_cast<uint32_t>(SDL_GetTicks());
  if (*last_tick != 0 && now - *last_tick < kSecureDesktopInputLogIntervalMs) {
    return;
  }

  *last_tick = now;
  LOG_WARN("{} secure-desktop input blocked, stage={}, normal SendInput path "
           "cannot drive the Windows password UI",
           side != nullptr ? side : "unknown", stage != nullptr ? stage : "");
}

#endif

constexpr std::size_t kMaxRemoteAnnotationPoints = 4096;
constexpr double kMaxRemoteAnnotationWidth = 64.0;

bool IsRemoteAnnotationMessage(const nlohmann::json& object) {
  if (!object.is_object()) return false;
  const auto type_it = object.find("type");
  if (type_it == object.end()) return false;
  const int64_t expected =
      static_cast<int64_t>(ControlType::remote_annotation);
  if (type_it->is_number_unsigned()) {
    return type_it->get<uint64_t>() == static_cast<uint64_t>(expected);
  }
  if (type_it->is_number_integer()) {
    return type_it->get<int64_t>() == expected;
  }
  return false;
}

bool ReadRemoteAnnotationDisplayId(const nlohmann::json& object,
                                   int& display_id) {
  display_id = -1;
  const auto it = object.find("display_id");
  if (it == object.end()) return true;
  if (it->is_number_unsigned()) {
    const uint64_t value = it->get<uint64_t>();
    if (value > static_cast<uint64_t>(std::numeric_limits<int>::max()))
      return false;
    display_id = static_cast<int>(value);
    return true;
  }
  if (it->is_number_integer()) {
    const int64_t value = it->get<int64_t>();
    if (value < 0 ||
        value > static_cast<int64_t>(std::numeric_limits<int>::max()))
      return false;
    display_id = static_cast<int>(value);
    return true;
  }
  return false;
}

bool ParseRemoteAnnotationStroke(const nlohmann::json& object,
                                 HostAnnotationStroke& stroke) {
  stroke = HostAnnotationStroke{};
  const auto color_it = object.find("color");
  if (color_it != object.end()) {
    if (color_it->is_number_unsigned()) {
      const uint64_t value = color_it->get<uint64_t>();
      if (value > UINT32_MAX) return false;
      stroke.color_argb = static_cast<uint32_t>(value);
    } else if (color_it->is_number_integer()) {
      const int64_t value = color_it->get<int64_t>();
      if (value < 0 || value > static_cast<int64_t>(UINT32_MAX)) return false;
      stroke.color_argb = static_cast<uint32_t>(value);
    } else {
      return false;
    }
  }
  const auto width_it = object.find("width");
  if (width_it != object.end()) {
    if (!width_it->is_number()) return false;
    const double width = width_it->get<double>();
    if (!std::isfinite(width) || width <= 0.0) return false;
    stroke.width =
        static_cast<float>(std::min(width, kMaxRemoteAnnotationWidth));
  }
  const auto points_it = object.find("points");
  if (points_it == object.end() || !points_it->is_array()) return false;
  if (points_it->empty() || points_it->size() > kMaxRemoteAnnotationPoints)
    return false;
  stroke.points.reserve(points_it->size());
  for (const auto& point : *points_it) {
    if (!point.is_array() || point.size() != 2 || !point[0].is_number() ||
        !point[1].is_number())
      return false;
    const double x = point[0].get<double>();
    const double y = point[1].get<double>();
    if (!std::isfinite(x) || !std::isfinite(y)) return false;
    stroke.points.push_back(
        HostAnnotationPoint{std::clamp(x, 0.0, 1.0),
                            std::clamp(y, 0.0, 1.0)});
  }
  return true;
}

} // namespace

bool GuiRuntime::ShellDragScreenPoint(const std::string& remote, int display, float x, float y,
                                     shell_drag::Point& point) {
  if (unattended_host_ || devices_.IsHostScreenLocked() || display < 0) return false;
#ifdef _WIN32
  if (!IsCurrentSessionUserDesktopActive()) return false;
  if (managed_host_frontend_ && remote.rfind("lan/", 0) != 0) {
    std::lock_guard lock(local_host_state_mutex_);
    return mirrored_controllers_.count(remote) && display == mirrored_drag_display_ &&
           mirrored_drag_bounds_.Resolve(x, y, point);
  }
#endif
  return display == ControllerDisplay(remote) && devices_.DisplayBoundsAt(display).Resolve(x, y, point);
}

bool PeerEventHandler::QueueEarlyData(const char* data, size_t size,
                                      const char* label, size_t label_size) {
  if (!direct_bound_) return false;
  auto session = direct_.lock();
  if (!session || session->closing) return true;
  std::lock_guard lock(early_data_mutex_);
  if (session->authorized) return false;
  if (pad::Match(data, size)) return true;
  // Keep bounded reliable metadata until the manager commits Connected. Mouse,
  // keyboard, clipboard and files never enter this pre-authorization queue.
  if (std::string_view(label, label_size) != owner_.control_data_label_)
    return true;
  // The authenticated host may already have sent its image while our LAN
  // manager is still posting Connected. Defer one bounded image, without
  // expanding the pre-admission allowance for controller commands.
  if (!session->incoming && size > 8192 && size <= wallpaper_preview::kMaxWireBytes &&
      (std::string_view(data, size).find(wallpaper_preview::kType) != std::string_view::npos ||
       std::string_view(data, size).find(wallpaper_preview::kChunkType) != std::string_view::npos)) {
    const auto envelope = nlohmann::json::parse(data, data + size, nullptr, false);
    const auto type_it = envelope.is_object() ? envelope.find("type") : envelope.end();
    if (type_it != envelope.end() && type_it->is_string() &&
        (type_it->get_ref<const std::string&>() == wallpaper_preview::kType ||
         type_it->get_ref<const std::string&>() == wallpaper_preview::kChunkType)) {
      if (early_data_.size() < 48) early_data_.emplace_back(data, size);
      return true;
    }
  }
  if (size > 8192 || early_data_.size() >= 16 ||
      early_data_bytes_ + size > 65536) {
    session->failed = true;
    return true;
  }
  early_data_bytes_ += size;
  early_data_.emplace_back(data, size);
  return true;
}

// Caller holds video_settings_mutex_. Use the same wire tier for initial
// negotiation and live changes. The stored preference remains unconstrained.
void GuiRuntime::SyncLiveVideoSettingsLocked(RemoteSession& props, MiniRtcPeerPtr* peer) {
  // A legacy settings request racing the first v2 subscription can
  // overwrite its custom frame rate or resolution with a fixed tier.
  if (!peer || props.preview_subscription_supported_ || !props.video_settings_supported_ ||
      props.media_paused_for_file_only_) return;
  const bool throttled = RelayQuality::Throttled(props);
  const auto preset = throttled ? RelayQuality::kPreset
      : ClampVideoQualityPreset(props.video_quality_preset_.load());
  const int fps = throttled ? std::min(props.requested_video_frame_rate_, RelayQuality::kFrameRate)
                            : props.requested_video_frame_rate_;
  const auto next = props.live_video_settings_.Next(
      VideoQualityPresetWireQuality(preset), fps, props.high_fps_supported_.load(),
      props.display_refresh_hz_.load(), SDL_GetTicks());
  if (!next) return;
  RemoteAction settings{};
  settings.type = ControlType::video_settings;
  props.video_settings_ = settings.vs = *next;
  const auto message = settings.to_json();
  MiniRtcSendReliableDataFrame(peer, message.data(), message.size(),
                               props.control_data_label_.c_str());
}

void PeerEventHandler::FlushEarlyData() {
  std::vector<std::string> queued;
  {
    std::lock_guard lock(early_data_mutex_);
    queued.swap(early_data_);
    early_data_bytes_ = 0;
  }
  const auto session = direct_.lock();
  if (!session || !session->authorized || session->closing) return;
  const auto& label = owner_.control_data_label_;
  for (const auto& data : queued)
    OnReceiveDataBuffer(data.data(), data.size(), session->remote_id.data(),
                        session->remote_id.size(), label.data(), label.size(),
                        this);
}

void PeerEventHandler::OnReceiveDataBuffer(
    const char *data, size_t size, const char *user_id, size_t user_id_size,
    const char *src_id, size_t src_id_size, void *user_data) {
  auto *handler = static_cast<PeerEventHandler *>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback || handler->QueueEarlyData(data, size, src_id, src_id_size) ||
      !handler->DataAllowed())
    return;
  GuiRuntime* runtime = &handler->owner_;

  std::string source_id = std::string(src_id, src_id_size);
  const auto remote_id = handler->ConnectionKey(user_id, user_id_size);
  const auto viewer = runtime->FindRemoteSession(remote_id);
  if (viewer && viewer->peer_events_.get() != handler) return;
  if (!viewer && !runtime->IncomingAssistanceAllowed()) return;
  if (viewer && source_id == runtime->control_data_label_ &&
      runtime->config_center_->IsSaveRemotePreviews() && !viewer->closing_) {
    bool matched = false;
    auto jpeg = wallpaper_preview::Parse({data, size}, &matched);
    if (!matched && std::string_view(data, size).find(wallpaper_preview::kChunkType) !=
                        std::string_view::npos) {
      std::lock_guard lock(viewer->video_frame_mutex_);
      if (!viewer->closing_ && runtime->config_center_->IsSaveRemotePreviews())
        jpeg = viewer->wallpaper_assembler_.Feed({data, size}, &matched);
    }
    if (matched) {
      if (!jpeg) return;
      std::lock_guard lock(viewer->video_frame_mutex_);
      if (viewer->closing_ || !runtime->config_center_->IsSaveRemotePreviews()) return;
      viewer->wallpaper_preview_ = std::move(jpeg);
      if (runtime->config_center_->GetRemotePreviewMode() == RemotePreviewMode::Wallpaper)
        viewer->recent_connection_dirty_ = true;
      return;
    }
  }
  if (source_id == kSettingsSyncStream) {
    runtime->HandleSettingsSyncFrame(remote_id, handler, {data, size});
    return;
  }
  if (source_id == runtime->control_data_label_ &&
      runtime->HandlePairedContactsMessage(remote_id, handler, data, size))
    return;
  if (source_id == runtime->control_data_label_ &&
      runtime->HandleDeviceTrustMessage(remote_id, handler, data, size)) return;
  if (!viewer) {
    const bool trusted = runtime->TrustedControllerAllowed(remote_id);
#ifdef _WIN32
    if (runtime->unattended_host_ &&
        runtime->ForwardUserSessionData(remote_id, source_id, data, size, trusted)) return;
#endif
    if (!trusted) return;
  }
  // The service-owned host runs as SYSTEM. Do not expose filesystem or
  // clipboard operations in that security context.
  if (runtime->unattended_host_ &&
      (source_id == runtime->file_label_ ||
       source_id == runtime->file_feedback_label_ ||
       source_id == runtime->clipboard_label_ ||
       source_id == kClipboardFilesStream ||
       source_id == kPortForwardStream ||
       source_id == web_clipboard::kStream))
    return;
  // MiniRTC reports the browser's reliable control channel as data-stream.
  if (source_id == runtime->control_data_label_ &&
      runtime->transfers_.HandleLanControl(data, size, handler, remote_id)) return;
  if ((source_id == runtime->control_data_label_ || source_id == kWebControlStream) &&
      runtime->transfers_.HandleBrowser(data, size, handler, remote_id)) return;
  if (source_id == web_clipboard::kStream) {
    runtime->clipboard_.ReceiveWeb(
        data, size, remote_id, handler);
    return;
  }
  if (source_id == kClipboardFilesStream) {
    runtime->clipboard_.ReceiveFiles(data, size, remote_id, handler);
    return;
  }
  if (source_id == kPortForwardStream) {
    // Binary framed protocol, never JSON. Admission (capability, interactive
    // grant, negotiated SRTP, per-direction consent) is enforced by the
    // controller for every frame; unauthorized or unencrypted sessions are
    // dropped there with a visible denial.
    runtime->HandlePortForwardFrame(data, size, handler, remote_id);
    return;
  }
  if (source_id == runtime->file_label_) {
    runtime->transfers_.Receive(data, size, handler, remote_id);
    return;
  } else if (source_id == runtime->clipboard_label_) {
    if (size > 0) {
      if (viewer && !viewer->clipboard_allowed_.load()) {
        return;
      }
      const auto grant = viewer ? 0 : runtime->HostClipboardGrant(remote_id);
      if (!viewer && !grant) return;
      // Chunked binary image frames are distinguished by their magic prefix,
      // which cannot begin a valid UTF-8 text paste. Peers advertising
      // supports_clipboard_image use this path; everything else is text.
      if (size >= clipboard_image::kHeaderBytes &&
          clipboard_image::IsImageFrame(std::string_view(data, size))) {
        runtime->clipboard_.ReceiveImageFrame(data, size, remote_id, handler);
        return;
      }
      runtime->clipboard_.QueueRemoteText(
          data, size, viewer ? remote_id : std::string{}, {},
          viewer ? std::function<bool()>{} : [runtime, remote_id, grant] {
            return runtime->HostClipboardGrant(remote_id) == grant && runtime->IsAuthorizedController(remote_id);
          });
    }
    return;
  } else if (source_id == runtime->file_feedback_label_) {
    runtime->transfers_.HandleAck(data, size, handler, remote_id);
    return;
  }
  if (pad::Match(data, size)) {
    pad::Frame frame;
    if (viewer || source_id != runtime->control_data_label_ ||
        (runtime->managed_host_frontend_ && !handler->IsDirect()) ||
        !pad::Decode(data, size, frame) || !runtime->IsAuthorizedController(remote_id) ||
        runtime->ControllerEvents(remote_id).get() != handler) return;
    if (runtime->devices_.IsHostScreenLocked() || runtime->remote_input_.InputPaused()
#ifdef _WIN32
        || (runtime->unattended_host_ && !IsCurrentSessionUserDesktopActive())
#endif
    ) {
      runtime->gamepad_host_.Release(remote_id);
      return;
    }
    std::unique_lock admission(runtime->connection_status_mutex_);
    if (runtime->incoming_sessions_.AcceptGamepad(remote_id, frame.ticket, frame.slot, frame.sequence))
      runtime->gamepad_host_.Push(remote_id, frame);
    return;
  }
  // Zero-allocation binary input frames are distinguished by their FIN1
  // magic, which can never begin a JSON object. They only carry input kinds,
  // so they bypass every JSON-only branch below and feed the dispatcher
  // directly after sequence gating.
  if (input_wire::IsBinaryFrame(data, size)) {
    if (!runtime->IsAuthorizedController(remote_id)) return;
    RemoteAction binary_action{};
    RemoteAction pre_click_motion{};
    if (!runtime->DecodeBinaryInput(remote_id, data, size, binary_action,
                                    &pre_click_motion))
      return;
    // The batch-boundary flush is queued immediately before its click so
    // the dispatcher injects the missing motion first — a click can never
    // land behind a flick whose unreliable packet was lost.
    if (pre_click_motion.type == ControlType::mouse &&
        pre_click_motion.m.flag == MouseFlag::move_relative &&
        (pre_click_motion.m.dx != 0 || pre_click_motion.m.dy != 0)) {
      runtime->remote_input_.Push(remote_id, pre_click_motion);
    }
    if (runtime->remote_input_.Push(remote_id, binary_action) ==
        RemoteInputDispatcher::Result::overflow)
      LOG_WARN(
          "Remote input queue overflow: clearing stale input and releasing "
          "keys/buttons");
    return;
  }


  const std::string wire_id = handler->WireId(remote_id);
  MiniRtcPeerPtr* bound_peer =
      handler->IsDirect() ? handler->DirectPeer() : runtime->peer_;
  std::string json_str(data, size);
  if (viewer && source_id == viewer->control_data_label_ &&
      json_str.size() <= 96 && json_str.find("\"android_editor\"") != std::string::npos &&
      viewer->remote_platform_atomic_.load() == HostPlatform::Android &&
      !viewer->closing_ && viewer->connection_status_ == MiniRtcConnectionConnected) {
    const auto msg = nlohmann::json::parse(json_str, nullptr, false);
    if (msg.is_object() && msg.value("type", nlohmann::json{}) == "android_editor") {
      auto editor = msg.find("editor");
      if (editor != msg.end() && editor->is_number_unsigned() && *editor <= INT32_MAX)
        viewer->android_editor_ = editor->get<int>();
      return;
    }
  }
  if (json_str.find("\"host_disconnect\"") != std::string::npos) {
    if (viewer && source_id == viewer->control_data_label_) {
      const auto msg = nlohmann::json::parse(json_str, nullptr, false);
      if (msg.is_object() && msg.value("type", nlohmann::json{}) == "host_disconnect") {
        viewer->host_restarting_.store(false, std::memory_order_release);
        viewer->host_disconnected_.store(true, std::memory_order_release);
        LOG_INFO("Remote host explicitly disconnected controller: id={}", remote_id);
        return;
      }
    }
  }
  if (json_str.find("\"host_restarting\"") != std::string::npos) {
    if (viewer && source_id == viewer->control_data_label_ &&
        !viewer->closing_ && viewer->connection_established_ && !viewer->host_disconnected_ &&
        !viewer->host_restarting_ && json_str.size() <= 512) {
      if (const auto notice = updates::ParseHostRestartingMessage(json_str)) {
        viewer->host_restart_retry_after_ms_.store(notice->retry_after_ms,
                                                   std::memory_order_relaxed);
        viewer->host_restart_window_ms_.store(notice->window_ms,
                                              std::memory_order_relaxed);
        viewer->host_restart_notice_ns_.store(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count(),
            std::memory_order_relaxed);
        viewer->host_restarting_.store(true, std::memory_order_release);
        LOG_INFO("Remote host announced update restart: id={}, retry_after_ms={}, window_ms={}",
                 remote_id, notice->retry_after_ms, notice->window_ms);
      }
    }
    return;
  }
  if (json_str.find("\"automation_result\"") != std::string::npos) {
    auto result = nlohmann::json::parse(json_str, nullptr, false);
    if (result.is_object() && result.value("type", nlohmann::json{}) == "automation_result") {
      // Only the live host of this viewer answers its requests. The UI drains
      // them; an unread backlog gives up its oldest reply first.
      if (viewer && source_id == viewer->control_data_label_ && !viewer->closing_ &&
          viewer->connection_status_ == MiniRtcConnectionConnected &&
          result.value("version", nlohmann::json{}) == 1 &&
          result.value("id", nlohmann::json{}).is_number_unsigned()) {
        // The UI reads one flat object per request: the host's result fields
        // on success, its error code otherwise.
        const bool ok = result.value("ok", nlohmann::json{}) == true;
        const auto body = result.find("result");
        nlohmann::json entry = ok && body != result.end() && body->is_object()
            ? std::move(*body) : nlohmann::json::object();
        entry["request_id"] = std::move(result["id"]);
        if (!ok) {
          entry["ok"] = false;
          entry["error"] = result.value("error", nlohmann::json{});
        } else if (!entry.contains("ok")) {
          entry["ok"] = true;
        }
        auto text = entry.dump();
        std::lock_guard lock(viewer->automation_results_mutex_);
        const auto id = entry.at("request_id").get<uint64_t>();
        if (id > UINT32_MAX) {
          if (id == viewer->agent_automation_id_ &&
              viewer->agent_automation_binding_ == viewer->media_binding_.load() &&
              viewer->agent_automation_result_.empty() && text.size() <= 64 * 1024)
            viewer->agent_automation_result_ = std::move(text);
          return;
        }
        auto& results = viewer->automation_results_;
        if (results.size() >= gui_detail::RemoteSession::kMaxAutomationResults) results.pop_front();
        results.push_back(std::move(text));
      }
      return;
    }
  }
  if (json_str.find("\"automation\"") != std::string::npos) {
    const auto request = nlohmann::json::parse(json_str, nullptr, false);
    if (request.is_object() && request.value("type", nlohmann::json{}) == "automation") {
      if (!viewer && source_id == runtime->control_data_label_ &&
          runtime->ControllerEvents(remote_id).get() == handler &&
          runtime->IsAuthorizedController(remote_id))
        runtime->HandleAutomation(remote_id, request);
      return;
    }
  }
  const auto preview_json =
      (json_str.find("\"deskhub_preview") != std::string::npos ||
       json_str.find("\"session_watch_only\"") != std::string::npos)
          ? nlohmann::json::parse(json_str, nullptr, false)
          : nlohmann::json{};
  if (preview_json.is_object() &&
      preview_json.value("type", nlohmann::json{}) == "session_watch_only") {
    if (!viewer && source_id == runtime->control_data_label_ &&
        runtime->IsAuthorizedController(remote_id)) {
      runtime->transfers_.SetControllerWatchOnly(
          remote_id, preview_json.value("enabled", nlohmann::json{}));
    }
    return;
  }
  if (preview_json.is_object() &&
      preview_json.value("type", nlohmann::json{}) == "deskhub_preview") {
    if (source_id != runtime->control_data_label_ ||
        !runtime->IsAuthorizedController(remote_id))
      return;
    const auto subscription = PreviewSubscription::Parse(preview_json);
    if (!subscription) return;
    runtime->transfers_.SetControllerWatchOnly(
        remote_id, preview_json.value("watch_only", nlohmann::json{}));
    const auto previous = runtime->preview_subscriptions_.Get(remote_id);
    const auto apply_demand = [&] {
      runtime->UpdateControllerMedia(remote_id, subscription->fps > 0, subscription->audio);
    };
    if (runtime->managed_host_frontend_ && !handler->IsDirect()) {
      if (runtime->preview_subscriptions_.Set(remote_id, *subscription)) apply_demand();
      return;  // The persistent host has already applied/acknowledged this.
    }
    // Stop feeding this peer immediately, even if the codec is not ready
    // to apply a pause. Never let a delayed older request reactivate it.
    if (!subscription->fps && !subscription->audio &&
        (!previous || subscription->IsNewerThan(*previous))) apply_demand();
    bool accepted = true;
    // Apply encoder quality to this controller only; other controllers retain
    // their own demand. MiniRTC owns per-peer video/audio pause state.
    if (!previous || subscription->IsNewerThan(*previous)) {
      // Apply resolution bounds before any encoder reconfiguration so a single
      // UpdateVideoSettings sees the anchored ceiling immediately.
      if (subscription->fps && (!previous || previous->width != subscription->width ||
          previous->height != subscription->height))
        accepted = MiniRtcUpdateVideoResolution(bound_peer, wire_id.data(),
                                         wire_id.size(), subscription->width,
                                         subscription->height) == 0;
      const bool video_settings_changed =
          !previous || previous->fps == 0 ||
          previous->quality != subscription->quality ||
          previous->EffectiveFrameRate() != subscription->EffectiveFrameRate() ||
          previous->adaptive_resolution != subscription->adaptive_resolution;
      if (accepted && subscription->fps > 0 && video_settings_changed)
        accepted = MiniRtcUpdateVideoSettings(
                       bound_peer, wire_id.data(), wire_id.size(),
                       static_cast<MiniRtcVideoQuality>(subscription->quality),
                       subscription->EffectiveFrameRate(),
                       MiniRtcVideoDegradationPreference::MaintainResolution) == 0;
      if (accepted && subscription->fps && (!previous || previous->max_bitrate_bps.value_or(0) !=
                                       subscription->max_bitrate_bps.value_or(0)))
        accepted = MiniRtcUpdateVideoBitrateLimit(
                       bound_peer, wire_id.data(), wire_id.size(),
                       subscription->max_bitrate_bps.value_or(0)) == 0;
      if (accepted)
        accepted =
            MiniRtcSetVideoSendPaused(bound_peer, wire_id.data(), wire_id.size(),
                               subscription->fps == 0) == 0;
      if (accepted)
        accepted =
            MiniRtcSetAudioSendPaused(bound_peer, wire_id.data(), wire_id.size(),
                               !subscription->audio) == 0;
    }
    if (accepted && runtime->preview_subscriptions_.Set(remote_id, *subscription)) {
      apply_demand();
      if (!previous || previous->hdr != subscription->hdr || previous->hdr_main10 != subscription->hdr_main10 ||
          previous->fps != subscription->fps ||
          previous->width != subscription->width || previous->height != subscription->height)
        runtime->devices_.OnCaptureSubscriptionChanged();
    }
    auto status = nlohmann::json{{"type", "deskhub_preview_status"},
        {"version", subscription->version}, {"request_id", subscription->request_id},
        {"accepted", accepted}};
#if defined(_WIN32) || (defined(__APPLE__) && defined(__aarch64__))
    if (subscription->hdr.value_or(false)) {
      status["hdr_source"] = runtime->devices_.IsHdrOutputActive();
      status["hdr_444"] = MiniRtcIsVideo444Enabled(bound_peer, wire_id.c_str());
      if (subscription->hdr_main10)
        status["hdr_main10"] = accepted && MiniRtcIsHevc420Enabled(bound_peer, wire_id.c_str());
    }
#endif
    const auto reply = status.dump();
    PeerSendReliableDataFrameToPeer(bound_peer, reply.data(), reply.size(),
                                runtime->control_data_label_.c_str(),
                                wire_id.data(), wire_id.size());
    return;
  }
  if (preview_json.is_object() &&
      preview_json.value("type", nlohmann::json{}) ==
          "deskhub_preview_status") {
    if (auto props = runtime->FindRemoteSession(remote_id);
        props && source_id == props->control_data_label_) {
      try {
        if ((preview_json.at("version") == 1 ||
             preview_json.at("version") == 2) &&
            preview_json.at("request_id").is_number_unsigned() &&
            preview_json.at("request_id").get<uint64_t>() > 0 &&
            preview_json.at("request_id").get<uint64_t>() <= UINT32_MAX &&
            preview_json.at("accepted").is_boolean()) {
          if (props->hdr_request_id_.load() == preview_json.at("request_id").get<uint32_t>()) {
            props->hdr_status_.store(!preview_json.contains("hdr_444") ? "hdr_host_unavailable" :
                preview_json.at("hdr_444") != true ? "hdr_requires_444" :
                preview_json.at("hdr_source") != true ? "hdr_source_unavailable" : "hdr_stream_unavailable");
          }
          props->preview_accepted_ = preview_json.at("accepted").get<bool>();
          props->preview_ack_ = preview_json.at("request_id").get<uint32_t>();
        }
      } catch (...) {
      }
    }
    return;
  }
  if (json_str.find("\"trackpad_unavailable\"") != std::string::npos && viewer &&
      source_id == viewer->control_data_label_) {
    const auto notice = nlohmann::json::parse(json_str, nullptr, false);
    if (notice.is_object() && notice.value("type", nlohmann::json{}) == "trackpad_unavailable") {
      viewer->trackpad_failed_ = true;
      viewer->trackpad_backend_ = 0;
      return;
    }
  }
  if (json_str.find("\"kind\"") != std::string::npos) {
    const auto gesture = nlohmann::json::parse(json_str, nullptr, false);
    if (gesture.is_object() &&
        gesture.value("type", nlohmann::json{}) ==
            static_cast<int>(ControlType::trackpad_gesture)) {
      if (!viewer && source_id == runtime->control_data_label_ &&
          runtime->IsAuthorizedController(remote_id)) {
        std::shared_lock admission(runtime->connection_status_mutex_);
        const auto& entries = runtime->incoming_sessions_.rows();
        const auto row = entries.find(remote_id);
        if (row == entries.end() || row->second.watch_only || row->second.data_only() ||
            !gesture.value("kind", nlohmann::json{}).is_string()) return;
        const auto& kind = gesture.at("kind").get_ref<const std::string&>();
        if (kind == "contacts") {
#ifdef _WIN32
          trackpad::Frame frame;
          if ((runtime->managed_host_frontend_ && !handler->IsDirect()) ||
              size > 512 || !trackpad::Parse(gesture, frame)) return;
          const bool failed = !trackpad::Apply(remote_id, row->second.ticket, frame);
          admission.unlock();
          if (failed) {
            static constexpr char unavailable[] = R"({"type":"trackpad_unavailable"})";
            runtime->SendControllerData(remote_id, unavailable, sizeof(unavailable)-1,
                                        runtime->control_data_label_.c_str());
          }
#endif
          return;
        }
        admission.unlock();
        if (kind != "scroll" && kind != "pinch") return;
        for (const char* name : {"phase", "x", "y", "dx", "dy", "delta"}) {
          const auto it = gesture.find(name);
          if (it != gesture.end() && (!it->is_number() || std::abs(it->get<double>()) > 100000)) return;
        }
        const int phase = gesture.value("phase", 1);
        if (phase < 0 || phase > 2) return;
        const double nx = std::clamp(gesture.value("x", 0.5), 0.0, 1.0);
        const double ny = std::clamp(gesture.value("y", 0.5), 0.0, 1.0);
        const double delta = gesture.value("delta", 0.0);
        const double dx = gesture.value("dx", 0.0);
        const double dy = gesture.value("dy", 0.0);
        const int display_id = runtime->ControllerDisplay(remote_id);
        if (display_id < 0) return;
        if (gesture.contains("display_id") && gesture["display_id"] != display_id) return;
        const auto bounds = runtime->devices_.DisplayBoundsAt(display_id);
        if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;
        const int sx = bounds.left +
            static_cast<int>(std::lround(nx * (std::max)(1, bounds.right - bounds.left - 1)));
        const int sy = bounds.top +
            static_cast<int>(std::lround(ny * (std::max)(1, bounds.bottom - bounds.top - 1)));
#ifdef _WIN32
        if (!runtime->managed_host_frontend_ || handler->IsDirect()) {
          InjectTrackpadGestureOnUserDesktop(
              sx, sy, kind == "pinch", phase, delta, dx, dy);
        }
#elif defined(__APPLE__)
        if (CGEventSourceRef source =
                CGEventSourceCreate(kCGEventSourceStateHIDSystemState)) {
          const CGPoint pt = CGPointMake(sx, sy);
          if (kind == "pinch") {
            // Native macOS Trackpad Zoom Gesture (NSEventTypeGesture / kIOHIDEventTypeZoom).
            if (CGEventRef ev = CGEventCreate(source)) {
              CGEventSetType(ev, static_cast<CGEventType>(29));
              CGEventSetLocation(ev, pt);
              CGEventSetIntegerValueField(ev, static_cast<CGEventField>(110), 8);
              CGEventSetDoubleValueField(ev, static_cast<CGEventField>(113),
                                         phase == 1 ? delta : 0.0);
              const int64_t cg_phase = (phase == 0) ? 1 : (phase == 2 ? 4 : 2);
              CGEventSetIntegerValueField(ev, static_cast<CGEventField>(132), cg_phase);
              CGEventPost(kCGHIDEventTap, ev);
              CFRelease(ev);
            }
          } else if (kind == "scroll") {
            if (CGEventRef ev = CGEventCreateScrollWheelEvent2(
                    source, kCGScrollEventUnitPixel, 2, 0, 0, 0)) {
              CGEventSetLocation(ev, pt);
              CGEventSetIntegerValueField(ev, kCGScrollWheelEventIsContinuous, 1);
              const int64_t cg_phase = (phase == 0) ? 1 : (phase == 2 ? 4 : 2);
              CGEventSetIntegerValueField(ev, kCGScrollWheelEventScrollPhase, cg_phase);
              if (phase == 1) {
                CGEventSetIntegerValueField(ev, kCGScrollWheelEventDeltaAxis1,
                                            static_cast<int64_t>(std::llround(dy)));
                CGEventSetIntegerValueField(ev, kCGScrollWheelEventDeltaAxis2,
                                            static_cast<int64_t>(std::llround(dx)));
                CGEventSetIntegerValueField(ev, kCGScrollWheelEventFixedPtDeltaAxis1,
                                            static_cast<int64_t>(dy * 65536.0));
                CGEventSetIntegerValueField(ev, kCGScrollWheelEventFixedPtDeltaAxis2,
                                            static_cast<int64_t>(dx * 65536.0));
                CGEventSetDoubleValueField(ev, kCGScrollWheelEventPointDeltaAxis1, dy);
                CGEventSetDoubleValueField(ev, kCGScrollWheelEventPointDeltaAxis2, dx);
              }
              CGEventPost(kCGHIDEventTap, ev);
              CFRelease(ev);
            }
          }
          CFRelease(source);
        }
#endif
      }
      return;
    }
  }
  if (json_str.find("\"action\"") != std::string::npos) {
    const auto annotation = nlohmann::json::parse(json_str, nullptr, false);
    if (IsRemoteAnnotationMessage(annotation)) {
      // Host-side only: an authorized controller may draw over the host's
      // own desktop, never the other way around.
      if (!viewer && source_id == runtime->control_data_label_ &&
#ifdef _WIN32
          (!runtime->unattended_host_ || IsCurrentSessionUserDesktopActive()) &&
#else
          !runtime->unattended_host_ &&
#endif
          runtime->IsAuthorizedController(remote_id)) {
        const auto action_it = annotation.find("action");
        if (action_it != annotation.end() && action_it->is_string()) {
          const std::string& action =
              action_it->get_ref<const std::string&>();
          if (action == "clear") {
            HostAnnotationClear();
          } else if (action == "undo") {
            HostAnnotationUndo();
          } else if (action == "stroke") {
            int display_id = -1;
            HostAnnotationStroke stroke;
            if (ReadRemoteAnnotationDisplayId(annotation, display_id) &&
                ParseRemoteAnnotationStroke(annotation, stroke)) {
              if (runtime->ControllerDisplay(remote_id) < 0) return;
              auto bounds = runtime->devices_.DisplayBoundsAt(display_id);
              if (bounds.right <= bounds.left ||
                  bounds.bottom <= bounds.top) {
                bounds = runtime->devices_.DisplayBoundsAt(
                    runtime->ControllerDisplay(remote_id));
              }
              if (bounds.right <= bounds.left ||
                  bounds.bottom <= bounds.top) {
                const auto displays = runtime->devices_.display_info_list();
                for (std::size_t index = 0; index < displays.size(); ++index) {
                  if (displays[index].is_primary) {
                    bounds = runtime->devices_.DisplayBoundsAt(
                        static_cast<int>(index));
                    break;
                  }
                }
              }
              if (bounds.right <= bounds.left ||
                  bounds.bottom <= bounds.top) {
                bounds = runtime->devices_.DisplayBoundsAt(0);
              }
#ifdef _WIN32
              if ((bounds.right <= bounds.left || bounds.bottom <= bounds.top) &&
                  runtime->managed_host_frontend_) {
                std::lock_guard lock(runtime->local_host_state_mutex_);
                bounds = runtime->mirrored_drag_bounds_;
              }
              if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) {
                const int sw = GetSystemMetrics(SM_CXSCREEN);
                const int sh = GetSystemMetrics(SM_CYSCREEN);
                if (sw > 0 && sh > 0) bounds = {0, 0, sw, sh};
              }
#endif
              const int width = bounds.right - bounds.left;
              const int height = bounds.bottom - bounds.top;
              if (width > 0 && height > 0) {
                HostAnnotationAddStroke(bounds.left, bounds.top, width, height,
                                        stroke);
              }
            }
          }
        }
      }
      return;
    }
  }
  RemoteAction remote_action{};
  if (!remote_action.from_json(json_str)) {
    LOG_ERROR("Failed to parse RemoteAction JSON payload");
    return;
  }

  if (remote_action.type == ControlType::host_mute_status) {
    if (viewer && source_id == viewer->control_data_label_ && !viewer->closing_ &&
        viewer->connection_status_ == MiniRtcConnectionConnected)
      viewer->host_output_mute_ = remote_action.host_mute_state;
    return;
  }
  if (remote_action.type == ControlType::microphone_request) {
    if (!viewer && source_id == runtime->control_data_label_)
      runtime->HandleMicrophoneRequest(remote_id, handler, remote_action.microphone);
    return;
  }
  if (remote_action.type == ControlType::microphone_status) {
    if (viewer && viewer->peer_events_.get() == handler && source_id == viewer->control_data_label_ &&
        viewer->connection_status_ == MiniRtcConnectionConnected && !viewer->closing_)
      runtime->HandleMicrophoneStatus(*viewer, remote_action.microphone);
    return;
  }

  if (remote_action.type == ControlType::display_source_status) {
    if (viewer && source_id == viewer->control_data_label_ && !viewer->closing_ &&
        viewer->connection_status_ == MiniRtcConnectionConnected) {
      std::lock_guard lock(viewer->display_resolution_mutex_);
      viewer->display_resolution_.AcknowledgeSource(remote_action.resolution_change,
                                                   DisplayResolutionState::Clock::now());
    }
    return;
  }
  if (remote_action.type == ControlType::session_virtual_display_status) {
    if (viewer && viewer->peer_events_.get() == handler && source_id == viewer->control_data_label_ &&
        !viewer->closing_ && viewer->connection_status_ == MiniRtcConnectionConnected) {
      const auto& v = remote_action.virtual_display;
      std::lock_guard lock(viewer->display_resolution_mutex_);
      viewer->display_resolution_.CompleteVirtual(v.request_id, v.create, v.accepted, v.display_key,
                                                  DisplayResolutionState::Clock::now());
    }
    return;
  }
  if (remote_action.type == ControlType::session_virtual_display) {
    const bool host_ready =
#ifdef _WIN32
        !runtime->unattended_host_ || IsCurrentSessionUserDesktopActive();
#else
        !runtime->unattended_host_;
#endif
    if (!viewer && source_id == runtime->control_data_label_ &&
        (!runtime->managed_host_frontend_ || handler->IsDirect()) && host_ready)
      runtime->QueueSessionVirtualDisplay(remote_id, handler, remote_action.virtual_display);
    return;
  }
  if (remote_action.type == ControlType::super_screen_disconnect_status) {
    if (!viewer || source_id != viewer->control_data_label_ || viewer->closing_ ||
        viewer->connection_status_ != MiniRtcConnectionConnected) return;
    {
      std::lock_guard lock(viewer->super_screen_mutex_);
      const auto& reply = remote_action.super_screen;
      if (reply.request_id != viewer->next_super_screen_request_id_ ||
          reply.keep_on_disconnect != viewer->super_screen_disconnect_intent_) return;
      viewer->super_screen_disconnect_ack_ = reply.request_id;
      viewer->super_screen_disconnect_accepted_ = reply.accepted;
    }
    viewer->super_screen_disconnect_cv_.notify_one();
    return;
  }
  if (remote_action.type == ControlType::super_screen_disconnect) {
#if defined(_WIN32) || defined(__APPLE__)
    const bool host_ready =
#ifdef _WIN32
        !runtime->unattended_host_ || IsCurrentSessionUserDesktopActive();
#else
        !runtime->unattended_host_;
#endif
    if (viewer || source_id != runtime->control_data_label_ || !host_ready ||
        (runtime->managed_host_frontend_ && !handler->IsDirect()) ||
        runtime->ControllerEvents(remote_id).get() != handler ||
        !runtime->IsAuthorizedController(remote_id)) return;
    remote_action.type = ControlType::super_screen_disconnect_status;
    auto& command = remote_action.super_screen;
    bool accepted = false;
#ifdef _WIN32
    accepted = runtime->devices_.SetSuperScreenKeepOnDisconnect(
        remote_id, command.keep_on_disconnect);
#endif
    if (runtime->SetSessionVirtualKeepOnDisconnect(remote_id, command.keep_on_disconnect)) {
      accepted = true;
    }
    command.accepted = accepted;
    const auto reply = remote_action.to_json();
    runtime->SendControllerData(remote_id, reply.data(), reply.size(),
                                runtime->control_data_label_.c_str());
#endif
    return;
  }
  if (remote_action.type == ControlType::super_screen ||
      remote_action.type == ControlType::super_screen_status) {
    runtime->HandleSuperScreenAction(remote_id, handler, source_id, remote_action);
    return;
  }
  if (remote_action.type == ControlType::display_resolution_status ||
      remote_action.type == ControlType::display_scale_status ||
      remote_action.type == ControlType::restore_display_resolution_status) {
    if (auto props = viewer; props && props->peer_events_.get() == handler &&
        source_id == props->control_data_label_ && !props->closing_ &&
        props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
      std::lock_guard lock(props->display_resolution_mutex_);
      props->display_resolution_.Expire(SDL_GetTicks());
      if (props->display_resolution_.Complete(remote_action.resolution_change,
              std::move(remote_action.display_resolutions))) {
        const auto& change = remote_action.resolution_change;
        if (change.restore) {
          if (!runtime->config_center_->ForgetRemoteDisplayPreference(props->device_preference_key_, change.display_key))
            LOG_WARN("Could not clear remembered remote display resolution");
        } else if (props->display_resolution_.remember_requested &&
                   !props->device_preference_key_.empty() &&
                   !runtime->config_center_->RememberRemoteDisplayPreference(props->device_preference_key_,
                       {change.display_key, change.resolution})) {
          LOG_WARN("Could not save remote display resolution");
        }
      }
    }
    return;
  }
  if (remote_action.type == ControlType::display_resolution ||
      remote_action.type == ControlType::display_scale ||
      remote_action.type == ControlType::restore_display_resolution) {
    const bool host_ready =
#ifdef _WIN32
        !runtime->unattended_host_ || IsCurrentSessionUserDesktopActive();
#else
        !runtime->unattended_host_;
#endif
    if (!viewer && (source_id == runtime->control_data_label_ ||
        (remote_action.type == ControlType::display_resolution && source_id == kWebControlStream)) &&
        (remote_action.type == ControlType::display_resolution || (host_ready &&
         (!runtime->managed_host_frontend_ || handler->IsDirect()))))
      runtime->QueueDisplayResolutionChange(remote_id, handler, remote_action.resolution_change);
    return;
  }
  if (remote_action.type == ControlType::video_codec_status) {
    if (auto props = runtime->FindRemoteSession(remote_id);
        props && source_id == props->control_data_label_ &&
        !props->closing_ &&
        props->connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
      props->net_traffic_stats_.StoreRemoteVideoEncoder(remote_action.vcs.encoder);
    }
    return;
  }

  if (remote_action.type == ControlType::video_settings_status) {
    MiniRtcPeerPtr* target_peer = nullptr;
    VideoSettings applied{};
    bool sync_local_peer = false;
    if (auto props = runtime->FindRemoteSession(remote_id)) {
      if (source_id != props->control_data_label_) return;
      {
        std::lock_guard lock(props->video_settings_mutex_);
        if (!props->video_settings_supported_) return;
        if (!props->live_video_settings_.Acknowledge(remote_action.vs)) return;
        LOG_INFO("Live video settings: request={} accepted={} fps={} quality={}",
                 remote_action.vs.request_id, remote_action.vs.accepted,
                 remote_action.vs.frame_rate, remote_action.vs.quality);
        if (remote_action.vs.accepted) {
          props->applied_video_settings_ = remote_action.vs;
          applied = remote_action.vs;
          sync_local_peer = applied.frame_rate > 0;
        }
        props->video_settings_ = props->applied_video_settings_;
      }
      if (sync_local_peer) {
        target_peer = handler->IsDirect() ? handler->DirectPeer() : props->peer_;
      }
    }
    if (sync_local_peer && target_peer != nullptr) {
      MiniRtcUpdateVideoSettings(
          target_peer, wire_id.data(), wire_id.size(),
          static_cast<MiniRtcVideoQuality>(applied.quality), applied.frame_rate,
          MiniRtcVideoDegradationPreference::MaintainResolution);
    }
    return;
  }
  if (remote_action.type == ControlType::video_settings) {
    // Web multiplexes its reliable control actions on a single DataChannel.
    // Accept that transport's source alias while retaining controller admission.
    if ((source_id != runtime->control_data_label_ &&
         source_id != kWebControlStream) ||
        !runtime->IsAuthorizedController(remote_id))
      return;
    auto& settings = remote_action.vs;
    settings.adaptive_resolution = static_cast<uint8_t>(VideoAdaptiveResolutionMode::kDisabled);
    const int effective_preference = settings.preference =
        static_cast<int>(MiniRtcVideoDegradationPreference::MaintainResolution);
    remote_action.vs.accepted =
        MiniRtcUpdateVideoSettings(
            bound_peer, wire_id.data(), wire_id.size(),
            static_cast<MiniRtcVideoQuality>(settings.quality), settings.frame_rate,
            static_cast<MiniRtcVideoDegradationPreference>(effective_preference)) == 0;
    LOG_INFO(
        "Video settings: source={} request={} quality={} fps={} preference={} "
        "adaptive={} accepted={}",
        source_id, settings.request_id, settings.quality, settings.frame_rate,
        effective_preference, static_cast<int>(settings.adaptive_resolution),
        remote_action.vs.accepted);
    remote_action.type = ControlType::video_settings_status;
    const auto message = remote_action.to_json();
    PeerSendReliableDataFrameToPeer(bound_peer, message.data(), message.size(),
                                runtime->control_data_label_.c_str(),
                                wire_id.data(), wire_id.size());
    return;
  }
  if (remote_action.type == ControlType::privacy_status) {
    if (auto props = runtime->FindRemoteSession(remote_id)) {
      if (source_id != props->control_data_label_) return;
      std::lock_guard lock(props->privacy_status_mutex_);
      if (!props->privacy_status_received_ ||
          static_cast<int32_t>(remote_action.ps.revision - props->privacy_status_.revision) >= 0) {
        if (props->privacy_status_received_ &&
            static_cast<int32_t>(remote_action.ps.local_unlock_revision -
                                 props->privacy_status_.local_unlock_revision) > 0)
          props->privacy_unlock_notice_ = true;
        if (remote_action.ps.state == PrivacyState::on)
          props->privacy_unlock_notice_ = false;
        props->privacy_status_ = remote_action.ps;
        props->privacy_status_received_ = true;
        props->privacy_status_tick_ = SDL_GetTicks();
        if (static_cast<int32_t>(remote_action.ps.revision - props->privacy_request_revision_) > 0 &&
            remote_action.ps.state != PrivacyState::starting &&
            remote_action.ps.state != PrivacyState::stopping)
          props->privacy_command_pending_ = false;
      }
    }
    return;
  }
  if (remote_action.type == ControlType::privacy_command) {
    if (runtime->unattended_host_) return;
    if (source_id == runtime->control_data_label_)
      runtime->QueuePrivacyCommand(remote_id, remote_action.pc);
    return;
  }
  if (remote_action.type == ControlType::cursor_mode_request) {
    // Reliable control stream only. Web viewers consume the shared encoded
    // frames and cannot negotiate a local cursor policy.
    if (source_id != runtime->control_data_label_ ||
        remote_id.find("web") != std::string::npos)
      return;
    // Mirrored (non-LAN) controllers use the service-owned capture path;
    // this runtime cannot apply the request or observe its result.
    if (runtime->managed_host_frontend_ &&
        remote_id.rfind("lan/", 0) != 0)
      return;
    if (!runtime->IsAuthorizedController(remote_id)) return;
    runtime->RequestHostCursorMode(remote_id, remote_action.cursor_mode);
    return;
  }
  if (remote_action.type == ControlType::cursor_mode_state) {
    if (auto props = runtime->FindRemoteSession(remote_id)) {
      // Only the host owns cursor policy; accept the acknowledgement solely
      // on the negotiated reliable control stream and only after the host
      // advertised the capability. The echoed requested mode lets the
      // controller discard a response that belongs to an older request.
      if (source_id != props->control_data_label_ ||
          !props->supports_cursor_modes_.load(std::memory_order_acquire))
        return;
      props->cursor_mode_ack_.store(
          EncodeCursorModeAck(remote_action.cursor_mode,
                              remote_action.cursor_embedded),
          std::memory_order_release);
    }
    return;
  }
  if (RemoteInputDispatcher::Accepts(remote_action)) {
    if (!runtime->IsAuthorizedController(remote_id)) return;
    if (remote_action.type == ControlType::service_command &&
        !AllowServiceCommand(bool(viewer), source_id == runtime->control_data_label_,
                             runtime->managed_host_frontend_ && !handler->IsDirect()))
      return;
    if (remote_action.type == ControlType::select_display_source &&
        (source_id != runtime->control_data_label_ ||
         (runtime->managed_host_frontend_ && !handler->IsDirect()))) return;
    if (remote_action.type == ControlType::text_input &&
        source_id != runtime->keyboard_label_) return;
    if (runtime->remote_input_.Push(remote_id, remote_action) ==
        RemoteInputDispatcher::Result::overflow)
      LOG_WARN(
          "Remote input queue overflow: clearing stale input and releasing "
          "keys/buttons");
    return;
  }
  if (remote_action.type == ControlType::audio_capture) {
    if (!runtime->IsAuthorizedController(remote_id)) return;
#ifdef _WIN32
    if (runtime->privacy_.Engaged() && !IsWindowsPrivacyDesktopAvailable())
      runtime->privacy_.SuspendForDesktop();
#endif
  }
  if (remote_action.type == ControlType::service_status) {
    if (auto props = runtime->FindRemoteSession(remote_id)) {
      runtime->ApplyRemoteServiceStatus(*props, remote_action.ss);
    }
    return;
  }

  if (remote_action.type == ControlType::cursor_state) {
    std::shared_ptr<GuiRuntime::RemoteSession> props;
    {
      std::shared_lock lock(runtime->remote_sessions_mutex_);
      auto props_it = runtime->remote_sessions_.find(remote_id);
      if (props_it != runtime->remote_sessions_.end()) {
        props = props_it->second;
      }
    }
    if (!props) {
      return;
    }

    std::lock_guard lock(props->remote_cursor_state_mutex_);
    // Split sequence gating. Shape-authoritative messages ride the ordered
    // reliable mouse stream, so their sequence only competes with earlier
    // shape messages; position updates ride the unreliable data stream and
    // gate on their own sequence. Without the split, an unreliable position
    // overtaking a reliable shape change would mark the shape stale and drop
    // it — losing cursor appearance updates for a full heartbeat.
    const uint32_t seq = remote_action.cs.seq;
    const bool shape_newer =
        !props->remote_cursor_state_received_ ||
        static_cast<int32_t>(seq - props->cursor_shape_seq_) > 0;
    const bool position_newer =
        !props->remote_cursor_state_received_ ||
        static_cast<int32_t>(seq - props->cursor_position_seq_) > 0;
    const bool apply_position = remote_action.cs.position_update && position_newer;
    if (shape_newer || apply_position) {
      const bool changed =
          shape_newer &&
          (!props->remote_cursor_state_received_ ||
           props->remote_cursor_state_.visible != remote_action.cs.visible ||
           props->remote_cursor_state_.shape != remote_action.cs.shape ||
           props->remote_cursor_state_.image_hash != remote_action.cs.image_hash ||
           props->remote_cursor_state_.render_mode !=
               remote_action.cs.render_mode ||
           props->remote_cursor_state_.hidden_reason !=
               remote_action.cs.hidden_reason);
      CursorState merged = remote_action.cs;
      if (props->remote_cursor_state_received_) {
        // Shape-stale messages must never revert appearance fields.
        if (!shape_newer) {
          merged.visible = props->remote_cursor_state_.visible;
          merged.shape = props->remote_cursor_state_.shape;
          merged.render_mode = props->remote_cursor_state_.render_mode;
          merged.hidden_reason = props->remote_cursor_state_.hidden_reason;
          merged.visual_offset_x = props->remote_cursor_state_.visual_offset_x;
          merged.visual_offset_y = props->remote_cursor_state_.visual_offset_y;
          merged.image_hash = props->remote_cursor_state_.image_hash;
          merged.image_width = props->remote_cursor_state_.image_width;
          merged.image_height = props->remote_cursor_state_.image_height;
          merged.hotspot_x = props->remote_cursor_state_.hotspot_x;
          merged.hotspot_y = props->remote_cursor_state_.hotspot_y;
          merged.image_scale = props->remote_cursor_state_.image_scale;
        }
        // Position-stale (or position-suppressed) messages keep the newer
        // position already applied.
        if (!apply_position) {
          merged.position_valid = props->remote_cursor_state_.position_valid;
          merged.x = props->remote_cursor_state_.x;
          merged.y = props->remote_cursor_state_.y;
          merged.display_id = props->remote_cursor_state_.display_id;
        }
      }
      if (shape_newer && remote_action.cs.image_hash != 0 &&
          !remote_action.cursor_image_rgba_rle_b64.empty() &&
          props->remote_cursor_images_.find(remote_action.cs.image_hash) ==
              props->remote_cursor_images_.end()) {
        std::vector<uint8_t> decoded;
        if (DecodeCursorRgbaRleBase64(remote_action.cursor_image_rgba_rle_b64,
                                      remote_action.cs.image_width,
                                      remote_action.cs.image_height, &decoded)) {
          while (props->remote_cursor_image_order_.size() >=
                 GuiRuntime::RemoteSession::kMaxCachedCursorImages) {
            const uint64_t oldest = props->remote_cursor_image_order_.front();
            props->remote_cursor_image_order_.pop_front();
            props->remote_cursor_images_.erase(oldest);
          }
          GuiRuntime::RemoteSession::DecodedCursorImage entry{};
          entry.hash = remote_action.cs.image_hash;
          entry.width = remote_action.cs.image_width;
          entry.height = remote_action.cs.image_height;
          entry.hotspot_x = remote_action.cs.hotspot_x;
          entry.hotspot_y = remote_action.cs.hotspot_y;
          entry.scale = remote_action.cs.image_scale;
          entry.rgba = std::move(decoded);
          props->remote_cursor_image_order_.push_back(entry.hash);
          props->remote_cursor_images_.emplace(entry.hash, std::move(entry));
        }
      }
      merged.seq = std::max(seq, props->remote_cursor_state_.seq);
      if (!props->remote_cursor_state_received_) merged.seq = seq;
      props->remote_cursor_state_ = merged;
      props->remote_cursor_state_received_ = true;
      if (shape_newer) {
        props->cursor_shape_seq_ = seq;
        props->cursor_presentation_.Observe(merged, SDL_GetTicks());
      }
      if (apply_position) props->cursor_position_seq_ = seq;
      if (changed) {
        LOG_DEBUG("Received cursor state: seq={}, visible={}, shape={}, "
                 "mode={}, reason={}",
                 remote_action.cs.seq, remote_action.cs.visible,
                 static_cast<int>(remote_action.cs.shape),
                 static_cast<int>(remote_action.cs.render_mode),
                 static_cast<int>(remote_action.cs.hidden_reason));
      }
    }
    return;
  }

  if (remote_action.type == ControlType::host_infomation) {
    if (source_id == runtime->control_data_label_ || source_id == kWebControlStream) {
      runtime->transfers_.SetBrowserSupport(handler, remote_id,
          remote_action.i.supports_file_browser, remote_action.i.supports_file_pause,
          source_id == runtime->control_data_label_
              ? std::optional{remote_action.i.supports_lan_file_stream} : std::nullopt);
      runtime->transfers_.SetShellDragSupport(handler, remote_id,
          remote_action.i.supports_shell_file_drag);
      runtime->clipboard_.SetFileSupport(remote_id, handler,
          remote_action.i.supports_file_clipboard && remote_action.i.file_clipboard_version == 2);
      runtime->clipboard_.SetImageSupport(remote_id, handler,
          remote_action.i.supports_clipboard_image, remote_action.i.supports_clipboard_image_ack);
    }
    bool is_client_mode = false;
    std::shared_ptr<GuiRuntime::RemoteSession> props;
    {
      std::shared_lock lock(runtime->remote_sessions_mutex_);
      auto props_it = runtime->remote_sessions_.find(remote_id);
      if (props_it != runtime->remote_sessions_.end()) {
        is_client_mode = true;
        props = props_it->second;
      }
    }

    if (is_client_mode) {
      if (props && source_id == props->control_data_label_) {
        std::lock_guard lock(props->remote_version_mutex_);
        props->remote_version_ = remote_action.i.app_version;
        props->remote_capture_method_ = remote_action.i.capture_method;
        props->remote_platform_ = remote_action.i.platform;
        props->remote_platform_atomic_.store(remote_action.i.platform,
                                             std::memory_order_relaxed);
        props->recent_platform_ = remote_action.i.platform;
        // Learn the wake target only on authenticated direct LAN sessions;
        // cloud peers never receive the field and therefore cannot seed one.
        if (props->lan_session_ && remote_action.i.mac_address[0] != '\0') {
          if (const auto wake_mac =
                  lan::ParseMacAddress(remote_action.i.mac_address)) {
            props->recent_wake_mac_address_ = lan::FormatMacAddress(*wake_mac);
            props->recent_connection_dirty_ = true;
          }
        }
      }
      // Negotiate live settings only on the reliable control stream. Old
      // hosts omit this capability and retain their existing video behavior.
      if (props && source_id == props->control_data_label_) {
        if (props->peer_events_.get() == handler) {
          props->gamepad_ticket_ = remote_action.i.gamepad_ticket;
          props->voice_route_ = remote_action.i.voice_route;
          props->supports_microphone_playback_ = remote_action.i.supports_microphone_playback;
          props->host_microphone_allowed_ = remote_action.i.microphone_playback_allowed;
          props->host_true_color_ready_ = remote_action.i.true_color_444_ready;
        }
        std::lock_guard lock(props->video_settings_mutex_);
        const bool first_advertisement = !props->video_settings_supported_;
        props->preview_subscription_supported_ =
            remote_action.i.supports_deskhub_preview;
        props->preview_resolution_supported_ =
            remote_action.i.supports_deskhub_resolution;
        props->preview_fps15_supported_ = remote_action.i.supports_deskhub_fps15;
        props->preview_bandwidth_supported_ = remote_action.i.supports_deskhub_bandwidth;
        props->high_bitrate_supported_ = remote_action.i.supports_high_bitrate;
        if (!props->trackpad_failed_)
          props->trackpad_backend_ = remote_action.i.trackpad_backend;
        props->supports_relative_mouse_ =
            remote_action.i.supports_relative_mouse;
        props->supports_cursor_modes_ =
            remote_action.i.supports_cursor_modes;
        props->supports_cursor_image_ = remote_action.i.supports_cursor_image;
        props->supports_binary_input_ =
            remote_action.i.supports_binary_input;
        props->supports_mouse_side_buttons_ =
            remote_action.i.supports_mouse_side_buttons;
        props->high_fps_supported_ = remote_action.i.supports_high_fps;
        props->clipboard_image_supported_ =
            remote_action.i.supports_clipboard_image;
        props->supports_settings_sync_ = remote_action.i.supports_settings_sync;
        // A reconnecting capable host re-advertises; a stale mute intent
        // re-applies against the fresh session, while a stock host simply
        // never receives a command.
        const bool was_host_mute_capable = props->host_mute_supported_.load();
        props->host_mute_supported_ = remote_action.i.supports_host_mute;
        if (!remote_action.i.supports_host_mute) props->host_output_mute_ = HostMuteState::unknown;
        if (!props->media_paused_for_file_only_ && props->host_mute_supported_.load() && !was_host_mute_capable &&
            props->host_mute_requested_.load() && props->control_mouse_ &&
            !props->watch_only_.load() && !props->view_only_locked_.load()) {
          RemoteAction mute{};
          mute.type = ControlType::host_mute;
          mute.a = true;
          const auto mute_message = mute.to_json();
          MiniRtcSendReliableDataFrame(
              handler->IsDirect() ? handler->DirectPeer() : props->peer_,
              mute_message.data(), mute_message.size(),
              props->control_data_label_.c_str());
        }
        runtime->NotePortForwardPeerSupport(
            remote_id, remote_action.i.supports_port_forward);
        props->video_settings_supported_ =
            remote_action.i.supports_video_settings;
        if (first_advertisement && props->video_settings_supported_) {
          props->live_video_settings_.Reset();
          GuiRuntime::SyncLiveVideoSettingsLocked(
              *props, handler->IsDirect() ? handler->DirectPeer() : props->peer_);
        }
      }
      // client mode
      if (props) {
        // Publish identities and the corresponding ordered names together.
        std::scoped_lock lock(props->remote_version_mutex_, props->display_resolution_mutex_);
        if (source_id == props->control_data_label_) {
          props->display_resolution_.ReplaceDisplays(std::move(remote_action.display_resolutions));
          props->display_resolution_.virtual_supported = remote_action.i.supports_session_virtual_display;
          props->display_resolution_.virtual_limit = remote_action.i.session_virtual_display_limit;
          props->display_resolution_.virtual_modes = std::move(remote_action.session_virtual_modes);
          props->display_resolution_.mode_restore_supported = remote_action.i.supports_display_mode_restore;
          props->supports_super_screen_ = remote_action.i.supports_super_screen;
          props->supports_power_actions_ = remote_action.i.supports_power_actions;
          props->remote_host_info_received_ = true;
        }
        if (props->remote_host_name_.empty()) {
          props->remote_host_name_ = std::string(remote_action.i.host_name,
                                                 remote_action.i.host_name_size);
          LOG_DEBUG("Remote hostname: [{}]", props->remote_host_name_);
        }
        // Preserve legacy hosts' initial display list on their original data
        // channel; live topology updates use the reliable control channel.
        if (source_id == props->control_data_label_ || props->display_info_list_.empty()) {
          props->display_info_list_.clear();
          for (int i = 0; i < remote_action.i.display_num; i++) {
            props->display_info_list_.push_back(
                DisplayInfo(remote_action.i.display_list[i],
                            remote_action.i.left[i], remote_action.i.top[i],
                            remote_action.i.right[i], remote_action.i.bottom[i]));
          }
        }
        props->recent_connection_dirty_ = true;
      }
      FreeRemoteAction(remote_action);
    } else {
      // server mode
      std::string host_name(remote_action.i.host_name,
                            remote_action.i.host_name_size);
      // Legacy viewers have no subscription handshake.
      if ((source_id == kWebControlStream || source_id == runtime->control_data_label_) &&
          !remote_action.i.data_only && !remote_action.i.supports_deskhub_preview &&
          !runtime->preview_subscriptions_.Get(remote_id))
        runtime->UpdateControllerMedia(remote_id, true, true);
      {
        std::unique_lock lock(runtime->connection_status_mutex_);
        runtime->connection_host_names_[remote_id] = host_name;
        runtime->incoming_controllers_changed_ = true;
        if (source_id == runtime->control_data_label_) {
          if (remote_action.i.accepts_host_mute_status && HostAudioMute::Supported() &&
              (!runtime->managed_host_frontend_ || handler->IsDirect())) {
            if (runtime->host_mute_reports_.try_emplace(remote_id, std::nullopt).second)
              runtime->host_mute_report_due_ = true;
          } else {
            runtime->host_mute_reports_.erase(remote_id);
          }
          if (remote_action.i.supports_video_codec_status)
            runtime->codec_status_controllers_.insert(remote_id);
          else
            runtime->codec_status_controllers_.erase(remote_id);
          if (remote_action.i.supports_cursor_image)
            runtime->cursor_image_controllers_.insert(remote_id);
          else
            runtime->cursor_image_controllers_.erase(remote_id);
          if (remote_action.i.supports_cursor_motion && !remote_action.i.data_only &&
              (remote_action.i.platform == HostPlatform::Android ||
               remote_action.i.platform == HostPlatform::IOS))
            runtime->cursor_motion_controllers_.insert(remote_id);
          else
            runtime->cursor_motion_controllers_.erase(remote_id);
        }
      }
      LOG_DEBUG("Remote hostname: [{}]", host_name);
      if (source_id == runtime->control_data_label_) {
        runtime->ReceiveDisplayResolutionStartup(remote_id, handler,
            std::move(remote_action.preferred_display_resolutions));
        runtime->SetControllerPrivacySupport(
            remote_id, remote_action.i.supports_privacy_screen);
        runtime->NotePortForwardPeerSupport(
            remote_id, remote_action.i.supports_port_forward);
      }
      FreeRemoteAction(remote_action);
    }
  } else {
    if (remote_action.type == ControlType::audio_capture) {
      const auto subscription = runtime->preview_subscriptions_.Get(remote_id);
      const bool enabled = subscription ? subscription->audio : remote_action.a;
      if (!subscription) {
        std::unique_lock lock(runtime->connection_status_mutex_);
        if (runtime->incoming_sessions_.WantsVideo(remote_id))
          runtime->incoming_sessions_.SetMedia(remote_id, true, enabled);
      }
      if (!runtime->managed_host_frontend_ || handler->IsDirect())
        MiniRtcSetAudioSendPaused(bound_peer, wire_id.data(), wire_id.size(), !enabled);
    }
    if (remote_action.type == ControlType::host_mute) {
      // Only an authorized controller may mute this machine's speaker. The
      // mute is reference-counted per controller in the runtime, and the
      // original speaker state restores when the last requester unmutes or
      // disconnects, so a mute can never outlive its session.
      if (viewer || source_id != runtime->control_data_label_ || !runtime->IsAuthorizedController(remote_id) ||
          !runtime->ControllerCanInteract(remote_id)) return;
      runtime->ApplyHostMuteCommand(remote_id, remote_action.a);
    }
  }
}

InputOutcome GuiRuntime::ApplyRemoteInput(const std::string& remote_id,
                                  const RemoteAction& remote_action) {
  if (!IsAuthorizedController(remote_id)) return InputOutcome::ignored;
  const bool power = remote_action.type == ControlType::service_command &&
      (remote_action.c.flag == ServiceCommandFlag::shutdown ||
       remote_action.c.flag == ServiceCommandFlag::reboot);
  {
    std::shared_lock lock(connection_status_mutex_);
    if (incoming_sessions_.WatchOnly(remote_id) ||
        (!power && !incoming_sessions_.WantsVideo(remote_id))) return InputOutcome::ignored;
  }
  if (remote_action.type == ControlType::text_input) {
    return keyboard_.ApplyRemoteText(remote_id, remote_action.text);
  }
#ifdef _WIN32
  const bool keyboard_input = remote_action.type == ControlType::keyboard ||
                              remote_action.type == ControlType::keyboard_state;
  if (!keyboard_input && privacy_.Engaged() &&
      !IsWindowsPrivacyDesktopAvailable())
    privacy_.SuspendForDesktop();
#endif
  if (remote_action.type == ControlType::service_command) {
    if (privacy_.Engaged()) {
      privacy_.Fail(
          "Security shortcut requested; privacy screen will turn off");
    }
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
    std::string error;
    if (const auto result = ApplyPowerCommand(remote_action.c.flag, ShutdownSystem,
                                               RebootSystem, &error)) {
      if (!*result) LOG_WARN("Remote power request failed, command={}, error={}",
                             static_cast<int>(remote_action.c.flag), error);
      return *result ? InputOutcome::applied : InputOutcome::failed;
    }
    if (remote_action.c.flag == ServiceCommandFlag::lock_workstation) {
      if (LockScreen()) return InputOutcome::applied;
      LOG_WARN("Remote lock workstation request failed");
      return InputOutcome::failed;
    }
#ifdef _WIN32
    if (remote_action.c.flag == ServiceCommandFlag::send_sas) {
      pending_windows_service_sas_.store(true, std::memory_order_relaxed);
      return InputOutcome::applied;
    }
#endif
#elif defined(__OHOS__)
    if (!SendHarmonySystemShortcut(remote_action.c.flag)) {
      LOG_WARN(
          "Harmony system shortcut unsupported or unauthorized, command={}",
          static_cast<int>(remote_action.c.flag));
      return InputOutcome::failed;
    }
    return InputOutcome::applied;
#endif
    return InputOutcome::ignored;
  }

  const int display = ControllerDisplay(remote_id);
  if (is_server_mode_ && remote_action.type == ControlType::mouse) {
    std::lock_guard lock(remote_pointer_input_mutex_);
    const auto now = std::chrono::steady_clock::now();
    auto [position, first] = last_remote_pointer_input_time_.try_emplace(remote_id, now);
    position->second = now;
    if (first) LOG_INFO("Remote pointer input received");
  }

  if (remote_action.type == ControlType::mouse) {
    if (display < 0) return InputOutcome::ignored;
    return devices_.ApplyRemoteMouse(remote_id, remote_action.m.flag,
        [this, &remote_action, display] {
          return InjectRemoteMouse(remote_action, display);
        });
  } else if (remote_action.type == ControlType::keyboard) {
    return keyboard_.ApplyRemoteEvent(remote_id, remote_action);
  } else if (remote_action.type == ControlType::keyboard_state) {
    return keyboard_.ApplyRemoteState(remote_id, remote_action);
  } else if (remote_action.type == ControlType::display_id ||
             remote_action.type == ControlType::select_display_source) {
    const bool keyed = remote_action.type == ControlType::select_display_source;
    const int slot = keyed ? remote_action.resolution_change.display_id : remote_action.d;
    const int ret = devices_.SwitchDisplay(
        remote_id, slot, keyed ? &remote_action.resolution_change.display_key : nullptr);
    if (keyed) {
      RemoteAction reply{};
      reply.type = ControlType::display_source_status;
      reply.resolution_change = remote_action.resolution_change;
      reply.resolution_change.accepted = (ret == 0);
      const auto msg = reply.to_json();
      SendControllerData(remote_id, msg.data(), msg.size(), control_data_label_.c_str());
    }
    if (ret == 0) {
      return InputOutcome::applied;
    } else {
      LOG_WARN("Display switch skipped, invalid display_id={}", slot);
      return InputOutcome::failed;
    }
  }
  return InputOutcome::ignored;
}

InputOutcome GuiRuntime::InjectRemoteMouse(const RemoteAction& incoming,
                                          int display) {
#if _WIN32
  {
    // The foreground can still be the previous window when the first button
    // edge arrives. Hit-test the physical destination before choosing a route.
    ScopedWindowsPhysicalCoordinates physical_coordinates;
    std::optional<RemoteAction> anchored;
    if (HostRecenteredPointer(incoming.m)) {
      if (incoming.m.flag == MouseFlag::move) return InputOutcome::ignored;
      // Button edges (especially the up after a focus click) must still be
      // delivered, but at the game's cursor rather than the old menu point.
      anchored.emplace();
      anchored->type = ControlType::mouse;
      anchored->m = incoming.m;
      anchored->m.position = MousePosition::current;
    }
    const RemoteAction& remote_action = anchored ? *anchored : incoming;
    std::optional<POINT> target_pt;
    const auto& mouse = remote_action.m;
    // The input dispatcher executes on one worker, with a separate carry
    // from the normal desktop controller.
    static thread_local RelativeMouseCounts service_counts;
    if (mouse.flag == MouseFlag::move || mouse.position == MousePosition::absolute)
      service_counts = {};
    const bool motion = mouse.flag == MouseFlag::move || mouse.flag == MouseFlag::move_relative;
    if (mouse.flag != MouseFlag::move_relative && mouse.position != MousePosition::current) {
      const auto bounds = devices_.DisplayBoundsAt(display);
      int x = 0, y = 0;
      if (!std::isfinite(mouse.x) || !std::isfinite(mouse.y) ||
          !BuildAbsoluteMousePosition(bounds.left, bounds.top, bounds.right - bounds.left,
                                      bounds.bottom - bounds.top, mouse.x, mouse.y, &x, &y))
        return InputOutcome::failed;
      target_pt = POINT{x, y};
    } else if (mouse.flag != MouseFlag::move_relative) {
      POINT cursor{};
      if (GetCursorPos(&cursor)) target_pt = cursor;
    }
    std::string response;
    const bool delivered = DispatchDesktopInput(
        [&] {
          const bool active = IsCurrentSessionUserDesktopActive();
          const bool consent = windows_consent_ui_.load();
          // A move must never wait for the game's window procedure. Keep
          // full point hit-testing for clicks/scroll, and preserve UIPI's
          // explicit zero-insertion fallback and secure-desktop checks.
          return PreferUserDesktopInput(active, consent,
              active && !consent && (motion ? ForegroundWindowNeedsElevatedInput()
                                            : MouseTargetNeedsElevatedInput(target_pt)));
        },
        [&] {
          return SendUserDesktopEvent([&] {
            return devices_.SendMouseCommand(remote_action, display);
          });
        },
        [&]() -> DesktopInputResult {
          int service_x = target_pt ? target_pt->x : 0;
          int service_y = target_pt ? target_pt->y : 0;
          if (remote_action.m.flag == MouseFlag::move_relative) {
            if (!std::isfinite(remote_action.m.dx) ||
                !std::isfinite(remote_action.m.dy)) {
              return {};
            }
            const auto bounds = devices_.DisplayBoundsAt(display);
            const int width = bounds.right - bounds.left;
            const int height = bounds.bottom - bounds.top;
            if (width <= 0 || height <= 0) return {};
            const auto counts = service_counts.Consume(mouse.dx, mouse.dy, width, height);
            service_x = counts.first;
            service_y = counts.second;
            if (service_x == 0 && service_y == 0) return {true, false, false};
          } else if (mouse.position == MousePosition::current &&
                     (!target_pt || !IsCurrentSessionUserDesktopActive())) {
            // A Default-desktop point cannot anchor a click after a switch.
            SecureDesktopCursorSnapshot cursor{};
            if (!SharedSecureDesktopCursorState().Get(&cursor) || !cursor.valid)
              return {};
            service_x = cursor.x;
            service_y = cursor.y;
          }

          response = devices_.SendServiceMouseCommand(
              service_x, service_y, remote_action.m.s,
              static_cast<int>(remote_action.m.flag), remote_action.m.dx,
              remote_action.m.dy);
          auto json = nlohmann::json::parse(response, nullptr, false);
          const bool sent = json.is_object() && json.value("ok", false);
          if (sent && (mouse.position == MousePosition::absolute ||
                       mouse.flag == MouseFlag::move) && target_pt)
            RemotePointerDestinations().Sent(GetTickCount64(), service_x, service_y);
          static thread_local bool logged_service_input = false;
          if (sent && !logged_service_input) {
            logged_service_input = true;
            LOG_INFO("Secure desktop pointer injection succeeded: stage='{}', desktop='{}'",
                     WindowsInputStage(), json.value("desktop", ""));
          }
          const std::string error =
              json.is_object() ? json.value("error", "") : "";
          return {sent, IsDesktopInputSetupPending(error)};
        });
    if (!delivered && !response.empty()) {
      const uint32_t prev_tick = last_local_secure_input_block_log_tick_;
      LogSecureDesktopInputBlocked(&last_local_secure_input_block_log_tick_,
                                   "local", WindowsInputStage().c_str());
      if (last_local_secure_input_block_log_tick_ != prev_tick) {
        LOG_WARN(
            "Secure desktop mouse injection failed, x={}, y={}, wheel={}, "
            "flag={}, response={}",
            remote_action.m.x, remote_action.m.y, remote_action.m.s,
            static_cast<int>(remote_action.m.flag), response);
      }
    }
    return delivered ? InputOutcome::applied : InputOutcome::failed;
  }
#else
  return devices_.SendMouseCommand(incoming, display)
      ? InputOutcome::applied : InputOutcome::failed;
#endif
}

bool GuiRuntime::DecodeBinaryInput(const std::string& remote_id,
                                   const char* data, size_t size,
                                   RemoteAction& output,
                                   RemoteAction* pre_click_motion) {
  input_wire::Decoded decoded{};
  if (!input_wire::Decode(data, size, decoded)) return false;

  // Sequence gating is per-controller because every sender owns an
  // independent sequence space. move_abs drops reordered frames so the
  // cursor never snaps backwards; move_rel_cumulative converts the wire's
  // cumulative counters into the exact loss-immune delta.
  std::lock_guard lock(input_decoder_mutex_);
  auto& decoder = input_decoders_[remote_id];
  switch (decoded.kind) {
    case input_wire::Kind::move_abs:
      if (!decoder.AcceptMoveAbs(decoded.seq)) return false;
      break;
    case input_wire::Kind::move_rel_cumulative: {
      const auto delta = decoder.ConsumeRelative(
          decoded.seq, decoded.cum_dx, decoded.cum_dy, decoded.epoch);
      if (!delta.accepted) return false;
      decoded.action.m.dx = static_cast<float>(delta.dx);
      decoded.action.m.dy = static_cast<float>(delta.dy);
      break;
    }
    case input_wire::Kind::mouse_button: {
      if (!decoded.button_has_cumulative) {
        // Button edges are reliable, positions are not. Deliver an older
        // edge without rewinding a newer motion sample from the other lane.
        if (!decoder.AcceptMoveAbs(decoded.seq)) decoded.action.m.position = MousePosition::current;
        break;
      }
      // Click batch boundary: flush any motion still missing from the
      // unreliable stream before the click. The flush advances the relative
      // sequence gate past the click's own sequence, which also makes
      // late-arriving pre-click motion packets drop harmlessly instead of
      // double-applying their displacement.
      const auto delta = decoder.FlushRelativeForButton(
          decoded.seq, decoded.cum_dx, decoded.cum_dy, decoded.epoch);
      if (delta.accepted && pre_click_motion != nullptr &&
          (delta.dx != 0 || delta.dy != 0)) {
        pre_click_motion->type = ControlType::mouse;
        pre_click_motion->m.flag = MouseFlag::move_relative;
        pre_click_motion->m.x = 0;
        pre_click_motion->m.y = 0;
        pre_click_motion->m.s = 0;
        pre_click_motion->m.dx = static_cast<float>(delta.dx);
        pre_click_motion->m.dy = static_cast<float>(delta.dy);
      }
      break;
    }
    default:
      break;
  }
  output = decoded.action;
  return true;
}

}  // namespace crossdesk

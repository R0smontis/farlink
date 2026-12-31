#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <openssl/crypto.h>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <display_stream_id.h>
#include "localization.h"
#include "network/network_proxy.h"
#include "platform/video_renderer.h"
#include "rd_log.h"
#include "rendering/video_frame_diagnostics.h"
#include "runtime/device_presence_request.h"
#include "platform/host_annotation_overlay.h"
#include "runtime/gui_runtime.h"
#ifdef _WIN32
#include "platform/windows/input/windows_touchpad.h"
#endif

namespace crossdesk {

namespace {
constexpr auto kPresenceProbeTimeout = std::chrono::seconds(5);
constexpr auto kPresenceRefreshInterval = std::chrono::seconds(30);
constexpr auto kPresenceRetryInterval = std::chrono::seconds(1);
// Keep a cancelled probe slot until its response window closes. Reusing the
// same slot immediately would let a delayed response from the cancelled probe
// complete the replacement probe for the same device.
constexpr char kCancelledPresenceProbe[] = "\1cancelled";

// Strict P2P waits 2 s, 3 s and then 5 s between direct attempts.
std::chrono::seconds P2pRetryDelay(unsigned attempt) {
  return std::chrono::seconds(attempt <= 1 ? 2 : attempt == 2 ? 3 : 5);
}

// ICE reached its checks and found no direct path. A rejection, a credential
// prompt or a server cooldown is the user's to resolve and is never retried.
// The caller holds remote_sessions_mutex_.
bool DirectTraversalFailed(gui_detail::RemoteSession& session) {
  using Phase = gui_detail::RemoteSession::NegotiationPhase;
  if (session.connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionFailed ||
      session.negotiation_phase_ != Phase::ice_checking || !session.peer_ ||
      session.credential_rejected_ || session.password_prompt_reset_pending_ ||
      session.host_restarting_) return false;
  const auto auth = session.connection_auth_.Get();
  if (auth.password_required || auth.incorrect_password || auth.retry_after > 0) return false;
  std::lock_guard lock(session.remote_version_mutex_);
  return session.trust_reject_reason_.empty();
}

void ClearSessionCredentialRejection(gui_detail::RemoteSession& session) {
  session.credential_rejected_.store(false, std::memory_order_release);
  session.password_prompt_reset_pending_.store(false, std::memory_order_release);
  std::lock_guard lock(session.remote_version_mutex_);
  session.trust_reject_reason_.clear();
}
}  // namespace

bool GuiRuntime::HasActiveSession() {
  if (lan_ && !lan_->Quiescent()) return true;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    if (std::any_of(remote_sessions_.begin(), remote_sessions_.end(), [](const auto& entry) {
          return entry.second->was_connected_ && !entry.second->closing_;
        })) return true;
  }
  std::shared_lock lock(connection_status_mutex_);
  return std::any_of(connection_status_.begin(), connection_status_.end(),
                     [](const auto& entry) {
                       return entry.second == MiniRtcConnectionStatus::MiniRtcConnectionConnecting ||
                              entry.second == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
                     });
}

void GuiRuntime::ApplyTrueColorToSession(RemoteSession& props, bool enabled) {
  props.true_color_444_ = enabled;
  // Do not change this computer's capture mode when it is also a host.
  // The local viewer's choice applies only to the new outgoing peer.
  if (!props.peer_) {
    props.params_.video_chroma_format = enabled && LocalTrueColorPlaybackAvailable()
        ? MiniRtcVideoChromaFormat::Yuv444 : MiniRtcVideoChromaFormat::Yuv420;
  }
}

bool GuiRuntime::HostTrueColorReady() const {
  return MiniRtcCanEncodeHevc444();
}

bool GuiRuntime::LocalTrueColorPlaybackAvailable() const {
  return MiniRtcCanDecodeHevc444();
}

void GuiRuntime::MuteRemoteAudio(const std::shared_ptr<RemoteSession>& props) {
  if (!props) return;
  std::lock_guard delivery_lock(audio_delivery_mutex_);
  props->audio_capture_button_pressed_ = false;
  devices_.ClearAudio(props->remote_id_);
  // Capable peers stop sending to this controller on the next subscription;
  // old peers remain muted by the local receive gate above.
  props->preview_needs_sync_ = true;
}

void GuiRuntime::UnmuteRemoteAudio(const std::shared_ptr<RemoteSession>& props) {
  if (!props || props->closing_) return;
  props->audio_capture_button_pressed_ = true;
  props->preview_needs_sync_ = true;
  // Also resume capture on old peers, or after a legacy controller stopped it.
  RemoteAction action{};
  action.type = ControlType::audio_capture;
  action.a = true;
  const auto message = action.to_json();
  MiniRtcSendReliableDataFrame(props->peer_, message.data(), message.size(),
                        props->control_data_label_.c_str());
}

void GuiRuntime::ApplyHostMuteCommand(const std::string& remote_id, bool mute) {
  if (!HostAudioMute::Supported()) return;
  std::shared_lock session_lock(connection_status_mutex_);
  if (!incoming_sessions_.rows().contains(remote_id)) return;
  std::lock_guard lock(host_mute_mutex_);
  host_mute_report_due_ = true;
  if (mute) {
    if (!host_audio_mute_) host_audio_mute_ = std::make_unique<HostAudioMute>();
    if (!host_audio_mute_->Active() && !host_audio_mute_->Mute()) {
      LOG_WARN("Host mute request from {} could not mute the output device",
               remote_id);
      return;
    }
    host_mute_requesters_.insert(remote_id);
    return;
  }
  host_mute_requesters_.erase(remote_id);
  // The destructor restores the exact original speaker state; destroying only
  // when the last requester releases keeps concurrent controllers correct.
  if (host_mute_requesters_.empty()) host_audio_mute_.reset();
}

void GuiRuntime::ReleaseHostMute(const std::string& remote_id) {
  std::lock_guard lock(host_mute_mutex_);
  host_mute_requesters_.erase(remote_id);
  if (host_mute_requesters_.empty()) host_audio_mute_.reset();
  host_mute_report_due_ = true;
}

void GuiRuntime::PollHostMuteStatus() {
  const auto now = std::chrono::steady_clock::now();
  if (!host_mute_report_due_.exchange(false) && now < next_host_mute_poll_) return;
  next_host_mute_poll_ = now + std::chrono::seconds(1);
  {
    std::shared_lock lock(connection_status_mutex_);
    if (host_mute_reports_.empty()) return;
  }
  const auto muted = HostAudioMute::ReadDefault();
  const auto state = !muted ? HostMuteState::unknown :
      (*muted ? HostMuteState::muted : HostMuteState::unmuted);
  std::vector<std::pair<std::string, uint64_t>> pending;
  {
    std::shared_lock lock(connection_status_mutex_);
    for (const auto& [id, last] : host_mute_reports_) {
      if (last == state) continue;
      const auto row = incoming_sessions_.rows().find(id);
      if (row != incoming_sessions_.rows().end()) pending.emplace_back(id, row->second.ticket);
    }
  }
  if (pending.empty()) return;
  RemoteAction report{};
  report.type = ControlType::host_mute_status;
  report.host_mute_state = state;
  const auto message = report.to_json();
  for (const auto& [id, ticket] : pending) {
    if (!IsAuthorizedController(id) ||
        SendControllerData(id, message.data(), message.size(), control_data_label_.c_str()) != 0) continue;
    std::unique_lock lock(connection_status_mutex_);
    auto last = host_mute_reports_.find(id);
    if (last != host_mute_reports_.end() && incoming_sessions_.Find(id, ticket)) last->second = state;
  }
}

void GuiRuntime::HandleConnectionStatusChange() {
  if (!signal_connected_ || !peer_) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now - last_presence_request_attempt_at_ < kPresenceRetryInterval) {
    return;
  }
  // Consume the flag before sending so a concurrent reconnect cannot lose its
  // refresh request. Keep it pending while disconnected or after a send error.
  const bool requested = need_to_send_recent_connections_.exchange(false);
  if (!requested && now < next_presence_refresh_at_) {
    return;
  }
  last_presence_request_attempt_at_ = now;
  auto extra_ids = gallery_presence_ids_;
  for (const auto& d : AccountSyncedDevices()) {
    if (!d.device_id.empty() && d.device_id != client_id_) {
      extra_ids.push_back(d.device_id);
    }
  }
  const auto message =
      BuildDevicePresenceRequest(client_id_, recent_connection_ids_, true, {},
                                 extra_ids).dump();
  if (!device_presence_cache_.PrepareForSnapshot()) {
    need_to_send_recent_connections_ = true;
    return;
  }
  if (PeerSendSignalMessage(peer_, message.data(), message.size()) == 0) {
    next_presence_refresh_at_ = now + kPresenceRefreshInterval;
  } else {
    device_presence_cache_.CancelSnapshotRequest();
    need_to_send_recent_connections_ = true;
  }
}

void GuiRuntime::HandlePendingRejoins() {
  need_to_rejoin_ = false;
  std::vector<std::shared_ptr<RemoteSession>> pending;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, props] : remote_sessions_) {
      if (props && props->rejoin_ && !props->closing_)
        pending.push_back(props);
    }
  }
  for (const auto& props : pending) {
    // Password submission already entered the validating state. Let Join
    // report its result even when this device is absent from the presence
    // cache (for example, a newly added DeskHub device). A failed presence
    // probe has no auth callback and would leave the prompt validating forever.
    ConnectTo(props->remote_id_, props->remote_password_,
              props->remember_password_, true, props->wall_managed_.load(),
              {props->true_color_444_, std::nullopt, props->watch_only_.load(),
               props->view_only_locked_.load(), props->media_paused_for_file_only_.load(),
               props->hdr_enabled_.load(), props->ice_ip_family_});
  }
}

void GuiRuntime::HandleP2pRetries() {
  using Status = MiniRtcConnectionStatus;
  const auto now = std::chrono::steady_clock::now();
  std::vector<std::shared_ptr<RemoteSession>> due;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, session] : remote_sessions_) {
      const auto retry = p2p_retries_.find(id);
      if (session->closing_) {
        // An attempt in flight replaces this peer once it has been destroyed.
        if (retry != p2p_retries_.end() && !pending_reconnects_.count(id)) p2p_retries_.erase(retry);
        continue;
      }
      const bool strict = session->requested_connection_mode_ == "p2p" && !session->lan_session_;
      if (strict && DirectTraversalFailed(*session)) {
        auto& state = retry != p2p_retries_.end() ? retry->second : p2p_retries_[id];
        if (!state.waiting) {
          state.waiting = true;
          const auto delay = P2pRetryDelay(++state.attempts);
          state.next = now + delay;
          LOG_INFO("P2P traversal failed; direct attempt {} starts in {} s", state.attempts + 1,
                   delay.count());
        } else if (now >= state.next) {
          state.waiting = false;
          due.push_back(session);
        }
        continue;
      }
      if (retry == p2p_retries_.end()) continue;
      const auto status = session->connection_status_.load();
      // A negotiating attempt keeps its place in the backoff. Anything else
      // connected, was rejected or was closed by the host.
      if (strict && (status == Status::MiniRtcConnectionConnecting ||
                     status == Status::MiniRtcConnectionGathering ||
                     status == Status::MiniRtcConnectionDisconnected)) continue;
      p2p_retries_.erase(retry);
    }
    for (auto it = p2p_retries_.begin(); it != p2p_retries_.end();) {
      if (remote_sessions_.count(it->first) || pending_reconnects_.count(it->first)) ++it;
      else it = p2p_retries_.erase(it);
    }
  }
  for (const auto& session : due) {
    // The replacement peer stays direct-only even when this mode was chosen
    // for one connection and never saved. It never gathers relay candidates.
    pending_connection_mode_overrides_[session->remote_id_] = "p2p";
    ConnectTo(session->remote_id_, "", session->remember_password_, true,
              session->wall_managed_.load(),
              {session->true_color_444_, std::nullopt, session->watch_only_.load(),
               session->view_only_locked_.load(), session->media_paused_for_file_only_.load(),
               session->hdr_enabled_.load(), session->ice_ip_family_});
  }
}

void GuiRuntime::CancelPendingConnection(const std::string& remote_id) {
  pending_reconnects_.erase(remote_id);
  p2p_retries_.erase(remote_id);
  if (auto props = FindRemoteSession(remote_id)) props->rejoin_ = false;
  std::lock_guard lock(pending_presence_probe_mutex_);
  if (pending_presence_remote_id_ != remote_id) return;
  // Do not clear the slot yet. A response already in flight has no request
  // id in the signaling protocol; retaining a tombstone for the five-second
  // probe window prevents it from being attributed to a replacement probe.
  pending_presence_remote_id_ = std::string(kCancelledPresenceProbe);
  pending_presence_result_ready_ = false;
  pending_presence_online_ = false;
  pending_presence_password_.clear();
  pending_presence_remember_password_ = false;
}

void GuiRuntime::RecordConnectionFailure(const std::string& remote_id,
                                         const std::string& password,
                                         bool remember_password) {
  {
    std::unique_lock lock(remote_sessions_mutex_);
    auto& props = remote_sessions_[remote_id];
    if (!props) props = std::make_shared<RemoteSession>();
    props->remote_id_ = remote_id;
    if (!password.empty()) {
      std::strncpy(props->remote_password_, password.c_str(),
                   sizeof(props->remote_password_) - 1);
      props->remote_password_[sizeof(props->remote_password_) - 1] = '\0';
    }
    props->remember_password_ = remember_password;
    props->connection_status_.store(
        MiniRtcConnectionStatus::MiniRtcConnectionFailed);
    ClearSessionCredentialRejection(*props);
  }
  // The UI thread owns both fields; the transport never reads them.
  connection_dialog_target_ = remote_id;
  show_connection_status_window_ = true;
}

void GuiRuntime::HandlePendingPresenceProbe() {
  bool has_action = false;
  bool should_connect = false;
  bool remember_password = false;
  std::string remote_id;
  std::string password;

  {
    std::lock_guard<std::mutex> lock(pending_presence_probe_mutex_);
    if (!pending_presence_probe_ || !pending_presence_result_ready_ ||
        pending_presence_remote_id_ == kCancelledPresenceProbe) {
      return;
    }

    has_action = true;
    should_connect = pending_presence_online_;
    remote_id = pending_presence_remote_id_;
    password = pending_presence_password_;
    remember_password = pending_presence_remember_password_;

    pending_presence_probe_ = false;
    pending_presence_result_ready_ = false;
    pending_presence_online_ = false;
    pending_presence_remote_id_.clear();
    pending_presence_password_.clear();
    pending_presence_remember_password_ = false;
  }
  if (!has_action) {
    return;
  }

  if (should_connect) {
    ConnectTo(remote_id, password.c_str(), remember_password, true);
    return;
  }

  RecordConnectionFailure(remote_id, password, remember_password);
}

void GuiRuntime::HandlePresenceProbeTimeout() {
  const auto now = std::chrono::steady_clock::now();

  bool presence_probe_timed_out = false;
  std::string presence_remote_id;
  std::string presence_password;
  bool presence_remember_password = false;
  {
    std::lock_guard<std::mutex> lock(pending_presence_probe_mutex_);
    if (pending_presence_probe_ && !pending_presence_result_ready_ &&
        now - pending_presence_probe_started_at_ >= kPresenceProbeTimeout) {
      presence_probe_timed_out =
          pending_presence_remote_id_ != kCancelledPresenceProbe;
      presence_remote_id = pending_presence_remote_id_;
      presence_password = pending_presence_password_;
      presence_remember_password = pending_presence_remember_password_;
      pending_presence_probe_ = false;
      pending_presence_result_ready_ = false;
      pending_presence_online_ = false;
      pending_presence_remote_id_.clear();
      pending_presence_password_.clear();
      pending_presence_remember_password_ = false;
    }
  }

  if (presence_probe_timed_out) {
    if (!presence_remote_id.empty()) {
      RecordConnectionFailure(presence_remote_id, presence_password,
                              presence_remember_password);
    } else {
      offline_warning_text_ =
          localization::device_offline[localization_language_index_];
      show_offline_warning_window_ = true;
    }
    LOG_WARN("Presence probe timed out");
  }
}

void GuiRuntime::HandleServerControllerDisconnected(
    const std::string& remote_id, const char* reason) {
  HostAnnotationClear();
  WithdrawMicrophonePlayback(remote_id);
  ResetPortForwardSession(remote_id);

  if (auto events = ControllerEvents(remote_id))
    transfers_.Cancel(events.get(), remote_id);
  {
    std::lock_guard lock(display_resolution_commands_mutex_);
    initial_display_resolutions_.erase(remote_id);
  }

  bool has_connected_controller = false;
  std::string remaining_controller_id;
  {
    std::unique_lock lock(connection_status_mutex_);
    connection_status_.erase(remote_id);
    incoming_sessions_.Remove(remote_id);
    gamepad_host_.Release(remote_id);
#ifdef _WIN32
    trackpad::Release(remote_id);
    devices_.SuperScreenOwnerDisconnected(remote_id);
#endif
    incoming_controllers_changed_ = true;
    preview_subscriptions_.Remove(remote_id);
    remote_input_.Disconnect(remote_id);
    {
      // The binary input decoder is per-session: a reconnecting controller
      // restarts its sequence and epoch cleanly instead of inheriting the
      // previous session's cumulative baseline.
      std::lock_guard dec_lock(input_decoder_mutex_);
      input_decoders_.erase(remote_id);
    }
    devices_.OnControllerConnectionsChanged();
    connection_host_names_.erase(remote_id);
    codec_status_controllers_.erase(remote_id);
    host_mute_reports_.erase(remote_id);
    cursor_image_controllers_.erase(remote_id);
    cursor_motion_controllers_.erase(remote_id);
    privacy_sessions_.Disconnected(remote_id);
    // A cursor-mode request belongs to this connection only. Dropping it
    // recomputes the shared capture policy on the next tick for the peers
    // that remain.
    cursor_modes_.RemoveController(remote_id);
    {
      std::lock_guard refresh_lock(cursor_position_refresh_mutex_);
      cursor_position_refresh_.erase(remote_id);
    }
    ReleaseHostMute(remote_id);
    for (const auto& [id, status] : connection_status_) {
      if (status != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
        continue;
      }
      has_connected_controller = true;
      if (remaining_controller_id.empty()) {
        remaining_controller_id = id;
      }
    }
#if _WIN32
    windows_rdp_handoff_connected_->store(has_connected_controller,
                                          std::memory_order_relaxed);
#endif
    if (!has_connected_controller) {
      ++display_resolution_epoch_;
      // Serialize recovery with privacy admission on a concurrent reconnect.
      privacy_.Disconnected();
    }
  }
  clipboard_.ForgetWeb(remote_id);
  clipboard_.ForgetImage(remote_id);
  if (has_connected_controller) {
    remote_client_id_ = remaining_controller_id;
    return;
  }

  LOG_INFO("Last remote controller disconnected; recovering privacy, reason={}",
           reason ? reason : "unknown");
  is_server_mode_ = false;
  devices_.StopSpeakerCapturer();
  start_mouse_controller_ = false;
  remote_client_id_.clear();
  audio_capture_ = false;
}

int GuiRuntime::RequestSingleDevicePresence(const std::string& remote_id,
                                            const char* password,
                                            bool remember_password) {
  if (!signal_connected_ || !peer_) {
    return -1;
  }

  {
    std::lock_guard<std::mutex> lock(pending_presence_probe_mutex_);
    if (pending_presence_probe_) {
      // There is no request id in presence replies. Do not replace an active
      // (or cancelled tombstone) slot while its response window is open.
      return -1;
    }
    pending_presence_probe_ = true;
    pending_presence_result_ready_ = false;
    pending_presence_online_ = false;
    pending_presence_probe_started_at_ = std::chrono::steady_clock::now();
    pending_presence_remote_id_ = remote_id;
    pending_presence_password_ = password ? password : "";
    pending_presence_remember_password_ = remember_password;
  }

  auto probe_extra_ids = gallery_presence_ids_;
  for (const auto& d : AccountSyncedDevices()) {
    if (!d.device_id.empty() && d.device_id != client_id_) {
      probe_extra_ids.push_back(d.device_id);
    }
  }
  const auto s = BuildDevicePresenceRequest(
                     client_id_, recent_connection_ids_, false, remote_id,
                     probe_extra_ids)
                     .dump();

  if (!device_presence_cache_.PrepareForSnapshot()) {
    std::lock_guard<std::mutex> lock(pending_presence_probe_mutex_);
    if (pending_presence_probe_ && pending_presence_remote_id_ == remote_id) {
      pending_presence_probe_ = false;
      pending_presence_result_ready_ = false;
      pending_presence_online_ = false;
      pending_presence_remote_id_.clear();
      pending_presence_password_.clear();
      pending_presence_remember_password_ = false;
    }
    LOG_INFO("Presence probe skipped while another snapshot is pending");
    return -1;
  }
  int ret = PeerSendSignalMessage(peer_, s.data(), s.size());
  if (ret != 0) {
    device_presence_cache_.CancelSnapshotRequest();
    std::lock_guard<std::mutex> lock(pending_presence_probe_mutex_);
    if (pending_presence_remote_id_ == remote_id) {
      pending_presence_probe_ = false;
      pending_presence_result_ready_ = false;
      pending_presence_online_ = false;
      pending_presence_remote_id_.clear();
      pending_presence_password_.clear();
      pending_presence_remember_password_ = false;
    }
  }

  return ret;
}

int GuiRuntime::ForceSignalReconnect() {
  if (!peer_) {
    LOG_WARN("Signal reconnect requested with no connection peer");
    return -1;
  }
  return PeerReconnectSignal(peer_);
}

void GuiRuntime::CloseRemoteSession(std::shared_ptr<RemoteSession> props) {
  if (!props) return;
  StopSessionMicrophone(*props, false);
  if (props->lan_session_ && !props->lan_session_->closing) {
    if (lan_) lan_->Close(props->lan_session_);
    return;
  }
  if (props->closing_.exchange(true)) return;
  // Session-end summary exactly once, whichever teardown path runs first —
  // user disconnect resets resources, process exit only closes sessions.
  {
    auto codecs = props->net_traffic_stats_.LoadVideoCodecs();
    std::string codec = !codecs.local_decoder.empty() ? codecs.local_decoder
                                                      : codecs.remote_encoder;
    int fps_tier = 0;
    {
      std::lock_guard lock(props->video_settings_mutex_);
      fps_tier = props->video_settings_.frame_rate;
    }
    LogVideoSessionSummary(*props->video_latency_,
                           VideoLatencyFrame::Clock::now(), codec, fps_tier);
  }
  MuteRemoteAudio(props);
  if (props->peer_events_) {
    props->peer_events_->StopAccepting();
    transfers_.Cancel(props->peer_events_.get());
  }
  props->connection_established_ = false;
  props->streaming_ = false;
  props->connection_status_.store(MiniRtcConnectionStatus::MiniRtcConnectionClosed);
  std::shared_ptr<std::vector<unsigned char>> frame_snapshot;
  VideoRenderer::Snapshot read_snapshot;
  int video_width = 0;
  int video_height = 0;
  const auto preview_mode = config_center_->GetRemotePreviewMode();
  std::shared_ptr<const std::string> wallpaper;
  if (preview_mode == RemotePreviewMode::Wallpaper) {
    std::lock_guard lock(props->video_frame_mutex_);
    wallpaper = props->wallpaper_preview_;
  } else if (preview_mode == RemotePreviewMode::Screenshot) {
    std::lock_guard<std::mutex> lock(props->video_frame_mutex_);
    if (props->front_frame_ && !props->front_frame_->empty()) {
      frame_snapshot = props->front_frame_;
      video_width = props->video_width_;
      video_height = props->video_height_;
    } else if (props->thumbnail_frame_ && !props->thumbnail_frame_->empty()) {
      frame_snapshot = props->thumbnail_frame_;
      video_width = props->thumbnail_width_;
      video_height = props->thumbnail_height_;
    }
    read_snapshot = std::move(props->thumbnail_snapshot_);
  }
  auto native_renderer = props->GetVideoRenderer();
  if (preview_mode == RemotePreviewMode::Screenshot && !frame_snapshot && !read_snapshot &&
      native_renderer) {
    read_snapshot = native_renderer->PinLatestNv12(props->remote_id_);
  }

  if (native_renderer) {
    native_renderer->DiscardStream(props->remote_id_);
    NotifyVideoFrameReady(*props);
  }

  MiniRtcPeerPtr* peer = nullptr;
  {
    // Audio/clipboard senders hold a shared map lock while using this pointer.
    std::unique_lock lock(remote_sessions_mutex_);
    peer = std::exchange(props->peer_, nullptr);
  }
  HostPlatform platform;
  std::string wake_mac_address;
  {
    std::lock_guard lock(props->remote_version_mutex_);
    platform = props->recent_platform_;
    wake_mac_address = props->recent_wake_mac_address_;
  }
  auto password = std::array<char, access_password::kMaxLength + 1>{};
  const bool remember_password = props->remember_password_;
  if (remember_password)
    std::memcpy(password.data(), props->remote_password_, password.size());
  OPENSSL_cleanse(props->remote_password_, sizeof(props->remote_password_));
  props->remember_password_ = false;
  const auto queued_at = std::chrono::steady_clock::now();
  session_cleanup_tasks_[props->remote_id_] = session_cleanup_queue_.PostTask(
      [props, peer, frame_snapshot, read_snapshot = std::move(read_snapshot), wallpaper,
       video_width, video_height, platform,
       wake_mac_address, remember_password, password, thumbnail = thumbnail_, queued_at]() mutable {
        if (props->peer_events_) props->peer_events_->Deactivate();
        // GPU readback may wait for a driver fence; CPU conversion is also
        // expensive at 4K. Neither belongs on the UI or ICE callback thread.
        if (read_snapshot && !frame_snapshot && thumbnail && props->was_connected_) {
          auto pixels = std::make_shared<std::vector<unsigned char>>();
          if (read_snapshot(pixels.get(), &video_width, &video_height)) {
            frame_snapshot = std::move(pixels);
          } else {
            video_width = video_height = 0;
          }
        }
        read_snapshot = {};
        if (peer && !props->lan_session_) {
          LOG_INFO("Background leave connection");
          MiniRtcLeaveConnection(peer, props->remote_id_.c_str());
          MiniRtcDestroyPeer(&peer);
        }
        if (thumbnail && props->was_connected_) {
          const char* nv12 = frame_snapshot && !frame_snapshot->empty()
              ? reinterpret_cast<const char*>(frame_snapshot->data()) : nullptr;
          const auto direct = props->lan_session_;
          const Thumbnail::LanTarget target =
              direct ? Thumbnail::LanTarget{direct->target.address,
                                            direct->target.device_id,
                                            direct->target.port,
                                            direct->channel->certificate_sha256}
                     : Thumbnail::LanTarget{};
          const auto record_id = direct
                                     ? Thumbnail::LanRecordId(target.device_id)
                                     : props->remote_id_;
          if (thumbnail->SaveToThumbnail(
                  nv12, video_width, video_height, record_id,
                  props->remote_host_name_, remember_password ? password.data() : "",
                  platform, direct ? &target : nullptr,
                  wake_mac_address, wallpaper.get()) != 0) {
            LOG_ERROR("Failed to save recent connection");
          }
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - queued_at).count();
        LOG_INFO("Session cleanup completed in {} ms", elapsed);
        OPENSSL_cleanse(password.data(), password.size());
      });
}

void GuiRuntime::CloseServerController(const std::string& remote_id) {
  if (remote_id.rfind("lan/", 0) == 0) {
    std::shared_ptr<lan::Session> session;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      if (auto it = lan_controllers_.find(remote_id);
          it != lan_controllers_.end())
        session = it->second.session;
    }
    if (session && lan_) lan_->Close(session);
    return;
  }
  if (!peer_ || remote_id.empty() || controller_cleanup_tasks_.count(remote_id))
    return;
  controller_cleanup_tasks_[remote_id] = session_cleanup_queue_.PostTask(
      [peer = peer_, transmission_id = std::string(client_id_), remote_id] {
        if (PeerDisconnectPeerConnection(peer, transmission_id.c_str(),
                                     remote_id.c_str()) != 0) {
          LOG_WARN("Could not queue controller disconnect notification");
        }
      });
}

uint64_t GuiRuntime::HostClipboardGrant(const std::string& id) {
  std::shared_lock lock(connection_status_mutex_);
  if (!incoming_sessions_.WantsVideo(id)) return 0;
  if (!per_session_clipboard_) return incoming_sessions_.WatchOnly(id) ? 0 : 1;
  return incoming_sessions_.ClipboardGrant(id);
}

bool GuiRuntime::DisconnectIncomingSession(const std::string& id, uint64_t ticket) {
  uint64_t instance;
  {
    std::shared_lock lock(connection_status_mutex_);
    const auto* entry = incoming_sessions_.Find(id, ticket);
    if (!entry) return false;
    instance = entry->transport;
  }
  // Notify the controller that the host explicitly initiated this disconnect
  // so the controller never misclassifies it as a network drop and reconnects.
  const std::string notice = nlohmann::json{{"type", "host_disconnect"}}.dump();
  SendControllerData(id, notice.data(), notice.size(),
                     control_data_label_.c_str());
  if (id.starts_with("lan/")) {
    // LAN IDs contain a random nonce for each accepted connection.
    std::shared_ptr<lan::Session> session;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      const auto it = lan_controllers_.find(id);
      if (it != lan_controllers_.end()) session = it->second.session;
    }
    if (!lan_ || !session || session->closing) return false;
    lan_->Close(session);
    return true;
  }
  if (!instance || !peer_) return false;
#ifdef _WIN32
  if (managed_host_frontend_) return SendLocalHostCommand(
      {{"op", "disconnect_bound"}, {"id", id}, {"epoch", instance}});
#endif
  // ICE teardown runs on the transport's own queue after checking its instance.
  return MiniRtcDisconnectPeerInstance(peer_, id.c_str(), instance) == 0;
}

void GuiRuntime::CloseConnectionPeer() {
  if (!peer_) return;
  peer_events_->StopAccepting();
  AccountSignalChanged(false, nullptr);
  {
    std::lock_guard lock(controller_trust_mutex_);
    std::erase_if(controller_trust_, [this](const auto& item) {
      return item.second.events == peer_events_.get();
    });
    passwordless_controllers_.clear();
  }
  transfers_.Cancel(peer_events_.get());
  std::vector<std::string> controllers;
  {
    std::shared_lock lock(connection_status_mutex_);
    for (const auto& [id, status] : connection_status_)
      if (id.rfind("lan/", 0) != 0) controllers.push_back(id);
  }
  for (const auto& id : controllers)
    HandleServerControllerDisconnected(id, "peer_closed");
#ifdef _WIN32
  {
    std::lock_guard lock(local_host_state_mutex_);
    mirrored_controllers_.clear();
    local_controller_info_.clear();
    local_host_status_.controllers_dirty = true;
  }
#endif
  signal_connected_ = false;
  device_presence_cache_.SetSignalConnected(false);
  signal_status_ = MiniRtcSignalStatus::MiniRtcSignalClosed;
  MiniRtcPeerPtr* peer;
  {
    std::unique_lock lock(remote_sessions_mutex_);
    peer = std::exchange(peer_, nullptr);
  }
  // The same serial queue also owns outstanding controller disconnects, so
  // these finish before the shared peer is destroyed.
  connection_peer_cleanup_ = session_cleanup_queue_.PostTask(
      [peer, handler = peer_events_, id = std::string(client_id_)]() mutable {
        handler->Deactivate();
        LOG_INFO("Background connection peer cleanup");
        if (!IsLocalPeer(peer)) MiniRtcLeaveConnection(peer, id.c_str());
        UnbindLocalPeer(peer);
        MiniRtcDestroyPeer(&peer);
      });
}

void GuiRuntime::CloseAllRemoteSessions() {
  CloseConnectionPeer();
  is_client_mode_ = false;
  pending_reconnects_.clear();
  p2p_retries_.clear();
  std::vector<std::shared_ptr<RemoteSession>> sessions;
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, props] : remote_sessions_) sessions.push_back(props);
  }
  for (const auto& props : sessions) CloseRemoteSession(props);
  {
    std::unique_lock lock(remote_sessions_mutex_);
    remote_sessions_.clear();
  }
}

void GuiRuntime::HandleSessionCleanup() {
  transfers_.Poll();
  auto completed = [](std::future<void>& task) {
    if (!task.valid() || task.wait_for(std::chrono::seconds(0)) !=
                             std::future_status::ready) return false;
    try {
      task.get();
    } catch (const std::exception& error) {
      LOG_ERROR("Connection cleanup failed: {}", error.what());
    }
    return true;
  };
  completed(connection_peer_cleanup_);
  for (auto it = controller_cleanup_tasks_.begin();
       it != controller_cleanup_tasks_.end();) {
    if (completed(it->second)) it = controller_cleanup_tasks_.erase(it);
    else ++it;
  }
  std::vector<std::pair<std::string, PendingReconnect>> reconnects;
  for (auto it = session_cleanup_tasks_.begin();
       it != session_cleanup_tasks_.end();) {
    if (it->second.wait_for(std::chrono::seconds(0)) !=
        std::future_status::ready) {
      ++it;
      continue;
    }
    try {
      it->second.get();
    } catch (const std::exception& error) {
      LOG_ERROR("Session cleanup failed");
      LOG_DEBUG("Session cleanup failed for [{}]: {}", it->first, error.what());
    }
    if (auto pending = pending_reconnects_.find(it->first);
        pending != pending_reconnects_.end()) {
      reconnects.emplace_back(pending->first, std::move(pending->second));
      pending_reconnects_.erase(pending);
    }
    it = session_cleanup_tasks_.erase(it);
    reload_recent_connections_ = true;
    recent_connection_image_save_time_ = 0;
  }
  for (auto& [id, request] : reconnects) {
    ConnectTo(id, request.password.c_str(), request.remember_password,
              request.bypass_presence_check, request.background, request.media);
    OPENSSL_cleanse(request.password.data(), request.password.size());
  }
}

void GuiRuntime::WaitForSessionCleanup() {
  pending_reconnects_.clear();
  auto drain = [](std::future<void>& task) {
    if (!task.valid()) return;
    try {
      task.get();
    } catch (const std::exception& error) {
      LOG_ERROR("Connection cleanup failed: {}", error.what());
    }
  };
  drain(connection_peer_cleanup_);
  for (auto& [id, task] : controller_cleanup_tasks_) drain(task);
  controller_cleanup_tasks_.clear();
  for (auto& [id, task] : session_cleanup_tasks_) {
    try {
      task.get();
    } catch (const std::exception& error) {
      LOG_ERROR("Session cleanup failed");
      LOG_DEBUG("Session cleanup failed for [{}]: {}", id, error.what());
    }
  }
  session_cleanup_tasks_.clear();
}

void GuiRuntime::ResetRemoteSessionResources(
    std::shared_ptr<RemoteSession> props) {
  // Tunnel state must not persist past the session: listeners, streams and
  // buffered bytes all die with the connection that authorized them.
  ResetPortForwardSession(props->remote_id_);
  // Once per session end, before any reset clears the transport codec report.
  {
    auto codecs = props->net_traffic_stats_.LoadVideoCodecs();
    std::string codec = !codecs.local_decoder.empty() ? codecs.local_decoder
                                                      : codecs.remote_encoder;
    int fps_tier = 0;
    {
      std::lock_guard lock(props->video_settings_mutex_);
      fps_tier = props->video_settings_.frame_rate;
    }
    LogVideoSessionSummary(*props->video_latency_,
                           VideoLatencyFrame::Clock::now(), codec, fps_tier);
  }
  {
    std::lock_guard lock(props->remote_version_mutex_);
    props->remote_version_.clear();
    props->remote_capture_method_.clear();
    props->trust_reject_reason_.clear();
  }
  props->net_traffic_stats_.Reset();
  props->received_video_stats_.Reset();
  {
    std::lock_guard lock(props->gallery_frame_mutex_);
    props->gallery_video_latency_->Reset();
    props->gallery_frame_timing_ = {};
  }
  {
    std::lock_guard<std::mutex> lock(props->video_frame_mutex_);
    LogVideoFrameDiagnostics(props->remote_id_, props->video_latency_->Reset());
    props->video_frame_timing_ = {};
    props->front_frame_.reset();
    props->back_frame_.reset();
    props->thumbnail_frame_.reset();
    props->thumbnail_snapshot_ = {};
    props->wallpaper_preview_.reset();
    props->wallpaper_assembler_.Reset();
    props->thumbnail_width_ = 0;
    props->thumbnail_height_ = 0;
    props->background_snapshot_time_ = {};
    props->video_width_ = 0;
    props->video_height_ = 0;
    props->video_size_ = 0;
    props->render_rect_dirty_ = true;
    props->stream_cleanup_pending_ = false;
  }
  {
    std::lock_guard<std::mutex> lock(props->remote_cursor_state_mutex_);
    props->remote_cursor_state_ = {};
    props->remote_cursor_state_received_ = false;
    props->cursor_presentation_ = {};
  }
  props->supports_cursor_modes_ = false;
  props->cursor_mode_ack_ = kCursorModeAckNone;
}

std::shared_ptr<GuiRuntime::RemoteSession> GuiRuntime::FindRemoteSession(
    const std::string& remote_id) {
  if (remote_id.empty()) {
    return nullptr;
  }

  std::shared_lock lock(remote_sessions_mutex_);
  auto it = remote_sessions_.find(remote_id);
  if (it == remote_sessions_.end()) {
    if (remote_id.rfind("lan-", 0) == 0) {
      std::string paired_lan_id;
      if (PairedContactRecordLanId(remote_id, &paired_lan_id) &&
          !paired_lan_id.empty())
        for (const auto& [_, props] : remote_sessions_)
          if (props->lan_session_ && !props->closing_ &&
              props->lan_session_->target.device_id == paired_lan_id)
            return props;
      for (const auto& [_, props] : remote_sessions_)
        if (props->lan_session_ && !props->closing_ &&
            Thumbnail::LanRecordId(props->lan_session_->target.device_id) ==
                remote_id)
          return props;
      return nullptr;
    }
    return nullptr;
  }
  return it->second;
}

int GuiRuntime::ConnectTo(const std::string& remote_id, const char* password,
                          bool remember_password, bool bypass_presence_check,
                          bool background, const MediaReconnect& media) {
  if (password && std::strlen(password) > access_password::kMaxLength) return -1;
  // Do not recreate a failed peer or send another probe during a server cooldown.
  if (const auto current = FindRemoteSession(remote_id);
      current && current->connection_auth_.Get().retry_after > 0) {
    if (!background) connection_dialog_target_ = remote_id;
    if (!background) show_connection_status_window_ = true;
    current->rejoin_ = false;
    return 0;
  }
  // A new connection attempt starts here: discard the previous attempt's
  // credential/trust rejection so the UI does not stay stuck in a failed
  // password-prompt state across reconnects.
  if (const auto existing = FindRemoteSession(remote_id))
    ClearSessionCredentialRejection(*existing);
  if (session_cleanup_tasks_.count(remote_id)) {
    pending_reconnects_[remote_id] = {password ? password : "", remember_password,
                                      background, bypass_presence_check, media};
    LOG_INFO("Reconnect queued until previous peer is destroyed");
    return 0;
  }
  // Wall requests, including deferred reconnects, must not replace the single
  // interactive presence probe. Join reports availability for each session.
  if (!background && !bypass_presence_check &&
      !device_presence_cache_.IsOnline(remote_id)) {
    int ret = RequestSingleDevicePresence(remote_id, password,
                                          remember_password);
    if (ret != 0) {
      RecordConnectionFailure(remote_id, password ? password : "",
                              remember_password);
      LOG_WARN("Presence probe failed, ret={}", ret);
    } else {
      LOG_INFO("Presence probe requested before connect");
    }
    return -1;
  }

  LOG_INFO("Connecting to remote device");
  LOG_DEBUG("Connect to [{}]", remote_id);
  if (!background) connection_dialog_target_ = remote_id;

  auto stale = FindRemoteSession(remote_id);
  bool exists = stale != nullptr;
  if (stale) {
    // A failed CreatePeer or a completed close can leave a session record
    // without a reusable peer. Recreate it instead of leaving the UI in
    // Connecting forever while JoinConnection has nothing to call.
    if (stale->peer_ == nullptr) {
      std::unique_lock lock(remote_sessions_mutex_);
      auto it = remote_sessions_.find(remote_id);
      if (it != remote_sessions_.end() && it->second == stale) {
        remote_sessions_.erase(it);
        exists = false;
        LOG_INFO("Recreating stale remote session before connect");
      }
    }
    if (exists && !stale->closing_.load() &&
        !stale->connection_established_) {
      const auto status = stale->connection_status_.load();
      if (status == MiniRtcConnectionStatus::MiniRtcConnectionDisconnected ||
          status == MiniRtcConnectionStatus::MiniRtcConnectionFailed ||
          status == MiniRtcConnectionStatus::MiniRtcConnectionClosed) {
        // The recreated session starts with an empty password; callers that
        // pass none expect the one stored by the previous attempt to be reused.
        const bool keep_stored_password = !password || !*password;
        pending_reconnects_[remote_id] = {
            keep_stored_password ? std::string(stale->remote_password_)
                                 : std::string(password),
            remember_password, background, bypass_presence_check, media};
        CloseRemoteSession(stale);
        LOG_INFO("Reconnecting after terminal peer status {}",
                 static_cast<int>(status));
        return 0;
      }
    }
  }

  if (!exists) {
    MiniRtcPeerPtr* peer_to_init = nullptr;
    std::string local_id;

    {
      std::unique_lock unique_lock(remote_sessions_mutex_);
      if (remote_sessions_.find(remote_id) == remote_sessions_.end()) {
        remote_sessions_[remote_id] = std::make_shared<RemoteSession>();
        auto props = remote_sessions_[remote_id];
        props->local_id_ = "C-" + std::string(client_id_);
        props->remote_id_ = remote_id;
        props->InitSessionObservability(remote_id);
        props->device_preference_key_ = nlohmann::json::array({"signal",
            config_center_->GetSignalServerHost(), config_center_->GetSignalServerPort(),
            remote_id}).dump();
        props->wall_managed_ = background;
        props->stream_window_open_ = !background;
        props->control_mouse_ = !background;
        props->enable_mouse_control_ = !background;
        props->audio_capture_button_pressed_ = !background;
        SeedSessionDevicePreferences(*props, background);
        memcpy(&props->params_, &params_, sizeof(MiniRtcParams));
        std::string resolved_mode = config_center_
            ? config_center_->GetDeviceConnectionMode(props->device_preference_key_)
            : std::string("auto");
        if (const auto override_it = pending_connection_mode_overrides_.find(remote_id);
            override_it != pending_connection_mode_overrides_.end()) {
          resolved_mode = override_it->second;
          pending_connection_mode_overrides_.erase(override_it);
        }
        if (media.turn_once.has_value()) {
          props->params_.turn_mode = *media.turn_once;
          props->turn_once_ = true;
          props->params_.enable_srtp = true;
          props->requested_connection_mode_ = "relay";
        } else {
          props->turn_once_ = false;
          props->requested_connection_mode_ = resolved_mode;
          if (resolved_mode == "p2p" || resolved_mode == "direct") {
            props->params_.turn_mode = MiniRtcTurnMode::MiniRtcTurnDisabled;
          } else if (resolved_mode == "relay") {
            props->params_.turn_mode = MiniRtcTurnMode::MiniRtcTurnForceUdp;
          } else {
            props->params_.turn_mode =
                static_cast<MiniRtcTurnMode>(config_center_->GetTurnMode());
          }
        }
        props->media_paused_for_file_only_ = media.media_paused;
        props->hdr_enabled_ = media.hdr;
        if (media.watch_only || media.view_only_locked) {
          props->watch_only_ = true;
          props->view_only_locked_ = media.view_only_locked;
          props->control_mouse_ = false;
          props->enable_mouse_control_ = false;
          props->clipboard_requested_ = false;
        }
        props->params_.desktop_encoding_mode = config_center_->GetDesktopEncodingMode();
        props->params_.direct_start_bitrate_bps = config_center_->GetDirectStartBitrateBps();
        props->params_.relay_start_bitrate_bps = config_center_->GetRelayStartBitrateBps();
        props->params_.disable_receiver_padding_probing = config_center_->IsReceiverPaddingProbingDisabled();
        ApplyTrueColorToSession(*props, media.true_color.value_or(true));
        props->ice_ip_family_ = media.ip_family;
        props->params_.user_id = props->local_id_.c_str();
        props->peer_events_ = std::make_shared<PeerEventHandler>(*this);
        props->params_.user_data = props->peer_events_.get();
        props->peer_ = MiniRtcCreatePeerWithVideoCodec(
            &props->params_, dll_log_path_.c_str(),
            props->params_.video_chroma_format == MiniRtcVideoChromaFormat::Yuv444
                ? MiniRtcVideoCodec::H265 : config_center_->GetVideoEncodeFormat());

        props->connection_status_.store(MiniRtcConnectionStatus::MiniRtcConnectionConnecting);
        if (!background) show_connection_status_window_ = true;

        if (!props->peer_) {
          props->connection_status_ = MiniRtcConnectionFailed;
          LOG_INFO("Create peer instance failed");
          return -1;
        }
        MiniRtcSetIceIpFamily(props->peer_, props->ice_ip_family_);
        network::ApplySignalingProxy(props->peer_, config_center_->GetNetworkProxy(),
                                     props->params_.signal_server_ip, props->params_.signal_server_port);

        const auto& displays = devices_.display_info_list();
        for (size_t index = 0; index < displays.size(); ++index) {
          const std::string stream_id = MakeDisplayStreamId(index);
          MiniRtcAddVideoStream(props->peer_, stream_id.c_str());
        }
        MiniRtcAddAudioStream(props->peer_, props->audio_label_.c_str());
        MiniRtcAddAudioStream(props->peer_, kMicrophoneStream);
        MiniRtcAddDataStream(props->peer_, props->data_label_.c_str(), false);
        MiniRtcAddDataStream(props->peer_, props->mouse_label_.c_str(), true);
        MiniRtcAddDataStream(props->peer_, props->keyboard_label_.c_str(), true);
        MiniRtcAddDataStream(props->peer_, props->control_data_label_.c_str(), true);
        MiniRtcAddDataStream(props->peer_, props->file_label_.c_str(), true);
        MiniRtcAddDataStream(props->peer_, props->file_feedback_label_.c_str(), true);
        MiniRtcAddDataStream(props->peer_, props->clipboard_label_.c_str(), true);
        MiniRtcAddDataStream(props->peer_, kClipboardFilesStream, true);
        MiniRtcAddDataStream(props->peer_, kPortForwardStream, true);
        MiniRtcAddDataStream(props->peer_, kSettingsSyncStream, true);

        props->connection_status_.store(MiniRtcConnectionStatus::MiniRtcConnectionConnecting);

        peer_to_init = props->peer_;
        local_id = props->local_id_;
      }
    }

    if (peer_to_init) {
      LOG_INFO("Create peer instance successful");
      LOG_DEBUG("Local peer id: [{}]", local_id);
      MiniRtcInit(peer_to_init);
      LOG_INFO("Peer initialization finished");
    }
  }

  int ret = -1;
  auto props = FindRemoteSession(remote_id);
  if (!props || props->closing_) return -1;
  if (props->credential_record_id_.empty())
    props->credential_record_id_ = remote_id;
  if (background) {
    // This also covers reusing a foreground connection that is awaiting auth.
    props->wall_managed_ = true;
    MuteRemoteAudio(props);
  } else {
    props->stream_window_open_ = true;
  }
  if (!props->connection_established_) {
    if (!background) show_connection_status_window_ = true;

    ClearSessionCredentialRejection(*props);
    props->remember_password_ = remember_password;
    if (password && *password &&
        strcmp(password, props->remote_password_) != 0) {
      strncpy(props->remote_password_, password,
              sizeof(props->remote_password_) - 1);
      props->remote_password_[sizeof(props->remote_password_) - 1] = '\0';
    }

    // Ask locally before Join unless a trusted-device identity can perform
    // passwordless verification with a capable signaling server & host.
    props->join_submitted_ = false;
    if (!props->connection_auth_.Begin(props->remote_password_, trusted_devices_ != nullptr)) {
      props->rejoin_ = false;
      return 0;
    }
    props->connection_status_.store(MiniRtcConnectionStatus::MiniRtcConnectionConnecting);
    std::string remote_id_with_pwd = remote_id + "@" + props->remote_password_;
    if (props->peer_) {
      ret = MiniRtcJoinConnection(props->peer_, remote_id_with_pwd.c_str());
      if (0 == ret) {
        props->join_submitted_ = true;
        props->rejoin_ = false;
      } else {
        props->rejoin_ = true;
        need_to_rejoin_ = true;
      }
    }
  }

  return 0;
}
}  // namespace crossdesk

#include <display_stream_id.h>
#include <video_frame_rate.h>

#include "network/lan/lan_media_plan.h"
#include "platform.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"
#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/headless/headless_console.h"
#endif

namespace crossdesk {
void GuiRuntime::RegisterStreams(MiniRtcPeerPtr* peer, size_t displays,
                                 bool microphone_source) {
  for (size_t i = 0; i < displays; ++i) {
    const auto id = MakeDisplayStreamId(i);
    MiniRtcAddVideoStream(peer, id.c_str());
  }
  MiniRtcAddAudioStream(peer, audio_label_.c_str());
  if (microphone_source) MiniRtcAddAudioStream(peer, kMicrophoneStream);
  MiniRtcAddDataStream(peer, data_label_.c_str(), false);
  for (const auto& label :
       {mouse_label_, keyboard_label_, control_data_label_, file_label_,
        file_feedback_label_, clipboard_label_})
    MiniRtcAddDataStream(peer, label.c_str(), true);
  MiniRtcAddDataStream(peer, kClipboardFilesStream, true);
  MiniRtcAddDataStream(peer, kPortForwardStream, true);
  MiniRtcAddDataStream(peer, kSettingsSyncStream, true);
}
void GuiRuntime::InitializeLan() {
  if (unattended_host_ || stopping_ || lan_ ||
      !config_center_->IsIpDirectEnabled()) return;
#if defined(__linux__) && !defined(__OHOS__)
  if (HeadlessConsole::Instance().active()) return;
#endif
  lan_error_.clear();
  lan::SessionManager::Hooks hooks;
  hooks.error = [this](const std::string& error) {
    if (!lan_stopping_ && !stopping_) lan_error_ = error;
  };
  hooks.prove_trust = [this](const std::string& nonce) -> nlohmann::json {
    if (!trusted_devices_) throw std::runtime_error("identity_unavailable");
    const std::string dev_id =
        client_id_[0] ? ("C-" + std::string(client_id_)) : lan_->identity().id();
    return trusted_devices_->Prove(nonce, dev_id, GetHostName());
  };
  hooks.verify_trust = [this](const nlohmann::json& proof,
                              const std::string& nonce) -> bool {
    if (!trusted_devices_ || !IncomingAssistanceAllowed()) return false;
    TrustedDevices::ProofFailure failure;
    const auto verified = TrustedDevices::Verify(proof, nonce, &failure);
    if (!verified) return false;
    return trusted_devices_->Contains(verified->public_key, AllowAccountTrust());
  };
  hooks.prepare = [this](const std::shared_ptr<lan::Session>& session) {
    // Only the host side captures. An outgoing controller must negotiate and
    // receive media without local screen-capture permission; requiring
    // capture here aborted every controller start before SDP exchange.
    if (stopping_ || lan_stopping_ ||
        (session->incoming && devices_.EnsureCaptureReady() != 0))
      throw std::runtime_error("Capture initialization failed");
    const size_t displays = lan::VideoStreamCountForSession(
        session->incoming, devices_.HostVideoStreamCount());
    auto events = std::make_shared<PeerEventHandler>(*this);
    events->BindDirect(session);
    // Direct initialization must not depend on cloud login/configuration having
    // successfully populated the managed peer's MiniRtcParams snapshot.
    MiniRtcParams params{};
    params.hardware_acceleration = true;
    params.native_video_output = true;
    auto codec = config_center_->GetVideoEncodeFormat();
    params.enable_srtp = true;
    params.turn_mode = MiniRtcTurnMode::MiniRtcTurnDisabled;
    params.direct_start_bitrate_bps = config_center_->GetDirectStartBitrateBps();
    params.relay_start_bitrate_bps = config_center_->GetRelayStartBitrateBps();
    params.disable_receiver_padding_probing =
        config_center_->IsReceiverPaddingProbingDisabled();
    params.desktop_encoding_mode = config_center_->GetDesktopEncodingMode();
    params.video_content_type = MiniRtcVideoContentType::ScreenContent;
    params.video_chroma_format = HostTrueColorReady() ? MiniRtcVideoChromaFormat::Yuv444
                                                     : MiniRtcVideoChromaFormat::Yuv420;
    params.video_quality = MiniRtcVideoQuality::MiniRtcVideoQualityHigh;
    params.video_frame_rate = 60;
    // Same frame-rate-derived degradation decision as the managed bootstrap;
    // kept in one pure function so renegotiation applies the identical rule.
    params.video_degradation_preference =
        static_cast<MiniRtcVideoDegradationPreference>(
            crossdesk::DegradationPreferenceForFrameRate(params.video_frame_rate));
    if (!session->incoming)
      params.on_receive_video_frame = PeerEventHandler::OnReceiveVideoBuffer;
    params.on_receive_audio_buffer = PeerEventHandler::OnReceiveAudioBuffer;
    params.on_receive_data_buffer = PeerEventHandler::OnReceiveDataBuffer;
    params.on_connection_status = PeerEventHandler::OnConnectionStatus;
    params.on_net_status_report = PeerEventHandler::OnNetStatusReport;
    params.user_id = session->local_id.c_str();
    params.user_data = events.get();
    if (!session->incoming) {
      auto props = FindRemoteSession(session->key);
      if (!props) throw std::runtime_error("LAN session cancelled");
      params.video_chroma_format = props->true_color_444_ && LocalTrueColorPlaybackAvailable()
          ? MiniRtcVideoChromaFormat::Yuv444 : MiniRtcVideoChromaFormat::Yuv420;
      if (params.video_chroma_format == MiniRtcVideoChromaFormat::Yuv444)
        codec = MiniRtcVideoCodec::H265;
      props->device_preference_key_ =
          nlohmann::json::array({"lan", session->target.device_id}).dump();
      SeedSessionDevicePreferences(*props, props->wall_managed_.load());
      props->peer_events_ = events;
      props->local_id_ = session->local_id;
    }
    return [this, session, events, params, codec, displays, log_directory = dll_log_path_] {
      lan::SessionManager::Prepared result;
      result.callback_owner = events;
      result.drain_callbacks = [events] { events->Deactivate(); };
      result.peer = MiniRtcCreatePeerWithVideoCodec(&params, log_directory.c_str(), codec);
      events->SetDirectPeer(result.peer);
      if (result.peer) RegisterStreams(result.peer, displays, !session->incoming);
      return result;
    };
  };
  hooks.attached = [this](const std::shared_ptr<lan::Session>& session) {
    auto events =
        std::static_pointer_cast<PeerEventHandler>(session->callback_owner);
    std::unique_lock lock(remote_sessions_mutex_);
    if (session->incoming)
      lan_controllers_[session->key] = {session, events};
    else if (auto it = remote_sessions_.find(session->key);
             it != remote_sessions_.end())
      it->second->peer_ = session->peer;
  };
  hooks.connected = [this](const std::shared_ptr<lan::Session>& session) {
    // Serialize handshakes, not entire sessions. The manager and the remote
    // session own this connection after authorization. A late close from
    // another peer must never clear a newer pending connection.
    if (lan_connecting_ == session) lan_connecting_.reset();
    auto events =
        std::static_pointer_cast<PeerEventHandler>(session->callback_owner);
    events->ApplyConnectionStatus(MiniRtcConnectionStatus::MiniRtcConnectionConnected, session->key);
    events->FlushEarlyData();
  };
  hooks.closed = [this](const std::shared_ptr<lan::Session>& session) {
    if (lan_connecting_ == session) lan_connecting_.reset();
    if (!session->incoming && session->error == "InvalidCredentials") {
      if (auto props = FindRemoteSession(session->key))
        props->credential_rejected_.store(true, std::memory_order_release);
    }
    auto events =
        std::static_pointer_cast<PeerEventHandler>(session->callback_owner);
    bool attached = !session->incoming;
    if (session->incoming) {
      std::shared_lock lock(remote_sessions_mutex_);
      attached = lan_controllers_.count(session->key) != 0;
    }
    if (events) {
      if (attached)
        events->ApplyConnectionStatus(MiniRtcConnectionStatus::MiniRtcConnectionClosed, session->key);
      events->StopAccepting();
      transfers_.Cancel(events.get());
    }
    if (session->incoming) {
      std::unique_lock lock(remote_sessions_mutex_);
      lan_controllers_.erase(session->key);
    } else if (auto props = FindRemoteSession(session->key))
      CloseRemoteSession(props);
  };
  try {
    lan_ = std::make_unique<lan::SessionManager>(
        path_manager_->GetConfigPath() / "lan", std::move(hooks));
    lan_->SetIncomingEnabled(IncomingAssistanceAllowed());
    lan_->SetDiscoveryHostname(GetHostName());
    UpdateLanPresenceTargets();
  } catch (const std::exception& error) {
    lan_error_ = error.what();
    LOG_ERROR("LAN initialization failed: {}", error.what());
  }
}
void GuiRuntime::ApplyLanSettings() {
  if (config_center_->IsIpDirectEnabled()) {
    InitializeLan();
  } else {
    lan_connecting_.reset();
    lan_error_.clear();
    if (lan_ && !lan_stopping_) {
      lan_stopping_ = true;
      lan_->Stop();
    }
  }
}
bool GuiRuntime::LanAvailable() const {
  return lan_ && !lan_stopping_ && !stopping_;
}
void GuiRuntime::UpdateLanPresenceTargets() {
  if (!LanAvailable()) return;
  std::vector<lan::SessionManager::PresenceTarget> targets;
  for (const auto& [_, recent] : recent_connections_)
    if (!recent.lan.certificate_sha256.empty())
      targets.push_back({recent.remote_id, recent.lan.address,
                         recent.lan.port, recent.lan.certificate_sha256});
  lan_->SetPresenceTargets(std::move(targets));
}
void GuiRuntime::TickLan(bool refresh_presence) {
  TickPairedContacts();
  if (lan_) {
    lan_->Tick();
    if (refresh_presence) lan_->RefreshPresence();
  }
  if (lan_ && lan_stopping_ && lan_->Quiescent()) {
    // Drain async authentication, media preparation and callbacks before
    // releasing the manager. A quick off/on waits here before rebinding.
    lan_.reset();
    lan_stopping_ = false;
    InitializeLan();
  }
}
void GuiRuntime::ConnectLan(const std::string& address, unsigned port,
                            std::string password, bool remember_password,
                            std::string_view saved_device_id,
                            std::optional<bool> true_color,
                            const std::string& expected_certificate, bool data_only,
                            int ip_family) {
  if (!LanAvailable() || (lan_connecting_ && !lan_connecting_->closing))
    return;
  try {
    if (!lan::MatchesIpFamily(address, port, ip_family)) {
      lan_error_ = "ip_family_mismatch";
      lan_view_only_pending_ = false;
      return;
    }
    bool used_saved_password = false;
    if (password.empty() && !saved_device_id.empty()) {
      const auto lan_key = Thumbnail::LanRecordId(std::string(saved_device_id));
      for (const auto& [key, recent] : recent_connections_) {
        if (key == lan_key && recent.remember_password && !recent.password.empty()) {
          password = recent.password;
          used_saved_password = true;
          break;
        }
      }
    }
    auto props = std::make_shared<RemoteSession>();
    props->remember_password_ = remember_password || used_saved_password;
    props->media_paused_for_file_only_ = data_only;
    props->true_color_444_ = true_color.value_or(true);
    props->ice_ip_family_ = ip_family;
    if (lan::ValidPassword(password))
      std::memcpy(props->remote_password_, password.data(), password.size());
    // Consume the one-shot view-only launch flag regardless of how this
    // connection was initiated. It applies before any input capture can
    // start: capture is only armed on stream-open events, which are always
    // delivered after ConnectLan returns on this same thread.
    if (lan_view_only_pending_) {
      props->watch_only_ = true;
      props->view_only_locked_ = false;
      props->control_mouse_ = false;
      props->enable_mouse_control_ = false;
    }
    lan_view_only_pending_ = false;
    const auto route_hint = ip_family != 6 && config_center_->PreferFastLanRoute() ? saved_device_id : std::string_view{};
    auto session = lan_->Connect(address, port, std::move(password), route_hint, expected_certificate);
    lan_connecting_ = session;
    props->lan_session_ = session;
    props->requested_connection_mode_ = "direct";
    props->remote_id_ = session->key;
    props->lan_endpoint_address_ = address;
    props->lan_endpoint_port_ = port;
    props->lan_device_id_ = std::string(saved_device_id);
    if (!saved_device_id.empty())
      props->credential_record_id_ =
          Thumbnail::LanRecordId(std::string(saved_device_id));
    if (!saved_device_id.empty()) {
      props->device_preference_key_ =
          nlohmann::json::array({"lan", saved_device_id}).dump();
    }
    props->InitSessionObservability(session->key);
    props->connection_status_ = MiniRtcConnectionStatus::MiniRtcConnectionConnecting;
    props->connection_auth_.Complete();
    if (!props->device_preference_key_.empty()) {
      SeedSessionDevicePreferences(*props, props->wall_managed_.load());
    } else {
      std::lock_guard settings_lock(props->video_settings_mutex_);
      const int preferred = config_center_->GetVideoFrameRatePreference();
      const uint8_t adaptive_wire =
          static_cast<uint8_t>(VideoAdaptiveResolutionMode::kDisabled);
      const int preference = EffectiveDegradationPreference(preferred, adaptive_wire);
      props->video_settings_.frame_rate = preferred;
      props->video_settings_.preference = preference;
      props->video_settings_.adaptive_resolution = adaptive_wire;
      props->applied_video_settings_.frame_rate = preferred;
      props->applied_video_settings_.preference = preference;
      props->applied_video_settings_.adaptive_resolution = adaptive_wire;
      props->requested_video_frame_rate_ = preferred;
    }
    {
      std::unique_lock lock(remote_sessions_mutex_);
      remote_sessions_[session->key] = props;
    }
    connection_dialog_target_ = session->key;
    show_connection_status_window_ = false;
    lan_error_.clear();
  } catch (const std::exception& error) {
    lan_error_ = error.what();
  }
}
std::shared_ptr<PeerEventHandler> GuiRuntime::ControllerEvents(
    const std::string& id) {
  std::shared_lock lock(remote_sessions_mutex_);
  auto it = lan_controllers_.find(id);
  return it == lan_controllers_.end()
             ? (id.rfind("lan/", 0) == 0 ? nullptr : peer_events_)
             : it->second.events;
}
int GuiRuntime::WithController(
    const std::string& id,
    const std::function<int(MiniRtcPeerPtr*, const std::string&)>& operation,
    bool require_trusted) {
  if (require_trusted && !TrustedControllerAllowed(id)) return -1;
  std::shared_lock lock(remote_sessions_mutex_);
  auto it = lan_controllers_.find(id);
  auto events = it == lan_controllers_.end() ? peer_events_ : it->second.events;
  if (it == lan_controllers_.end() && id.rfind("lan/", 0) == 0) return -1;
  MiniRtcPeerPtr* peer =
      it == lan_controllers_.end() ? peer_ : it->second.session->peer;
  if (!peer || !events || !events->DataAllowed()) return -1;
  auto callback = events->EnterCallback();
  if (!callback) return -1;
  const auto wire_id = events->WireId(id);
  lock.unlock();
  return operation(peer, wire_id);
}
int GuiRuntime::SendControllerData(const std::string& id, const char* data,
                                   size_t size, const char* label) {
  return WithController(id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
    return PeerSendReliableDataFrameToPeer(peer, data, size, label, wire.data(),
                                       wire.size());
  });
}
int GuiRuntime::SendControllerDataUnreliable(const std::string& id,
                                             const char* data, size_t size,
                                             const char* label) {
  return WithController(id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
    return MiniRtcSendDataFrameToPeer(peer, data, size, label, wire.data(),
                                      wire.size());
  });
}
bool GuiRuntime::ControllerWantsVideo(const std::string& id) {
  std::shared_lock lock(connection_status_mutex_);
  return incoming_sessions_.WantsVideo(id);
}
int GuiRuntime::ControllerDisplay(const std::string& id) {
#if defined(_WIN32) || defined(__APPLE__)
  std::shared_lock lock(connection_status_mutex_);
  return incoming_sessions_.Display(id);
#else
  (void)id;
  return selected_display_.load();
#endif
}

std::vector<std::string> GuiRuntime::ConnectedControllers(Demand demand, int display) {
  if (!IncomingAssistanceAllowed()) return {};
  std::vector<std::string> ids;
  {
    std::shared_lock lock(connection_status_mutex_);
    ids.reserve(connection_status_.size());
    for (const auto& [id, status] : connection_status_) {
      if (status != MiniRtcConnectionStatus::MiniRtcConnectionConnected) continue;
      // Keep the backend alive while a session display is being re-enumerated.
      if (demand == Demand::video &&
          !(display < 0 ? incoming_sessions_.WantsVideo(id)
                        : incoming_sessions_.AcceptsDisplay(id, display))) continue;
      if (demand == Demand::audio && !incoming_sessions_.WantsAudio(id)) continue;
      ids.push_back(id);
    }
  }
  std::erase_if(ids, [this](const auto& id) { return !TrustedControllerAllowed(id); });
  return ids;
}
void GuiRuntime::BeginShutdown() {
  if (stopping_) return;
  stopping_ = true;
  gamepad_host_.Stop();
  microphone_playback_allowed_ = false;
  WithdrawMicrophonePlayback();
  shutdown_report_at_ =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  if (lan_) lan_->Stop();
  CloseAllRemoteSessions();
  HandleSessionVirtualDisplay(true);
  // Stop capture devices up front. The capture-needs evaluation that would
  // normally stop them lives in Tick() below the early exit_ return, so it
  // never runs during shutdown — without this the capture recovery loop
  // keeps churning (and keeps starting new ScreenCaptureKit XPC operations)
  // for the whole teardown, and the final stop blocks on whatever is in
  // flight: measured 4.6-5.5s from SIGTERM to exit. Stopping here lets the
  // stream drain overlap the session close instead of serializing behind it.
  devices_.StopScreenCapturer();
  devices_.StopSpeakerCapturer();
  devices_.StopMouseController(true);
  RestoreHostDisplayResolutions(true);
}
bool GuiRuntime::ShutdownDrained() {
  TickLan();
  HandleSessionCleanup();
  const bool drained =
      (!lan_ || lan_->Quiescent()) && !connection_peer_cleanup_.valid() &&
      session_cleanup_tasks_.empty() && controller_cleanup_tasks_.empty();
  if (drained) {
    HandleSessionVirtualDisplay(true);
    RestoreHostDisplayResolutions(true);
  }
  if (!drained && std::chrono::steady_clock::now() >= shutdown_report_at_) {
    LOG_WARN(
        "Shutdown waiting: LAN [{}], cloud peer={}, viewers={}, controllers={}",
        lan_ ? lan_->PendingWork() : "none", connection_peer_cleanup_.valid(),
        session_cleanup_tasks_.size(), controller_cleanup_tasks_.size());
    shutdown_report_at_ =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
  }
  return drained;
}
}  // namespace crossdesk

#include "runtime/peer_event_handler.h"

#include <remote_action.h>
#include <file_transfer_network.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "device_controller.h"
#include "host_audio_mute.h"
#include "file_transfer.h"
#include "localization.h"
#include "platform.h"
#include "platform/video_renderer.h"
#include "rd_log.h"
#include "network/lan/wake_on_lan.h"
#include "rendering/video_frame_diagnostics.h"
#include "runtime/gui_runtime.h"
#include "runtime/desktop_wallpaper_file.h"
#ifdef __APPLE__
#include "platform/macos/virtual_display/mac_virtual_display_policy.h"
#endif
#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/headless/headless_console.h"
#endif

#if _WIN32
#include "platform/windows/input/windows_touchpad.h"
#include "interactive_desktop.h"
#include "interactive_state.h"
#include "service_host.h"
#endif

namespace crossdesk {
namespace {

#if defined(_WIN32)
constexpr HostPlatform kClientPlatform = HostPlatform::Windows;
#elif defined(__APPLE__)
constexpr HostPlatform kClientPlatform = HostPlatform::MacOS;
#elif defined(__OHOS__)
constexpr HostPlatform kClientPlatform = HostPlatform::HarmonyOS;
#elif (defined(__linux__) && !defined(__OHOS__))
constexpr HostPlatform kClientPlatform = HostPlatform::Linux;
#else
constexpr HostPlatform kClientPlatform = HostPlatform::Unknown;
#endif

}  // namespace

std::string PeerEventHandler::ConnectionKey(const char* id, size_t size) const {
  if (auto session = direct_.lock()) return session->key;
  return direct_bound_ ? std::string{} : std::string(id, size);
}

std::string PeerEventHandler::WireId(const std::string& key) const {
  if (auto session = direct_.lock()) return session->remote_id;
  return key;
}

bool PeerEventHandler::DataAllowed() const {
  if (!direct_bound_) return true;
  auto session = direct_.lock();
  return session && session->authorized && !session->closing;
}

void PeerEventHandler::SendClientInfo(MiniRtcPeerPtr* peer,
                                      const std::string& client_id) {
  if (!peer) {
    return;
  }

  const nlohmann::json message = {{"type", "client_info"},
                                  {"version", CROSSDESK_VERSION},
                                  {"platform", HostPlatformName(kClientPlatform)},
                                  {"trust_auth_version", 1}};
  const std::string payload = message.dump();
  if (PeerSendSignalMessage(peer, payload.data(), payload.size()) != 0) {
    LOG_WARN("Failed to report client information");
  }
}

PeerEventHandler::PeerEventHandler(GuiRuntime& owner) : owner_(owner) {
  owner_.transfers_.Connected(this, "");
}

std::shared_ptr<gui_detail::RemoteSession> PeerEventHandler::ControllerSession() const {
  // C- identifies the local controller login. Concurrent outgoing sessions
  // share that login, but each has its own callback handler.
  std::shared_lock lock(owner_.remote_sessions_mutex_);
  if (owner_.peer_events_.get() == this) return nullptr;
  for (const auto& [_, session] : owner_.remote_sessions_) {
    if (session && session->peer_events_.get() == this && !session->closing_) return session;
  }
  return nullptr;
}

int PeerEventHandler::OnSignalExchange(MiniRtcSignalExchangeStage stage, const char* message,
    size_t size, char* response, size_t capacity, void* user_data) {
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler || !message) return -1;
  auto callback = handler->EnterCallback();
  if (!callback) return -1;
  if (stage == MiniRtcSignalExchangeStage::IncomingMessage &&
      !handler->device_login_.Pending()) return 0;
  if (stage == MiniRtcSignalExchangeStage::PrepareLogin) {
    if (auto session = handler->ControllerSession()) {
      using Phase = gui_detail::RemoteSession::NegotiationPhase;
      auto previous = Phase::signaling;
      session->negotiation_phase_.compare_exchange_strong(previous, Phase::authenticating);
    }
  }
  try {
    const bool was_pending = handler->device_login_.Pending();
    const int rc = handler->device_login_.Exchange(stage,
        nlohmann::json::parse(message, message + size),
        handler->owner_.trusted_devices_.get(), response, capacity);
    if (was_pending && !handler->device_login_.Pending() && rc >= 0) {
      handler->owner_.SetServerCapabilities(handler->device_login_.Capabilities());
    }
    return rc;
  } catch (const std::exception&) {
    LOG_ERROR("Device login protocol or identity unavailable");
    return -1;
  }
}

void PeerEventHandler::OnSignalMessage(const char* message, size_t size,
                                       void* user_data) {
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback) return;
  GuiRuntime* runtime = &handler->owner_;
  if (!message || size == 0) {
    return;
  }
  std::string s(message, size);
  auto j = nlohmann::json::parse(s, nullptr, false);
  if (j.is_discarded() || !j.contains("type") || !j["type"].is_string()) {
    return;
  }
  std::string type = j["type"].get<std::string>();
#ifdef _WIN32
  if (runtime->unattended_host_ && runtime->local_host_ &&
      (type == "presence" || type == "presence_update"))
    runtime->local_host_->Send({{"op", "signal"}, {"message", s}});
#endif
  if (type == "account_control_activity" || type == "control_disconnect" ||
      type == "account_control_policy_changed") {
    if (size > 16384) return;
    {
      std::shared_lock lock(runtime->remote_sessions_mutex_);
      if (runtime->peer_events_.get() != handler || !runtime->signal_connected_.load()) return;
    }
    runtime->ReceiveControlSignal(j, *handler);
    return;
  }
  if (type == "trust_auth_required" && j.contains("user_id") &&
      j["user_id"].is_string()) {
    bool is_host_peer = false;
    {
      std::shared_lock lock(runtime->remote_sessions_mutex_);
      is_host_peer = runtime->peer_events_.get() == handler;
    }
    if (is_host_peer) {
      runtime->MarkPasswordlessController(j["user_id"].get<std::string>());
    }
  } else if (type == "user_join_transmission" && j.contains("status") &&
      j["status"] == "failed" && j.contains("transmission_id") &&
      j["transmission_id"].is_string()) {
    const auto props = runtime->FindRemoteSession(j["transmission_id"].get<std::string>());
    if (props && !props->closing_) {
      props->connection_auth_.Rejected(j);
      const auto auth = props->connection_auth_.Get();
      // Only an actual incorrect-password rejection clears the saved
      // credential and asks the user to re-enter one. A missing password for
      // a same-account/trusted-device attempt, or a transient join failure,
      // must not masquerade as credential rejection.
      if (auth.incorrect_password)
        props->credential_rejected_.store(true, std::memory_order_release);
    }
  } else if (type == "presence") {
    // Only a full snapshot answering a request prepared on this live signal
    // session can establish presence. Delayed responses from a previous
    // subscription are rejected before they can re-enable deltas.
    if (!j.contains("devices") || !j["devices"].is_array()) return;
    const auto snapshot = runtime->device_presence_cache_.BeginResponseSnapshot();
    if (!snapshot) return;
    bool probe_online = false;
    std::string probe_id;
    {
      std::lock_guard<std::mutex> lock(runtime->pending_presence_probe_mutex_);
      if (runtime->pending_presence_probe_)
        probe_id = runtime->pending_presence_remote_id_;
    }
    for (auto& dev : j["devices"]) {
      if (!dev.is_object() || !dev.contains("id") ||
          !dev["id"].is_string() || !dev.contains("online") ||
          !dev["online"].is_boolean())
        continue;
      const std::string id = dev["id"].get<std::string>();
      const bool online = dev["online"].get<bool>();
      const int64_t last_seen = dev.value("last_seen", static_cast<int64_t>(0));
      const std::string platform = dev.value("platform", std::string{});
      const std::string version = dev.value("version", std::string{});
      if (!runtime->device_presence_cache_.SetSnapshotOnline(
              snapshot, id, online, DevicePresenceCache::Clock::now(),
              last_seen, platform, version))
        continue;
      if (!probe_id.empty() && probe_id == id) probe_online = online;
    }
    if (!runtime->device_presence_cache_.EndSnapshot(snapshot)) return;
    {
      std::lock_guard<std::mutex> lock(runtime->pending_presence_probe_mutex_);
      if (runtime->pending_presence_probe_ &&
          runtime->pending_presence_remote_id_ == probe_id) {
        runtime->pending_presence_result_ready_ = true;
        runtime->pending_presence_online_ = probe_online;
      }
    }
  } else if (type == "presence_update" &&
             runtime->device_presence_cache_.HasSnapshot()) {
    if (j.contains("id") && j["id"].is_string() && j.contains("online") &&
        j["online"].is_boolean()) {
      const std::string id = j["id"].get<std::string>();
      const bool online = j["online"].get<bool>();
      const int64_t last_seen = j.value("last_seen", static_cast<int64_t>(0));
      const std::string platform = j.value("platform", std::string{});
      const std::string version = j.value("version", std::string{});
      if (runtime->device_presence_cache_.SetDeltaOnline(
              id, online, DevicePresenceCache::Clock::now(), last_seen,
              platform, version)) {
        std::lock_guard<std::mutex> lock(
            runtime->pending_presence_probe_mutex_);
        if (runtime->pending_presence_probe_ &&
            runtime->pending_presence_remote_id_ == id) {
          runtime->pending_presence_result_ready_ = true;
          runtime->pending_presence_online_ = online;
        }
      }
    }
  } else if (type == "change_password") {
    std::lock_guard<std::mutex> lock(runtime->password_change_mutex_);
    if (!runtime->password_change_pending_) {
      LOG_WARN("Ignore unexpected password change response");
      return;
    }

    if (!j.contains("request_id") || !j["request_id"].is_string() ||
        j["request_id"].get<std::string>() !=
            runtime->pending_password_change_request_id_) {
      LOG_WARN("Ignore password change response with unexpected request id");
      return;
    }

    if (j.contains("user_id") && j["user_id"].is_string()) {
      const std::string response_user_id = j["user_id"].get<std::string>();
      if (!response_user_id.empty() &&
          response_user_id != runtime->client_id_) {
        LOG_WARN("Ignore password change response for unexpected device");
        return;
      }
    }

    runtime->password_change_succeeded_ =
        j.contains("status") && j["status"].is_string() &&
        j["status"].get<std::string>() == "success";
    runtime->password_change_six_only_ =
        j.contains("reason") && j["reason"].is_string() &&
        j["reason"].get_ref<const std::string&>() == "Password must contain exactly 6 characters";
    // A rejected replay cannot tell us whether the original request committed.
    runtime->password_change_result_uncertain_ = runtime->password_change_recovery_ &&
                                                !runtime->password_change_succeeded_;
    runtime->password_change_result_ready_ = true;
#if defined(__APPLE__) || defined(_WIN32)
  } else if (type == "display_invite_result") {
    {
      std::shared_lock lock(runtime->remote_sessions_mutex_);
      if (runtime->peer_events_.get() != handler || !runtime->signal_connected_.load()) return;
    }
    if (!j.contains("to") || !j["to"].is_string() || !j.contains("nonce") || !j["nonce"].is_string() ||
        !j.contains("status") || !j["status"].is_string()) return;
    const auto& status = j["status"].get_ref<const std::string&>();
    if (status != "sent" && status != "offline" && status != "unavailable" && status != "rate_limited") return;
    std::lock_guard lock(runtime->account_state_mutex_);
    auto it = runtime->display_invitations_.find(j["to"].get_ref<const std::string&>());
    if (it != runtime->display_invitations_.end() && it->second.nonce == j["nonce"].get_ref<const std::string&>() &&
        it->second.generation == runtime->account_session_generation_ && handler->IsActive()) {
      it->second.status = status;
      runtime->account_ui_dirty_.store(true, std::memory_order_release);
    }
#endif
  } else if (type == "account_device_joined" ||
             type == "account_device_updated" ||
             type == "account_device_revoked") {
    // Account pushes can only withdraw grants, and belong to the current
    // authenticated host signaling peer, never to viewer or LAN transports.
    {
      std::shared_lock lock(runtime->remote_sessions_mutex_);
      if (runtime->peer_events_.get() != handler || runtime->unattended_host_ ||
          runtime->managed_host_frontend_ || !runtime->signal_connected_.load()) return;
    }
    if (auto event = ParseAccountServerEvent(j)) {
      runtime->ReceiveAccountServerEvent(*event, *handler);
    }
  }
}

void PeerEventHandler::OnSignalStatus(MiniRtcSignalStatus status, const char* user_id,
                                      size_t user_id_size, void* user_data) {
  using RecoveryAction = GuiRuntime::CredentialRecoveryAction;
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback) return;
  GuiRuntime* runtime = &handler->owner_;

  std::string client_id(user_id, user_id_size);
  if (client_id == runtime->client_id_) {
    {
      std::shared_lock lock(runtime->remote_sessions_mutex_);
      if (runtime->peer_events_.get() != handler) return;
    }
    runtime->signal_status_ = status;
    runtime->device_presence_cache_.SetSignalConnected(
        status == MiniRtcSignalStatus::MiniRtcSignalConnected);
    if (MiniRtcSignalStatus::MiniRtcSignalConnecting == status) {
      runtime->signal_connected_ = false;
    } else if (MiniRtcSignalStatus::MiniRtcSignalConnected == status) {
      runtime->signal_connected_ = true;
      runtime->need_to_send_recent_connections_ = true;
      LOG_INFO("Connected to signal server");
      SendClientInfo(runtime->peer_, client_id);
      std::lock_guard<std::mutex> lock(runtime->password_change_mutex_);
      if (runtime->credential_recovery_in_progress_) {
        if (!handler->device_login_.UsedPassword()) {
          runtime->credential_recovery_action_ = RecoveryAction::ResumePending;
        } else if (runtime->credential_recovery_attempt_pending_) {
          runtime->credential_recovery_action_ = RecoveryAction::PromotePending;
        } else {
          runtime->credential_recovery_action_ = RecoveryAction::ClearPending;
        }
      }
    } else if (MiniRtcSignalStatus::MiniRtcSignalFailed == status) {
      runtime->signal_connected_ = false;
      std::lock_guard<std::mutex> lock(runtime->password_change_mutex_);
      if (runtime->credential_recovery_in_progress_ &&
          runtime->credential_recovery_attempt_pending_) {
        runtime->credential_recovery_action_ = RecoveryAction::RetryActive;
      }
    } else if (MiniRtcSignalStatus::MiniRtcSignalClosed == status) {
      runtime->signal_connected_ = false;
    } else if (MiniRtcSignalStatus::MiniRtcSignalReconnecting == status) {
      runtime->signal_connected_ = false;
    } else if (MiniRtcSignalStatus::MiniRtcSignalServerClosed == status) {
      runtime->signal_connected_ = false;
    } else if (MiniRtcSignalStatus::MiniRtcSignalTlsCertError == status) {
      runtime->signal_connected_ = false;
    }
    const auto& caps = handler->device_login_.Capabilities();
    runtime->AccountSignalChanged(status == MiniRtcSignalStatus::MiniRtcSignalConnected &&
                                  caps.account_sync_v1 && caps.auto_mesh_v1, handler);
  } else {
    if (client_id.rfind("C-", 0) != 0) {
      return;
    }

    auto props = handler->ControllerSession();
    if (!props) return;
    using Phase = gui_detail::RemoteSession::NegotiationPhase;
    if (status == MiniRtcSignalConnected) {
      // The login callback follows the submission of any queued Join. ICE
      // callbacks can already have advanced the same session in the meantime.
      auto previous = Phase::authenticating;
      if (!props->negotiation_phase_.compare_exchange_strong(previous, Phase::logged_in) &&
          previous == Phase::signaling)
        props->negotiation_phase_.compare_exchange_strong(previous, Phase::logged_in);
    } else if (status == MiniRtcSignalConnecting || status == MiniRtcSignalReconnecting) {
      // A queued Join survives an initial socket retry. Once login or ICE was
      // reached, a fresh login alone does not resubmit the old request.
      const auto previous = props->negotiation_phase_.exchange(Phase::signaling);
      if (previous == Phase::logged_in || previous == Phase::ice_checking)
        props->join_submitted_ = false;
    } else {
      props->join_submitted_ = false;
      props->negotiation_phase_ = Phase::failed;
    }
    props->signal_status_ = status;
    if (MiniRtcSignalStatus::MiniRtcSignalConnecting == status) {
      props->signal_connected_ = false;
    } else if (MiniRtcSignalStatus::MiniRtcSignalConnected == status) {
      props->signal_connected_ = true;
      LOG_INFO("Connected to signal server");
      SendClientInfo(props->peer_, client_id);
    } else if (MiniRtcSignalStatus::MiniRtcSignalFailed == status) {
      props->signal_connected_ = false;
    } else if (MiniRtcSignalStatus::MiniRtcSignalClosed == status) {
      props->signal_connected_ = false;
    } else if (MiniRtcSignalStatus::MiniRtcSignalReconnecting == status) {
      props->signal_connected_ = false;
    } else if (MiniRtcSignalStatus::MiniRtcSignalServerClosed == status) {
      props->signal_connected_ = false;
    } else if (MiniRtcSignalStatus::MiniRtcSignalTlsCertError == status) {
      props->signal_connected_ = false;
    }
  }
}

void PeerEventHandler::OnConnectionStatus(MiniRtcConnectionStatus status,
                                          const char* user_id, size_t size,
                                          void* context) {
  auto* handler = static_cast<PeerEventHandler*>(context);
  if (!handler) return;
  if (handler->direct_bound_) {
    auto callback = handler->EnterCallback();
    if (callback)
      if (auto session = handler->direct_.lock()) session->Status(status);
    return;
  }
  DispatchConnectionStatus(status, user_id, size, context);
}

void PeerEventHandler::DispatchConnectionStatus(MiniRtcConnectionStatus status,
                                                const char* user_id,
                                                const size_t user_id_size,
                                                void* user_data) {
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback) return;
  GuiRuntime* runtime = &handler->owner_;

  std::string remote_id = handler->ConnectionKey(user_id, user_id_size);
  const bool disconnected = status == MiniRtcConnectionStatus::MiniRtcConnectionDisconnected ||
                            status == MiniRtcConnectionStatus::MiniRtcConnectionFailed ||
                            status == MiniRtcConnectionStatus::MiniRtcConnectionClosed;
  if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected)
    runtime->transfers_.Connected(handler, remote_id);
  else if (disconnected) {
    runtime->transfers_.Cancel(handler, remote_id);
    runtime->ForgetPairedContactsPeer(remote_id);
  }
  std::shared_ptr<GuiRuntime::RemoteSession> props;
  {
    std::shared_lock lock(runtime->remote_sessions_mutex_);
    auto it = runtime->remote_sessions_.find(remote_id);
    if (it != runtime->remote_sessions_.end()) {
      props = it->second;
    }
  }

  if (status != MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
    if (props && props->peer_events_.get() == handler) {
      if (props->connection_status_ == MiniRtcConnectionConnected)
        props->media_binding_ = ++GuiRuntime::RemoteSession::next_media_binding_;
      runtime->StopSessionMicrophone(*props, false);
      props->host_true_color_ready_ = false;
      props->gamepad_ticket_ = 0;
      props->voice_route_ = 0;
      props->supports_microphone_playback_ = false;
      props->host_microphone_allowed_ = false;
      props->supports_settings_sync_ = false;
      std::lock_guard lock(props->settings_sync_mutex_);
      props->settings_sync_.Cancel();
    } else if (!props) {
      runtime->WithdrawMicrophonePlayback(remote_id, handler);
      runtime->WithdrawSettingsSync(remote_id, handler);
    }
  }
  uint64_t controller_instance = 0;
  // Direct sessions are admitted only after encrypted data is ready. The
  // TLS signalling socket already knows both addresses before the first stats.
  if (status == MiniRtcConnectionConnected && handler->IsDirect()) {
    if (auto session = handler->direct_.lock(); session && session->authorized && session->channel) {
      runtime->transfers_.NoteLanRoute(handler, remote_id,
          session->channel->local_address, session->channel->remote_address);
    }
  }
  if (!props) {
    if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
      if (!handler->DataAllowed()) return;
      if (!handler->IsDirect()) {
#ifdef _WIN32
        if (runtime->managed_host_frontend_) {
          std::lock_guard lock(runtime->local_host_state_mutex_);
          const auto mirror = runtime->mirrored_controllers_.find(remote_id);
          if (mirror != runtime->mirrored_controllers_.end() &&
              runtime->local_host_status_.values.value("disconnect_by_instance", false))
            controller_instance = mirror->second;
        } else
#endif
        {
          std::shared_lock lock(runtime->remote_sessions_mutex_);
          if (runtime->peer_events_.get() == handler)
            controller_instance = MiniRtcGetConnectedPeerInstance(runtime->peer_, remote_id.c_str());
        }
      }
      if (!runtime->BeginControllerTrust(remote_id, handler, controller_instance)) return;
      if (!handler->IsDirect() && controller_instance) {
        std::shared_lock lock(runtime->remote_sessions_mutex_);
        if (runtime->peer_events_.get() == handler && runtime->peer_)
          MiniRtcAdmitPeerInstance(runtime->peer_, remote_id.c_str(), controller_instance);
      }
      runtime->BeginDisplayResolutionStartup(remote_id, handler);
    } else {
      runtime->ForgetControllerTrust(remote_id, handler);
      std::lock_guard lock(runtime->display_resolution_commands_mutex_);
      std::erase_if(runtime->display_resolution_commands_, [&](const auto& request) {
        return request.remote_id == remote_id;
      });
      runtime->initial_display_resolutions_.erase(remote_id);
    }
#ifdef _WIN32
    if (runtime->unattended_host_) {
      std::lock_guard lock(runtime->local_host_state_mutex_);
      if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnecting ||
          status == MiniRtcConnectionStatus::MiniRtcConnectionGathering) {
        // Keep early host info across negotiation callbacks. A new negotiation
        // for an admitted ID must discard the previous session's capabilities.
        auto& info = runtime->local_controller_info_[remote_id];
        if (info.contains("epoch")) info.clear();
      } else if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
        auto& info = runtime->local_controller_info_[remote_id];
        if (controller_instance) info["epoch"] = controller_instance;
      } else if (disconnected) {
        runtime->local_controller_info_.erase(remote_id);
      }
    }
#endif
  }

  if (props) {
    runtime->is_client_mode_ = true;
    if (status == MiniRtcConnectionConnecting || status == MiniRtcConnectionGathering)
      props->negotiation_phase_ = gui_detail::RemoteSession::NegotiationPhase::ice_checking;
    props->connection_status_.store(status);
    if (status != MiniRtcConnectionStatus::MiniRtcConnectionConnecting && status != MiniRtcConnectionStatus::MiniRtcConnectionGathering)
      props->connection_auth_.Complete();

    switch (status) {
      case MiniRtcConnectionStatus::MiniRtcConnectionConnected: {
        // A successful connection clears every prior credential/trust
        // rejection, including the pending password-prompt reset, so the
        // snapshot cannot stay permanently marked credential_rejected.
        props->credential_rejected_.store(false, std::memory_order_release);
        props->password_prompt_reset_pending_.store(false, std::memory_order_release);
        {
          std::lock_guard lock(props->remote_version_mutex_);
          props->trust_reject_reason_.clear();
        }
        runtime->ResetRemoteServiceStatus(*props);
        {
          std::lock_guard lock(props->remote_cursor_state_mutex_);
          props->remote_cursor_state_ = {};
          props->remote_cursor_state_received_ = false;
          props->cursor_presentation_ = {};
        }
        // A reconnect re-advertises capabilities; never inherit the previous
        // connection's cursor acknowledgement.
        props->supports_cursor_modes_ = false;
        props->cursor_mode_ack_ = kCursorModeAckNone;
        if (props->watch_only_.load(std::memory_order_relaxed) ||
            props->view_only_locked_.load(std::memory_order_relaxed)) {
          static constexpr const char kWatchOnlyMsg[] =
              R"({"type":"session_watch_only","enabled":true})";
          MiniRtcSendReliableDataFrame(
              props->peer_, kWatchOnlyMsg, sizeof(kWatchOnlyMsg) - 1,
              runtime->control_data_label_.c_str());
        }
        {
          const bool data_only = props->media_paused_for_file_only_.load();
          const auto msg = runtime->BuildHostInformation(true,
              data_only ? std::vector<DisplayResolutionPreference>{} :
                  runtime->config_center_->GetRemoteDisplayPreferences(props->device_preference_key_),
              false, nullptr, data_only);
          const int ret =
              MiniRtcSendReliableDataFrame(props->peer_, msg.data(), msg.size(),
                                    runtime->control_data_label_.c_str());
          if (ret != 0) {
            LOG_WARN("Host information send failed, ret={}", ret);
          }
        }

        props->host_restarting_.store(false, std::memory_order_release);
        props->host_disconnected_.store(false, std::memory_order_release);
        props->connection_established_ = true;
        // Ice-ready anchor for the first-presented observability line.
        props->session_observability_->connected_since_epoch_ns.store(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count(),
            std::memory_order_relaxed);
        props->was_connected_ = true;
        props->recent_connection_dirty_ = true;
        break;
      }
      case MiniRtcConnectionStatus::MiniRtcConnectionDisconnected:
      case MiniRtcConnectionStatus::MiniRtcConnectionFailed:
      case MiniRtcConnectionStatus::MiniRtcConnectionClosed: {
        // The LAN manager also reports Closed for network failures. Only a
        // peer bye or the explicit control notice means the host ended it.
        if (status == MiniRtcConnectionStatus::MiniRtcConnectionClosed &&
            !props->closing_ && props->was_connected_ && !props->host_restarting_ &&
            (!handler->IsDirect() || (props->lan_session_ &&
                                      props->lan_session_->error == "RemoteClosed"))) {
          props->host_disconnected_.store(true, std::memory_order_release);
        }
        // The disconnect path clears every per-session accumulator below,
        // including the transport codec report the session summary reads.
        // Capture both before any reset runs: the summary emitted at the
        // video reset must describe the session that just ended, and
        // ResetRemoteSessionResources may run too late (after this handler)
        // to ever see live values. Consume-once semantics in
        // LogVideoSessionSummary keep the later emission a no-op.
        std::string session_codec;
        int session_fps_tier = 0;
        {
          const auto codecs = props->net_traffic_stats_.LoadVideoCodecs();
          session_codec = !codecs.local_decoder.empty() ? codecs.local_decoder
                                                        : codecs.remote_encoder;
          std::lock_guard lock(props->video_settings_mutex_);
          session_fps_tier = props->video_settings_.frame_rate;
        }
        runtime->keyboard_.ReleaseRemotePressedKeys(remote_id,
                                                    "connection_closed");
        props->connection_established_ = false;
        {
          std::lock_guard lock(props->remote_version_mutex_);
          props->remote_host_info_received_ = false;
          props->remote_platform_ = HostPlatform::Unknown;
          props->remote_version_.clear();
          props->remote_capture_method_.clear();
          // Admission rejection is followed immediately by transport teardown.
          // Keep its diagnosis until the UI consumes/retries this failed attempt.
          if (!props->credential_rejected_.load(std::memory_order_acquire) &&
              !props->password_prompt_reset_pending_.load(std::memory_order_acquire))
            props->trust_reject_reason_.clear();
        }
        props->net_traffic_stats_.Reset();
        props->received_video_stats_.Reset();
        {
          std::lock_guard lock(props->gallery_frame_mutex_);
          props->gallery_video_latency_->Reset();
          props->gallery_frame_timing_ = {};
        }
        props->traversal_mode_ = MiniRtcTraversalMode::MiniRtcTraversalUnknown;
        props->enable_mouse_control_ = false;
        props->preview_subscription_supported_ = false;
        props->preview_resolution_supported_ = false;
        props->preview_fps15_supported_ = false;
        props->preview_bandwidth_supported_ = false;
        props->high_bitrate_supported_ = false;
        props->high_fps_supported_ = false;
        props->android_editor_ = 0;
        // supports_relative_mouse_ is a per-connection capability exactly like
        // high_fps_supported_ above: it is advertised in BuildHostInformation
        // and parsed into props on the control stream. It must be cleared here
        // alongside the other capabilities, otherwise a reconnecting stock peer
        // (which does not advertise it) would inherit the previous peer's
        // relative-mouse capability and be offered a mode it cannot serve.
        props->supports_relative_mouse_ = false;
        props->trackpad_backend_ = 0;
        props->trackpad_failed_ = false;
        props->supports_power_actions_ = false;
        props->supports_cursor_modes_ = false;
        props->cursor_mode_ack_ = kCursorModeAckNone;
        props->supports_binary_input_ = false;
        props->supports_mouse_side_buttons_ = false;
        props->clipboard_image_supported_ = false;
        // host_mute_requested_ deliberately survives: it is user intent,
        // re-armed on the next capable advertisement exactly like the video
        // frame-rate preference. Only the capability clears here.
        props->host_mute_supported_ = false;
        props->host_output_mute_ = HostMuteState::unknown;
        props->preview_needs_sync_ = true;
        props->preview_ack_ = 0;
        props->preview_accepted_ = false;
        props->clipboard_allowed_ = false;
        props->clipboard_requested_ =
            !props->watch_only_.load() && !props->view_only_locked_.load();
        ++props->input_generation_;
        runtime->ResetRemoteServiceStatus(*props);
        {
          std::lock_guard lock(props->video_settings_mutex_);
          props->video_settings_supported_ = false;
          props->live_video_settings_.Reset();
          props->applied_video_settings_.accepted = false;
        }
        {
          std::lock_guard lock(props->display_resolution_mutex_);
          props->display_resolution_ = {};
        }
        {
          std::lock_guard lock(props->remote_cursor_state_mutex_);
          props->remote_cursor_state_ = {};
          props->remote_cursor_state_received_ = false;
          props->cursor_presentation_ = {};
        }

        VideoRenderer::Snapshot native_snapshot;
        bool needs_native_snapshot = false;
        if (runtime->config_center_->GetRemotePreviewMode() == RemotePreviewMode::Screenshot) {
          std::lock_guard<std::mutex> lock(props->video_frame_mutex_);
          needs_native_snapshot =
              !props->thumbnail_frame_ || props->thumbnail_frame_->empty();
        }
        if (needs_native_snapshot) {
          if (auto renderer = props->GetVideoRenderer()) {
            native_snapshot = renderer->PinLatestNv12(remote_id);
          }
        }
        {
          std::lock_guard<std::mutex> lock(props->video_frame_mutex_);
          // The media session ends here. Emit the once-per-session summary
          // BEFORE Reset() clears the rolling decode/render windows and the
          // inter-present measurement: quit-path teardown closes the
          // connection first, so without this emission the summary in
          // ResetRemoteSessionResources would always read wiped windows
          // (wave-6 loopback smoke: decode_samples=0, render_samples=0 and
          // inter_present=none in every session despite a healthy frame
          // path, because this handler's reset ran first).
          LogVideoSessionSummary(*props->video_latency_,
                                 VideoLatencyFrame::Clock::now(),
                                 session_codec, session_fps_tier);
          LogVideoFrameDiagnostics(props->remote_id_, props->video_latency_->Reset());
          props->video_frame_timing_ = {};
          props->front_frame_.reset();
          props->back_frame_.reset();
          if (native_snapshot &&
              runtime->config_center_->GetRemotePreviewMode() == RemotePreviewMode::Screenshot &&
              (!props->thumbnail_frame_ || props->thumbnail_frame_->empty())) {
            props->thumbnail_snapshot_ = std::move(native_snapshot);
          }
          props->video_width_ = 0;
          props->video_height_ = 0;
          props->video_size_ = 0;
          props->render_rect_dirty_ = true;
          props->stream_cleanup_pending_ = true;
        }
        auto native_renderer = props->GetVideoRenderer();
        if (native_renderer) {
          native_renderer->DiscardStream(remote_id);
        }
        runtime->NotifyVideoFrameReady(*props);

        if (status == MiniRtcConnectionStatus::MiniRtcConnectionClosed) {
          props->remote_close_pending_.store(true, std::memory_order_release);
        }

        break;
      }
      default:
        break;
    }
  } else {
    runtime->is_client_mode_ = false;
    if (disconnected) {
      runtime->HandleServerControllerDisconnected(remote_id, "connection_closed");
      return;
    }
    uint64_t new_ticket = 0;
    if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
      bool replaced;
      {
        std::unique_lock lock(runtime->connection_status_mutex_);
        replaced = runtime->incoming_sessions_.RetireReplaced(remote_id, controller_instance);
        if (replaced) runtime->gamepad_host_.Release(remote_id);
#ifdef _WIN32
        if (replaced) trackpad::Release(remote_id);
#endif
      }
      if (replaced) runtime->transfers_.RevokeHosted(remote_id);
    }
    {
      std::unique_lock lock(runtime->connection_status_mutex_);
      if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
        new_ticket = runtime->incoming_sessions_.Connected(remote_id, controller_instance);
        // ICE can report readiness again on the same transport. The viewer
        // still owns its acknowledged Main10, quality and pause requests.
        if (new_ticket) runtime->preview_subscriptions_.Remove(remote_id);
      } else {
        runtime->incoming_sessions_.Remove(remote_id);
        runtime->gamepad_host_.Release(remote_id);
#ifdef _WIN32
        trackpad::Release(remote_id);
#endif
      }
      runtime->connection_status_[remote_id] = status;
      runtime->incoming_controllers_changed_ = true;
      if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected)
        runtime->remote_input_.Connect(remote_id);
#if _WIN32
      runtime->windows_rdp_handoff_connected_->store(std::any_of(
          runtime->connection_status_.begin(), runtime->connection_status_.end(),
          [](const auto& entry) { return entry.second == MiniRtcConnectionStatus::MiniRtcConnectionConnected; }),
          std::memory_order_relaxed);
#endif
      runtime->devices_.OnControllerConnectionsChanged();
    }

    if (status == MiniRtcConnectionStatus::MiniRtcConnectionConnected) {
#if _WIN32
      runtime->last_windows_service_status_tick_ = 0;
#endif
      if (!runtime->managed_host_frontend_ || handler->IsDirect())
        runtime->AnnounceHostCapabilities(remote_id);

      if (PrivacySessionPolicy::IsWebController(remote_id))
        runtime->UpdateControllerMedia(remote_id, true, true);
      runtime->is_server_mode_ = true;
      runtime->remote_client_id_ = remote_id;
      if (!runtime->managed_host_frontend_ || handler->IsDirect())
        runtime->start_mouse_controller_ = true;
    }
  }
}

void GuiRuntime::UpdateControllerMedia(const std::string& remote_id, bool video, bool audio) {
  uint64_t ticket = 0;
  {
    std::unique_lock lock(connection_status_mutex_);
    const bool was_viewing = incoming_sessions_.WantsVideo(remote_id);
    if (!incoming_sessions_.SetMedia(remote_id, video, audio)) return;
    incoming_controllers_changed_ = true;
    if (video == was_viewing) return;
    if (!video) {
      cursor_modes_.RemoveController(remote_id);
      gamepad_host_.Release(remote_id);
#ifdef _WIN32
      trackpad::Release(remote_id);
#endif
      privacy_sessions_.Disconnected(remote_id);
      ApplyPrivacyAdmission(false);
      return;
    }
    const bool automatic = privacy_sessions_.Connected(
        remote_id, config_center_->IsEnablePrivacyScreen());
    ApplyPrivacyAdmission(automatic);
    ticket = incoming_sessions_.rows().at(remote_id).ticket;
  }

  // Wallpaper fallback can capture the wallpaper window on macOS. Delay
  // the request itself until a video subscriber is actually present.
#if defined(__APPLE__) || defined(_WIN32) || (defined(__linux__) && !defined(__OHOS__))
  if (unattended_host_) return;
  std::weak_ptr<PeerEventHandler> events = ControllerEvents(remote_id);
  wallpaper_preview::Request([this, events, remote_id, ticket](const auto& image) {
    auto owner = events.lock();
    if (!owner) return;
    auto active = owner->EnterCallback();
    if (!active) return;
    if (!IsAuthorizedController(remote_id)) return;
    const auto frames = wallpaper_preview::ChunkMessages(image);
    if (frames.empty()) return;
    {
      std::shared_lock lock(connection_status_mutex_);
      if (!incoming_sessions_.Find(remote_id, ticket) || !incoming_sessions_.WantsVideo(remote_id)) return;
    }
    for (const auto& frame : frames) {
      if (SendControllerData(remote_id, frame.data(), frame.size(), kControlStream) != 0) break;
    }
  });
#else
  (void)ticket;
#endif
}

void PeerEventHandler::OnNetStatusReport(
    const char* client_id, size_t client_id_size, MiniRtcTraversalMode mode,
    const MiniRtcNetTrafficStats* net_traffic_stats, const char* user_id,
    const size_t user_id_size, void* user_data) {
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback) return;
  GuiRuntime* runtime = &handler->owner_;

  const std::string_view identity(client_id, client_id_size);
  if (!handler->IsDirect() && credential_cache::ValidIdentity(identity) &&
      std::string_view(user_id, user_id_size).find('-') == std::string_view::npos) {
    bool recovering;
    {
      std::lock_guard lock(runtime->password_change_mutex_);
      recovering = runtime->credential_recovery_in_progress_;
    }
    // During recovery the signal status handler decides which password was
    // authenticated. A login callback cannot replace the committed value yet.
    if (!recovering) {
      const std::string current(identity);
      if (!runtime->settings_.ApplyHostIdentity(current, runtime->config_center_->IsSelfHosted()))
        LOG_ERROR("Failed to persist the device identity");
#if defined(__linux__) && !defined(__OHOS__)
      HeadlessConsole::Instance().SetIdentity(current);
#endif
    }
  }

  std::string remote_id = handler->ConnectionKey(user_id, user_id_size);
  auto props = runtime->FindRemoteSession(remote_id);
  if (net_traffic_stats && mode != MiniRtcTraversalUnknown &&
      (props ? props->peer_events_.get() : runtime->ControllerEvents(remote_id).get()) == handler) {
    if (auto pacer = runtime->transfers_.PacerFor(handler, remote_id)) {
      auto report = file_transfer::TransferNetwork(mode, *net_traffic_stats);
      if (props) {
        report.video_session = !props->media_paused_for_file_only_.load();
      } else {
        std::shared_lock lock(runtime->connection_status_mutex_);
        report.video_session = runtime->incoming_sessions_.WantsVideo(remote_id);
      }
      pacer->Observe(report);
    }
    if (!handler->IsDirect() && !runtime->unattended_host_) {
      const bool lan = mode == MiniRtcTraversalLan;
      runtime->transfers_.NoteLanRoute(handler, remote_id,
          lan ? net_traffic_stats->local_endpoint : "", lan ? net_traffic_stats->remote_endpoint : "",
          net_traffic_stats->audio_data_srtp_active);
    }
  }
  if (!props) {
    bool report_codecs = false;
    {
      std::shared_lock lock(runtime->connection_status_mutex_);
      const auto status = runtime->connection_status_.find(remote_id);
      report_codecs = runtime->codec_status_controllers_.count(remote_id) != 0 &&
          status != runtime->connection_status_.end() &&
          status->second == MiniRtcConnectionStatus::MiniRtcConnectionConnected;
    }
    if (net_traffic_stats)
      runtime->NoteControllerSrtp(remote_id, net_traffic_stats->srtp_active);
    if (net_traffic_stats && runtime->ControllerEvents(remote_id).get() == handler)
      runtime->NoteMicrophoneRoute(remote_id, handler, net_traffic_stats->audio_data_srtp_active);
    if (net_traffic_stats && report_codecs) {
      RemoteAction action{};
      action.type = ControlType::video_codec_status;
      std::snprintf(action.vcs.encoder, sizeof(action.vcs.encoder), "%.*s",
                    static_cast<int>(sizeof(net_traffic_stats->video_encoder)),
                    net_traffic_stats->video_encoder);
      const auto message = action.to_json();
      // Report only to this controller, after releasing the status lock.
      runtime->SendControllerData(remote_id, message.data(), message.size(),
                                  runtime->control_data_label_.c_str());
    }
    return;
  }
  if (props->traversal_mode_ != mode) {
    props->net_traffic_stats_.ResetLatency();
    props->relay_profile_applied_ = false;
    props->traversal_mode_ = mode;
    props->preview_needs_sync_ = true;
    LOG_INFO("Net mode: [{}]", int(props->traversal_mode_.load()));
  }

  if (!net_traffic_stats) {
    return;
  }

  // only display client side net status if connected to itself
  if (!(runtime->peer_reserved_ && !strstr(client_id, "C-"))) {
    props->net_traffic_stats_.Store(*net_traffic_stats);
    if (!net_traffic_stats->audio_data_srtp_active)
      runtime->StopSessionMicrophone(*props, false, "encryption_required");
    // Bind the live D8 HUD media-timing fields: the transport now carries the
    // video/audio playout (jitter buffer) target delays, so surface them in
    // the stream stats overlay. Negative means unavailable/disabled, which the
    // HUD renders as unavailable rather than a false zero.
    props->net_traffic_stats_.StoreMediaTiming(
        net_traffic_stats->video_target_delay_ms,
        net_traffic_stats->audio_target_delay_ms);
    // Periodic machine-readable network sample. The transport reports
    // roughly once per second; logging the raw counters here is the only
    // durable record — the cache above exists for UI display and is reset
    // on teardown. Loss rate is the receive-path fraction [0,1]; bitrate is
    // the reporting interval's inbound video bits/second. RTT is -1 until
    // the first valid sample.
    if (net_traffic_stats->video_inbound_stats.bitrate > 0 ||
        net_traffic_stats->rtt_ms >= 0) {
      LOG_INFO(
          "Net sample: remote={} rtt_ms={:.1f} video_in_bps={} "
          "video_in_loss={:.4f} playout_target_ms={} audio_in_bps={} "
          "local_ep={} remote_ep={} receive_fps={}",
          remote_id, net_traffic_stats->rtt_ms,
          net_traffic_stats->video_inbound_stats.bitrate,
          net_traffic_stats->video_inbound_stats.loss_rate,
          net_traffic_stats->video_target_delay_ms,
          net_traffic_stats->audio_inbound_stats.bitrate,
          net_traffic_stats->local_endpoint,
          net_traffic_stats->remote_endpoint,
          net_traffic_stats->video_received_fps);
    }
    // Mirror the negotiated decoder into the session observability context.
    // The render path cannot reach this cache after session teardown.
    const char* decoder = net_traffic_stats->video_decoder;
    if (decoder[0] != '\0') {
      props->session_observability_->StoreCodec(
          std::string(decoder,
                      strnlen(decoder,
                              sizeof(net_traffic_stats->video_decoder))));
    }
  }
}
std::string GuiRuntime::BuildHostInformation(bool advertise_trust,
    const std::vector<DisplayResolutionPreference>& preferences,
    bool direct_controller, const std::vector<DisplayResolutionInfo>* resolutions, bool data_only,
    const std::string& for_controller) {
  auto action = MakeHostInformation(GetHostName(), devices_.host_display_list(),
      UserSessionFeaturesAvailable(), CROSSDESK_VERSION, kClientPlatform);
  std::snprintf(action.i.capture_method, sizeof(action.i.capture_method), "%s",
                devices_.CaptureBackendLabel());
  // Both initial and refreshed host info go through this gate. This does not
  // change power or network settings, nor retract addresses already shared.
  if (direct_controller && config_center_ && config_center_->ShareLanWakeMac()) {
    if (const auto mac = lan::GetPrimaryLocalMacAddress();
        mac && config_center_->ShareLanWakeMac()) {
      const std::string formatted = lan::FormatMacAddress(*mac);
      std::memcpy(action.i.mac_address, formatted.c_str(), formatted.size() + 1);
    }
  }
  action.display_resolutions = resolutions ? *resolutions : QueryHostDisplayResolutions();
  const bool owns_capture = !managed_host_frontend_ || direct_controller;
  if (!owns_capture) OmitDisplaySourceCapabilities(action.display_resolutions);
  const bool interactive_desktop_ready =
#ifdef _WIN32
      !unattended_host_ || IsCurrentSessionUserDesktopActive();
#else
      !unattended_host_;
#endif
  if (owns_capture && interactive_desktop_ready) {
    action.i.session_virtual_display_limit = devices_.SessionVirtualLimit();
    action.i.supports_session_virtual_display = action.i.session_virtual_display_limit > 0;
#if defined(_WIN32) || defined(__APPLE__)
    action.i.supports_native_virtual_mode = action.i.supports_session_virtual_display;
#endif
#ifdef __APPLE__
    if (action.i.supports_session_virtual_display) {
      for (const auto& mode : mac_virtual_display_policy::SessionModes({}))
        action.session_virtual_modes.push_back({static_cast<int>(mode.width),
            static_cast<int>(mode.height), static_cast<int>(mode.refresh_rate)});
    }
#endif
  }
#ifdef _WIN32
  if (owns_capture && interactive_desktop_ready && !advertise_trust)
    action.i.trackpad_backend = static_cast<uint8_t>(trackpad::AvailableBackend());
  action.i.supports_super_screen =
      owns_capture && interactive_desktop_ready && devices_.SuperScreenSupported();
#endif
  action.i.supports_display_mode_restore =
      owns_capture && interactive_desktop_ready && !action.display_resolutions.empty();
  if (owns_capture && interactive_desktop_ready && !for_controller.empty() && pad::Available()) {
    std::shared_lock lock(connection_status_mutex_);
    auto row = incoming_sessions_.rows().find(for_controller);
    if (row != incoming_sessions_.rows().end()) action.i.gamepad_ticket = row->second.ticket;
  }
  action.i.supports_microphone_playback = owns_capture && MicrophonePlaybackSupported();
#ifdef _WIN32
  action.i.voice_route = unattended_host_ || !owns_capture ? 3 :
      (MicrophonePlaybackUnavailable() ? 2 : 1);
  action.i.supports_microphone_playback = action.i.voice_route == 1;
#endif
  action.i.microphone_playback_allowed = action.i.supports_microphone_playback &&
      IncomingAssistanceAllowed() && microphone_playback_allowed_.load();
  action.i.true_color_444_ready = owns_capture && HostTrueColorReady();
  action.preferred_display_resolutions = preferences;
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
  action.i.supports_power_actions = true;
#endif
  action.i.supports_video_settings = true;
  action.i.supports_video_codec_status = true;
  action.i.supports_text_input = devices_.SupportsTextInput();
  action.i.supports_deskhub_preview = true;
  action.i.data_only = data_only;
  action.i.supports_deskhub_resolution = true;
  action.i.supports_deskhub_fps15 = true;
  action.i.supports_deskhub_bandwidth = true;
  action.i.supports_high_bitrate = true;
  // Advertise relative-mouse injection only where it is actually implemented:
  // macOS (platform/macos/input/mouse/mouse_controller.cpp:139) and Windows
  // (platform/windows/input/mouse/mouse_controller.cpp move_relative case).
  // Linux has no implementation — its X11/Wayland controllers have no
  // move_relative case and would inject nothing or worse. Before this gate
  // the bit was unconditional, which sent macOS game-mode controllers into
  // sessions whose hosts teleported the cursor or dropped motion.
#if defined(__APPLE__) || defined(_WIN32)
  action.i.supports_relative_mouse = true;
  action.i.supports_shell_file_drag = UserSessionFeaturesAvailable();
#else
  action.i.supports_relative_mouse = false;
#endif
  // Three-state cursor policy exists only where the capture backend has a
  // live capture-cursor switch and a truthful embedded-state query. Absent
  // or false tells controllers to keep their legacy absolute/local behavior.
  action.i.supports_cursor_modes = owns_capture && HostCursorModeCaptureSupported();
#if defined(__APPLE__) || defined(_WIN32)
  action.i.supports_cursor_image = true;
#else
  action.i.supports_cursor_image = false;
#endif
  action.i.supports_high_fps = true;
  // The binary input wire decoder lives in the shared receiver path
  // (peer_data_callbacks.cpp), so every desktop platform accepts it. The
  // pixel-scroll injection half is per-platform: macOS injects continuous
  // pixel deltas natively, Windows/Linux accumulate the same stream into
  // their notch-based APIs without dropping small scrolls.
  action.i.supports_binary_input = true;
  action.i.supports_mouse_side_buttons = true;
  action.i.supports_file_browser = UserSessionFeaturesAvailable();
  action.i.supports_file_pause = action.i.supports_file_browser;
  action.i.supports_lan_file_stream = !unattended_host_ && action.i.supports_file_browser;
#ifndef __OHOS__
  action.i.supports_file_clipboard = UserSessionFeaturesAvailable();
  action.i.file_clipboard_version = action.i.supports_file_clipboard ? 2 : 0;
  // PNG clipboard images are implemented on every desktop platform backend
  // (macOS pasteboard, Windows CF_DIB/WIC, Linux image/png MIME). Legacy
  // peers never advertise this bit and never receive image frames.
  action.i.supports_clipboard_image = UserSessionFeaturesAvailable();
  action.i.supports_clipboard_image_ack = action.i.supports_clipboard_image;
  // Loopback port forwarding is implemented symmetrically (controller client
  // + host endpoint) on every desktop platform. The capability advertises
  // protocol support only — actual forwarding still requires per-connection
  // admission and explicit destination consent.
  action.i.supports_port_forward = UserSessionFeaturesAvailable();
  action.i.supports_settings_sync = SettingsSyncAvailable();
#endif
  // Host speaker mute exists only where a platform backend implements it:
  // macOS through CoreAudio kAudioDevicePropertyMute today. The bit is a
  // capability statement about this host, not about session features, so it
  // deliberately does not follow UserSessionFeaturesAvailable.
  action.i.supports_host_mute = HostAudioMute::Supported();
  action.i.accepts_host_mute_status = advertise_trust;
  for (std::size_t i = 0; i < action.i.display_num; ++i)
    LOG_INFO("Local display [{}:{}]", i + 1, action.i.display_list[i]);
  auto message = action.to_json();
  FreeRemoteAction(action);
  auto information = nlohmann::json::parse(message);
  // Older desktop builds advertise native directory RPC, but their Web
  // control router cannot carry it. Negotiate the Web route independently.
  information["host_info"]["supports_web_file_browser"] = UserSessionFeaturesAvailable();
  if (advertise_trust) information["device_trust_version"] = 1;
  // Advertising is itself the opt-in signal. A disabled or older peer never
  // receives a contact bundle, and the receiver independently checks its own
  // setting before accepting anything.
  if (config_center_ && config_center_->DiscoverPairedShortcuts())
    information[lan::kPairedContactsCapabilityField] =
        lan::kPairedContactsVersion;
  return information.dump();
}

void GuiRuntime::AnnounceHostCapabilities(const std::string& id) {
  // LAN controllers hold key format "lan/<hex>". Only they can use a wake
  // frame on the host's link; cloud controllers receive the same capabilities
  // without the station address.
  const bool direct_controller = id.rfind("lan/", 0) == 0;
  const auto message = BuildHostInformation(false, {}, direct_controller, nullptr, false, id);
  const int ret = SendControllerData(id, message.data(), message.size(), control_data_label_.c_str());
  if (ret != 0) LOG_WARN("Host information send failed, ret={}", ret);
}

}  // namespace crossdesk

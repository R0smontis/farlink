#include "runtime/gui_runtime.h"

#include <shared_mutex>
#include <utility>

#include "platform.h"
#include "rd_log.h"

namespace crossdesk {
void GuiRuntime::InitializeTrustedDevices(const std::filesystem::path& directory) {
  try {
    trusted_devices_ = std::make_unique<TrustedDevices>(
        directory, cache_path_, config_center_ && config_center_->IsTrustedDevicesOnly());
  } catch (const std::exception& error) {
    LOG_ERROR("Cannot load trusted devices: {}", error.what());
    // The independent persisted switch stays enabled on identity/store failure.
  }
  InitializePairedContacts(directory / "paired_contacts.json");
}

bool GuiRuntime::CanConfigureSameAccountControl() const {
  return trusted_devices_ && !unattended_host_ && !managed_host_frontend_;
}

bool GuiRuntime::AllowAccountTrust() const {
  return signal_connected_.load() && account_mesh_current_.load() && CanConfigureSameAccountControl() &&
         config_center_->IsAccountAutoTrustEnabled() && config_center_->AllowSameAccountControl();
}

bool GuiRuntime::IncomingAssistanceAllowed() const {
  return config_center_ && config_center_->IsRemoteAssistAllowed();
}

void GuiRuntime::ApplyIncomingAssistancePolicy() {
  if (lan_) lan_->SetIncomingEnabled(IncomingAssistanceAllowed());
  TickControllerTrust();
}

void GuiRuntime::MarkPasswordlessController(const std::string& id) {
  if (id.empty()) return;
  std::lock_guard lock(controller_trust_mutex_);
  passwordless_controllers_.insert(id);
  if (const auto it = controller_trust_.find(id);
      it != controller_trust_.end() && !it->second.closing) {
    if (!it->second.admission.Allows(true, AllowAccountTrust(),
            it->second.VerifiedSource(trusted_devices_.get()))) {
      it->second.pending = true;
    }
  }
}

bool GuiRuntime::IsPasswordlessController(const std::string& id) {
  std::lock_guard lock(controller_trust_mutex_);
  return passwordless_controllers_.contains(id);
}

bool GuiRuntime::TrustedControllerAllowed(const std::string& id) {
  if (!IncomingAssistanceAllowed()) return false;
#ifdef _WIN32
  if (managed_host_frontend_ && id.rfind("lan/", 0) != 0) {
    std::lock_guard lock(local_host_state_mutex_);
    return mirrored_assistance_.load().value_or(false) && mirrored_controllers_.contains(id);
  }
#endif
  std::lock_guard lock(controller_trust_mutex_);
  const bool required =
      (config_center_ && config_center_->IsTrustedDevicesOnly()) ||
      passwordless_controllers_.contains(id);
  if (!required) return true;
  const auto it = controller_trust_.find(id);
  if (it == controller_trust_.end()) return false;
  auto& state = it->second;
  return !state.pending && !state.closing && !state.invalid &&
         state.admission.Allows(required, AllowAccountTrust(), state.VerifiedSource(trusted_devices_.get())) &&
         (!state.confirmation_required || state.confirmation.IsAdmitted());
}
bool GuiRuntime::BeginControllerTrust(const std::string& id, PeerEventHandler* events, uint64_t transport) {
  if (managed_host_frontend_ && !events->IsDirect()) return TrustedControllerAllowed(id);
  if (!events->IsDirect() && !transport) return false;
  std::lock_guard lock(controller_trust_mutex_);
  const bool required =
      (config_center_ && config_center_->IsTrustedDevicesOnly()) ||
      passwordless_controllers_.contains(id);
  const bool allowed_by_policy = IncomingAssistanceAllowed();
  const auto previous = controller_trust_.find(id);
  // Non-connected statuses clear this state. Duplicate Connected notifications
  // in the same application session must not restart the challenge or timeout.
  if (previous != controller_trust_.end() && previous->second.events == events &&
      previous->second.transport == transport) {
    auto& state = previous->second;
    return allowed_by_policy && !state.pending && !state.closing && !state.invalid &&
           state.admission.Allows(required, AllowAccountTrust(), state.VerifiedSource(trusted_devices_.get())) &&
           (!state.confirmation_required || state.confirmation.IsAdmitted());
  }
  ControllerTrust state;
  state.events = events;
  state.transport = transport;
  state.confirmation_required = config_center_->ConfirmIncomingConnections() &&
      !managed_host_frontend_ && !unattended_host_;
  state.pending = required || !allowed_by_policy || state.confirmation_required;
  if (state.confirmation_required) state.confirmation.Require();
  state.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  try {
    if (!trusted_devices_) {
      state.invalid = true;
      state.failure_reason = "identity_unavailable";
    } else {
      state.nonce = TrustedDevices::Nonce();
    }
  } catch (...) {
    state.invalid = true;
    state.failure_reason = "challenge_generation_failed";
  }
  const bool allowed = !state.pending && !state.invalid;
  controller_trust_[id] = std::move(state);
  return allowed;
}

void GuiRuntime::ForgetControllerTrust(const std::string& id, PeerEventHandler* events) {
  std::lock_guard lock(controller_trust_mutex_);
  const auto it = controller_trust_.find(id);
  if (it != controller_trust_.end() && it->second.events == events) {
    controller_trust_.erase(it);
    passwordless_controllers_.erase(id);
  }
}

void GuiRuntime::SetIncomingConfirmationUi(bool enabled) {
  const bool previous = incoming_confirmation_ui_.exchange(enabled, std::memory_order_acq_rel);
  if (previous && !enabled) TickControllerTrust();
}

void GuiRuntime::SyncIncomingAdmissionPolicy() {
  std::shared_lock lock(remote_sessions_mutex_);
  if (peer_) {
    MiniRtcRequirePeerAdmission(peer_,
        !managed_host_frontend_ && !unattended_host_ &&
        config_center_ && config_center_->ConfirmIncomingConnections());
  }
}

bool GuiRuntime::DecideIncomingConfirmation(const std::string& id, uint64_t ticket, bool allow) {
  {
    std::lock_guard lock(controller_trust_mutex_);
    const auto it = controller_trust_.find(id);
    if (it == controller_trust_.end()) return false;
    auto& state = it->second;
    const bool required = config_center_->IsTrustedDevicesOnly() ||
                          passwordless_controllers_.contains(id);
    if (!state.confirmation_required || !state.pending || state.closing || state.invalid ||
        !incoming_confirmation_ui_.load(std::memory_order_acquire) || !IncomingAssistanceAllowed() ||
        !config_center_->ConfirmIncomingConnections() ||
        !state.admission.Allows(required, AllowAccountTrust(),
                                state.VerifiedSource(trusted_devices_.get())) ||
        !state.confirmation.Decide(ticket, allow, std::chrono::steady_clock::now())) return false;
  }
  TickControllerTrust();
  return true;
}

nlohmann::json GuiRuntime::IncomingConfirmationSnapshot() {
  nlohmann::json requests = nlohmann::json::array();
  std::lock_guard lock(controller_trust_mutex_);
  if (!IncomingAssistanceAllowed() || !config_center_->ConfirmIncomingConnections()) return requests;
  const bool global_trusted_only = config_center_->IsTrustedDevicesOnly();
  const bool allow_account = AllowAccountTrust();
  const auto now = std::chrono::steady_clock::now();
  for (auto& [id, state] : controller_trust_) {
    const bool trusted_only = global_trusted_only || passwordless_controllers_.contains(id);
    if (!state.confirmation_required || !state.pending || state.closing || state.invalid ||
        !state.confirmation.Awaiting(now) ||
        !state.admission.Allows(trusted_only, allow_account, state.VerifiedSource(trusted_devices_.get()))) continue;
    std::string display_name = state.verified ? state.verified->name : "";
    if (display_name.empty() && !state.early_host_info.empty()) {
      const auto info = nlohmann::json::parse(state.early_host_info, nullptr, false);
      if (info.is_object()) {
        const auto host_name = info.find("host_name");
        if (host_name != info.end() && host_name->is_string()) {
          display_name = host_name->get<std::string>();
        }
      }
    }
    if (display_name.empty()) display_name = id;
    requests.push_back({
        {"remote_id", id},
        {"ticket", state.confirmation.ticket()},
        {"display_name", std::move(display_name)},
        {"lan", id.rfind("lan/", 0) == 0},
        {"remaining_seconds", state.confirmation.RemainingSeconds(now)},
    });
  }
  return requests;
}

int GuiRuntime::SendTrustMessage(const std::string& id, const nlohmann::json& message) {
  const auto text = message.dump();
  return WithController(id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
    return PeerSendReliableDataFrameToPeer(peer, text.data(), text.size(),
        control_data_label_.c_str(), wire.data(), wire.size());
  }, false);
}

bool GuiRuntime::HandleDeviceTrustMessage(const std::string& id, PeerEventHandler* events,
                                         const char* data, size_t size) {
  if (!data || size > 4096) return false;
  const auto message = nlohmann::json::parse(data, data + size, nullptr, false);
  if (!message.is_object()) return false;
  const auto type_it = message.find("type");
  if (type_it == message.end()) return false;
  if (*type_it == static_cast<int>(ControlType::host_infomation)) {
    // Advertise through an existing message so disabled restrictions send no
    // unfamiliar protocol messages to legacy clients. Retain only bounded,
    // inert metadata until the connection's proof has been accepted.
    std::lock_guard lock(controller_trust_mutex_);
    const auto it = controller_trust_.find(id);
    if (it != controller_trust_.end() && it->second.events == events) {
      const auto capability = message.find("device_trust_version");
      if (capability != message.end() && *capability == 1) it->second.capable = true;
      if (it->second.pending) {
        it->second.early_host_info.assign(data, size);
        return true;
      }
    }
    return false;
  }
  if (!type_it->is_string()) return false;
  const auto type = type_it->get<std::string>();
  if (type.rfind("device_trust_", 0) != 0) return false;
  if (!trusted_devices_) return true;
  bool verified_now = false;
  try {
    if (type == "device_trust_challenge") {
      const auto props = FindRemoteSession(id);
      if (!props || props->closing_ || props->peer_events_.get() != events ||
          message.at("version") != 1) return true;
      const auto wire = events->WireId(id);
      const auto proof = trusted_devices_->Prove(message.at("nonce"),
          props->local_id_, GetHostName()).dump();
      PeerSendReliableDataFrameToPeer(props->peer_, proof.data(), proof.size(),
          control_data_label_.c_str(), wire.data(), wire.size());
    } else if (type == "device_trust_proof") {
      std::lock_guard lock(controller_trust_mutex_);
      const auto it = controller_trust_.find(id);
      if (it == controller_trust_.end() || it->second.events != events) return true;
      auto& state = it->second;
      if (state.closing || state.invalid || state.verified || std::chrono::steady_clock::now() >= state.deadline)
        return true;
      // Accept once per fresh challenge; malformed/replayed proofs grant nothing.
      TrustedDevices::ProofFailure failure;
      state.verified = TrustedDevices::Verify(message, state.nonce, &failure);
      if (!state.verified) {
        state.invalid = true;
        state.failure_reason = TrustedDevices::ProofFailureReason(failure);
      } else {
        state.identity_privileges = state.VerifiedSource(trusted_devices_.get()) ==
                                    TrustedDevices::Source::Manual;
        verified_now = true;
      }
    } else if (type == "device_trust_rejected") {
      if (const auto props = FindRemoteSession(id);
          props && props->peer_events_.get() == events) {
        std::lock_guard lock(props->remote_version_mutex_);
        const std::string reason = message.value("reason", "");
        props->trust_reject_reason_ = reason;
        // Only an explicit cryptographic or credential mismatch is a
        // rejected credential. A proof timeout, policy rejection or dropped
        // network is transient and must leave auto-reconnect and the stored
        // password intact.
        const bool explicit_mismatch =
            reason == "invalid_proof" || reason == "malformed_proof" ||
            reason == "unsupported_proof_version" ||
            reason == "nonce_mismatch" || reason == "invalid_signature" ||
            reason == "public_key_not_trusted";
        if (explicit_mismatch)
          props->credential_rejected_.store(true, std::memory_order_release);
      }
    }
  } catch (const std::exception&) {
    // Untrusted protocol input never escapes the transport callback.
    return true;
  }
  if (verified_now) {
    // A verified trusted-device identity can unlock persistent port-forward
    // consent AND qualifies the connection for reverse-rule binding (the
    // verified identity IS the operator's selection of this controller).
    // Both re-resolutions happen here, at the moment the proof is accepted —
    // never earlier, because before the verification above the host had no
    // authenticated identity to key on. The trust mutex is already released,
    // so the port-forward lock ordering (port-forward mutex may acquire the
    // trust mutex, never the reverse) is preserved.
    port_forward_.RefreshHostConsent(id);
    port_forward_.RefreshVerifiedReverseBinding(id);
  }
  return true;
}

void GuiRuntime::TickControllerTrust() {
  struct Action {
    std::string id;
    PeerEventHandler* events;
    std::string nonce;
    int kind;
    std::string host_info;
    const char* rejection_reason = nullptr;
    uint64_t transport;
  };
  std::vector<Action> actions;
  const auto now = std::chrono::steady_clock::now();
  const bool global_required = config_center_->IsTrustedDevicesOnly();
  const bool confirm_configured = config_center_->ConfirmIncomingConnections();
  const bool has_confirm_ui = incoming_confirmation_ui_.load(std::memory_order_acquire);
  {
    std::lock_guard lock(controller_trust_mutex_);
    const bool allow_account = AllowAccountTrust();
    const bool assistance_allowed = IncomingAssistanceAllowed();
    for (auto& [id, state] : controller_trust_) {
      if (managed_host_frontend_ && state.events == peer_events_.get()) continue;
      if (state.closing) continue;
      const bool required =
          global_required || passwordless_controllers_.contains(id);
      const auto source = state.VerifiedSource(trusted_devices_.get());
      const bool allowed = state.admission.Allows(required, allow_account, source);
      if (!assistance_allowed ||
          (!allowed && (state.invalid || state.verified || now >= state.deadline))) {
        const char* reason = !assistance_allowed ? "remote_assistance_disabled"
            : state.invalid ? (state.failure_reason ? state.failure_reason : "invalid_proof")
                            : (state.verified ? "public_key_not_trusted" : "proof_timeout");
        state.invalid = true;
        state.closing = true;
        actions.push_back({id, state.events, {}, -1, {}, reason, state.transport});
      } else if (state.pending && allowed) {
        if (state.confirmation_required) {
          const auto status = state.confirmation.Advance(
              confirm_configured, has_confirm_ui, now, next_incoming_confirmation_ticket_);
          if (const char* reject = IncomingConfirmation::Rejection(status)) {
            state.invalid = true;
            state.closing = true;
            actions.push_back({id, state.events, {}, -1, {}, reject, state.transport});
          } else if (IncomingConfirmation::Admitted(status)) {
            state.pending = false;
            actions.push_back({id, state.events, {}, 1, std::exchange(state.early_host_info, {}), nullptr, state.transport});
          }
        } else {
          state.pending = false;
          actions.push_back({id, state.events, {}, 1, std::exchange(state.early_host_info, {}), nullptr, state.transport});
        }
      }
      const bool privileges = source == TrustedDevices::Source::Manual;
      if (!state.closing && state.identity_privileges != privileges) {
        state.identity_privileges = privileges;
        actions.push_back({id, state.events, {}, 2, {}, nullptr, state.transport});
      }
      if ((required || state.capable) && !state.invalid && !state.verified &&
          now < state.deadline && now >= state.next_challenge) {
        state.next_challenge = now + std::chrono::seconds(1);
        actions.push_back({id, state.events, state.nonce, 0, {}, nullptr, state.transport});
      }
    }
  }
  for (const auto& action : actions) {
    const auto events = ControllerEvents(action.id);
    if (!events || events.get() != action.events) continue;
    auto callback = events->EnterCallback();
    if (!callback) continue;
    MiniRtcPeerPtr* transport_peer = nullptr;
    if (!events->IsDirect()) {
      std::shared_lock lock(remote_sessions_mutex_);
      if (!peer_ || peer_events_ != events || !action.transport ||
          MiniRtcGetConnectedPeerInstance(peer_, action.id.c_str()) != action.transport) continue;
      transport_peer = peer_;
    }
    if (action.kind < 0) {
      LOG_WARN("Reject controller; reason={}", action.rejection_reason);
      const nlohmann::json reject_msg{
          {"type", "device_trust_rejected"},
          {"reason", action.rejection_reason ? action.rejection_reason : "rejected"}};
      if (transport_peer) {
        const auto text = reject_msg.dump();
        std::shared_lock lock(remote_sessions_mutex_);
        if (peer_ == transport_peer && peer_events_ == events)
          MiniRtcSendPeerAdmissionData(transport_peer, action.id.c_str(), action.transport,
              text.data(), text.size(), control_data_label_.c_str(), true);
      } else {
        SendTrustMessage(action.id, reject_msg);
      }
      transfers_.Cancel(events.get(), action.id);
      remote_input_.Disconnect(action.id);
      WithdrawMicrophonePlayback(action.id);
      ResetPortForwardSession(action.id);
      if (transport_peer) {
        std::shared_lock lock(remote_sessions_mutex_);
        if (peer_ == transport_peer && peer_events_ == events)
          MiniRtcDisconnectPeerInstance(transport_peer, action.id.c_str(), action.transport);
      } else {
        CloseServerController(action.id);
      }
    } else if (action.kind == 2) {
      port_forward_.RefreshHostConsent(action.id);
      port_forward_.RefreshVerifiedReverseBinding(action.id);
    } else if (action.kind > 0) {
      if (transport_peer) {
        std::shared_lock lock(remote_sessions_mutex_);
        if (peer_ != transport_peer || peer_events_ != events ||
            MiniRtcAdmitPeerInstance(transport_peer, action.id.c_str(), action.transport) != 0)
          continue;
      }
      events->ApplyConnectionStatus(MiniRtcConnectionStatus::MiniRtcConnectionConnected, action.id);
      if (!action.host_info.empty()) {
        const auto wire = events->WireId(action.id);
        PeerEventHandler::OnReceiveDataBuffer(action.host_info.data(), action.host_info.size(),
            wire.data(), wire.size(), control_data_label_.data(), control_data_label_.size(), events.get());
      }
    } else {
      const nlohmann::json message{{"type", "device_trust_challenge"},
          {"version", 1}, {"nonce", action.nonce}};
      if (transport_peer) {
        const auto text = message.dump();
        std::shared_lock lock(remote_sessions_mutex_);
        if (peer_ == transport_peer && peer_events_ == events)
          MiniRtcSendPeerAdmissionData(transport_peer, action.id.c_str(), action.transport,
              text.data(), text.size(), control_data_label_.c_str(), true);
      } else {
        SendTrustMessage(action.id, message);
      }
    }
  }
}

std::optional<TrustedDevices::Device> GuiRuntime::VerifiedController(const std::string& id) {
  std::lock_guard lock(controller_trust_mutex_);
  const auto it = controller_trust_.find(id);
  return it == controller_trust_.end() || it->second.invalid || it->second.closing
      ? std::nullopt : it->second.verified;
}
bool GuiRuntime::TrustController(const std::string& id, const std::string& expected_key) {
  if (!trusted_devices_ || !IsAuthorizedController(id)) return false;
  const auto device = VerifiedController(id);
  if (!device || device->public_key != expected_key) return false;
  return AddTrustedDevice(*device);
}
bool GuiRuntime::AddTrustedDevice(const TrustedDevices::Device& device) {
#ifdef _WIN32
  if (managed_host_frontend_) return SendLocalHostCommand({{"op", "trust_add"},
      {"key", device.public_key}, {"name", device.name}, {"device", device.device_id}});
#endif
  if (!trusted_devices_) return false;
  auto manual = device;
  manual.source = TrustedDevices::Source::Manual;
  try { trusted_devices_->Add(manual); }
  catch (const std::exception& error) { LOG_ERROR("Cannot trust device: {}", error.what()); return false; }
  // Local persistence completes before publishing. A shared-store failure
  // must not leave the in-memory trust list behind its own on-disk state.
  NoteTrustedDevicesChanged();
  return PublishSharedIdentity();
}
bool GuiRuntime::RemoveTrustedDevice(const std::string& public_key) {
#ifdef _WIN32
  if (managed_host_frontend_) return SendLocalHostCommand({{"op", "trust_remove"}, {"key", public_key}});
#endif
  if (!trusted_devices_) return false;
  try { trusted_devices_->Remove(public_key); }
  catch (const std::exception& error) { LOG_ERROR("Cannot remove trusted device: {}", error.what()); return false; }
  RemovePairedContactsIntroducedBy(public_key);
  NoteTrustedDevicesChanged();
  TickControllerTrust();
  return PublishSharedIdentity();
}
}  // namespace crossdesk

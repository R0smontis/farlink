/*
 * Copyright (c) 2026 Farlink Contributors
 */

#include "runtime/account_runtime.h"
#include "display_invite.h"

#include "runtime/gui_runtime.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include "network/lan/wake_on_lan.h"
#include "platform.h"
#include "rd_log.h"

namespace crossdesk {
namespace {

std::string CurrentPlatformLabel() {
#if defined(_WIN32)
  return "windows";
#elif defined(__APPLE__)
  return "macos";
#elif defined(__linux__)
  return "linux";
#else
  return "unknown";
#endif
}

std::string FormatApiErrorMessage(const AccountApiError& err) {
  if (err.totp_required) return "totp_required";
  if (!err.message.empty()) return err.message;
  if (!err.code.empty()) return err.code;
  return "request_failed";
}

bool MatchesAccountServer(const AccountSession& session, const AccountEndpoint& endpoint) {
  return session.server_host == endpoint.host && session.server_port == endpoint.port;
}

bool SameAccountEndpoint(const AccountEndpoint& first, const AccountEndpoint& second) {
  return first.host == second.host && first.port == second.port &&
         first.ca_cert_path == second.ca_cert_path;
}

std::optional<std::chrono::steady_clock::time_point> AccountSyncRetryAt(
    const AccountApiError& error) {
  const bool transport_failure = error.http_status == 0 &&
      error.code == "network_error" && error.message != "invalid_endpoint" &&
      error.message != "response_too_large";
  if (!transport_failure && (error.http_status < 500 || error.http_status >= 600))
    return std::nullopt;
  // Keep a live revocation feed from getting stuck after a transient HTTPS
  // failure, without turning the UI tick into a request loop.
  return std::chrono::steady_clock::now() +
      std::chrono::seconds(std::clamp(error.retry_after, 5, 60));
}

std::optional<AccountApiError> SyncLocalMetadata(const AccountEndpoint& endpoint,
                                                 AccountSession& session,
                                                 const std::string& local_key,
                                                 bool supports_wake_mac) {
  if (local_key.empty() || session.bound_device_id.empty()) return std::nullopt;
  for (auto& device : session.devices) {
    if (device.device_id != session.bound_device_id || device.public_key != local_key) continue;
    // The account binding is authenticated. LAN peer advertising is separately
    // gated by ShareLanWakeMac() in the peer event handler.
    std::string local_device_info = GetLocalDeviceInfoJson();
    if (auto parsed = nlohmann::json::parse(local_device_info, nullptr, false);
        parsed.is_object()) {
#ifdef CROSSDESK_VERSION
      parsed["app_version"] = CROSSDESK_VERSION;
#endif
      local_device_info = parsed.dump();
    }
    const auto patch = AccountDevicePatch::LocalChanges(
        device, GetHostName(), supports_wake_mac ? lan::GetLocalLanWakeMac() : std::string{},
        local_device_info);
    if (!patch.host_name && !patch.wake_mac && !patch.device_info_json) return std::nullopt;
    auto update = AccountSyncClient::UpdateDevice(endpoint, session.access_token,
                                                   device.device_id, patch);
    if (!update.error.Ok()) return std::move(update.error);
    // Keep trust decisions tied to the list revision, never to a metadata PUT.
    if (patch.host_name) device.host_name = std::move(update.device.host_name);
    if (patch.wake_mac) {
      device.wake_mac = std::move(update.device.wake_mac);
      device.wake_mac_inferred = false;
    }
    if (patch.device_info_json) {
      device.device_info_json = std::move(update.device.device_info_json);
    }
    device.updated_at = update.device.updated_at;
    break;
  }
  return std::nullopt;
}

}  // namespace

AccountSnapshot AccountRuntime::Snapshot() const {
  std::lock_guard lock(runtime_.account_state_mutex_);
  const auto& session = runtime_.account_session_;
  return session && session->IsSignedIn() ? session->router_state : AccountSnapshot{};
}

bool AccountRuntime::HasOnlineRouter() const {
  return Snapshot().router_online;
}

AccountApiError AccountRuntime::RefreshCredentials(const AccountEndpoint& endpoint,
                                                   uint64_t generation, AccountSession& session) {
  auto refreshed = AccountSyncClient::Refresh(endpoint, session);
  if (!refreshed.error.Ok()) return std::move(refreshed.error);
  session = std::move(refreshed.session);
  // Rotation invalidates the old refresh token, even when the device list
  // becomes stale or local logout starts while the request is in flight.
  std::lock_guard lock(runtime_.account_state_mutex_);
  auto& current = runtime_.account_session_;
  if (current && generation == runtime_.account_session_generation_) {
    current->access_token = session.access_token;
    current->refresh_token = session.refresh_token;
    current->access_expires_at = session.access_expires_at;
    current->refresh_expires_at = session.refresh_expires_at;
    if (runtime_.account_session_store_) runtime_.account_session_store_->Save(*current);
    if (SameAccountEndpoint(endpoint, runtime_.CurrentAccountEndpoint())) return std::move(refreshed.error);
  } else if (runtime_.account_logout_pending_) {
    runtime_.QueueAccountLogoutLocked(endpoint, session);
  }
  AccountApiError error;
  error.code = "account_session_changed";
  return error;
}

template <class Send, class Apply>
bool AccountRuntime::Perform(Send&& send, Apply&& apply, std::string* error) {
  if (error) error->clear();
  const auto endpoint = runtime_.CurrentAccountEndpoint();
  std::unique_lock lock(runtime_.account_state_mutex_);
  const auto generation = runtime_.account_session_generation_;
  auto& current = runtime_.account_session_;
  // Serialize token rotation with login/sync, without holding state across
  // their network calls. A queued action cannot follow a switch of account.
  while (runtime_.account_busy_.load(std::memory_order_acquire)) {
    lock.unlock();
    runtime_.account_busy_.wait(true, std::memory_order_acquire);
    lock.lock();
  }
  if (!current || !current->IsSignedIn() || generation != runtime_.account_session_generation_ ||
      !MatchesAccountServer(*current, endpoint) || !SameAccountEndpoint(endpoint, runtime_.CurrentAccountEndpoint())) {
    if (error) *error = "account_not_signed_in";
    return false;
  }
  AccountSession credentials;
  credentials.server_host = current->server_host;
  credentials.server_port = current->server_port;
  credentials.username = current->username;
  credentials.bound_device_id = current->bound_device_id;
  credentials.access_token = current->access_token;
  credentials.refresh_token = current->refresh_token;
  runtime_.account_busy_.store(true, std::memory_order_release);
  lock.unlock();

  auto result = send(endpoint, credentials.access_token);
  if (result.error.http_status == 401 && !credentials.refresh_token.empty()) {
    auto refreshed = RefreshCredentials(endpoint, generation, credentials);
    if (refreshed.Ok()) result = send(endpoint, credentials.access_token);
    else result.error = std::move(refreshed);
  }

  lock.lock();
  const bool active = current && generation == runtime_.account_session_generation_ &&
                      SameAccountEndpoint(endpoint, runtime_.CurrentAccountEndpoint());
  if (!active) {
    if (error) *error = "account_session_changed";
  } else if (!result.error.Ok()) {
    if (error) *error = FormatApiErrorMessage(result.error);
    if (result.error.code == "router_offline") current->router_state = {};
    if (result.error.http_status == 401) runtime_.ClearAccountSessionLocked();
    runtime_.SetAccountErrorLocked(result.error);
  } else {
    runtime_.ClearAccountErrorLocked();
    apply(*current, result);
  }
  runtime_.FinishAccountOperation();
  return active && result.error.Ok();
}

bool AccountRuntime::RenameDevice(const std::string& device_id, const std::string& alias,
                                  std::string* error) {
  if (device_id.empty()) {
    if (error) *error = "missing_device_id";
    return false;
  }
  AccountDevicePatch patch;
  patch.alias = TrimAscii(alias);
  return Perform([&](const AccountEndpoint& endpoint, const std::string& token) {
    return AccountSyncClient::UpdateDevice(endpoint, token, device_id, patch);
  }, [&](AccountSession& session, AccountSingleDeviceResult& result) {
    for (auto& device : session.devices) {
      if (device.device_id != device_id || device.public_key != result.device.public_key) continue;
      device.alias = std::move(result.device.alias);
      device.updated_at = result.device.updated_at;
      runtime_.ApplyAccountTrustMeshLocked();
      if (runtime_.account_session_store_) runtime_.account_session_store_->Save(session);
      break;
    }
    runtime_.account_device_feed_.NoteChange();
    runtime_.account_sync_requested_ = true;
  }, error);
}

// Servers before display_invite_v1 forward account changes to online identities.
// Publish only on our own row. Read-modify-write the current metadata, remove
// the transient envelope afterwards, and never send a credential in it.
bool AccountRuntime::PostDisplayInvite(const nlohmann::json& invite) {
  bool sent = false;
  const auto id = invite.at("from").get<std::string>();
  const auto peer = invite.at("to").get<std::string>();
  const auto issued = invite.at("time").get<int64_t>();
  const bool ok = Perform([&](const AccountEndpoint& endpoint, const std::string& token) {
    auto list = AccountSyncClient::ListDevices(endpoint, token);
    if (!list.error.Ok()) return list;
    const AccountDevice* self = nullptr;
    const AccountDevice* target = nullptr;
    for (const auto& d : list.devices) {
      if (!d.auto_trust_enabled) continue;
      if (d.device_id == id && d.public_key == invite.at("from_key").get_ref<const std::string&>()) self = &d;
      if (d.device_id == peer && d.public_key == invite.at("to_key").get_ref<const std::string&>()) target = &d;
    }
    if (!self || !target || !target->online || !runtime_.IncomingAssistanceAllowed() ||
        !runtime_.AllowAccountTrust() || !runtime_.trusted_devices_->Contains(target->public_key, true) ||
        mobile_controller::DisplayInviteNow() > issued + 15) return list;
    auto info = self->device_info_json.empty() ? nlohmann::json::object() :
        nlohmann::json::parse(self->device_info_json, nullptr, false);
    if (!info.is_object()) return list;
    info["display_invite"] = invite;
    AccountDevicePatch patch;
    patch.device_info_json = info.dump();
    if (patch.device_info_json->size() > 4096) return list;
    auto result = AccountSyncClient::UpdateDevice(endpoint, token, id, patch);
    if (!result.error.Ok()) {
      list.error = std::move(result.error);
      return list;
    }
    if (result.device.public_key != self->public_key ||
        result.device.device_info_json != *patch.device_info_json) return list;
    sent = true;
    info.erase("display_invite");
    patch.device_info_json = info.dump();
    // The next normal metadata sync also removes the envelope if interrupted.
    AccountSyncClient::UpdateDevice(endpoint, token, id, patch);
    return list;
  }, [](AccountSession&, AccountDevicesResult&) {}, nullptr);
  return ok && sent;
}

bool AccountRuntime::UpdateDeviceQuickLaunch(const std::string& device_id,
                                             const std::string& quick_launch_json,
                                             std::string* error) {
  if (device_id.empty()) {
    if (error) *error = "missing_device_id";
    return false;
  }
  AccountDevicePatch patch;
  patch.quick_launch_json = quick_launch_json;
  return Perform([&](const AccountEndpoint& endpoint, const std::string& token) {
    return AccountSyncClient::UpdateDevice(endpoint, token, device_id, patch);
  }, [&](AccountSession& session, AccountSingleDeviceResult& result) {
    for (auto& device : session.devices) {
      if (device.device_id != device_id || device.public_key != result.device.public_key) continue;
      device.quick_launch_json = std::move(result.device.quick_launch_json);
      device.updated_at = result.device.updated_at;
      if (runtime_.account_session_store_) runtime_.account_session_store_->Save(session);
      break;
    }
    runtime_.account_device_feed_.NoteChange();
    runtime_.account_sync_requested_ = true;
  }, error);
}

bool AccountRuntime::WakeDeviceViaRouter(const std::string& mac, const std::string& device_id,
                                         std::string* out_router_name, std::string* error) {
  if (out_router_name) out_router_name->clear();
  std::string address;
  if (!mac.empty()) {
    const auto parsed = lan::ParseMacAddress(mac);
    if (!parsed || ((*parsed)[0] & 1)) {
      if (error) *error = "invalid_mac";
      return false;
    }
    address = lan::FormatMacAddress(*parsed);
  }
  return Perform([&](const AccountEndpoint& endpoint, const std::string& token) {
    return AccountSyncClient::WakeDeviceViaRouter(endpoint, token, address, device_id);
  }, [&](AccountSession& session, AccountRouterWakeResult& result) {
    if (out_router_name) *out_router_name = std::move(result.router_name);
    if (!session.router_state.router_online) session.router_state = {true, 1};
  }, error);
}

void GuiRuntime::SetServerCapabilities(const ServerCapabilities& caps) {
  std::lock_guard lock(server_capabilities_mutex_);
  server_capabilities_ = caps;
  account_ui_dirty_.store(true, std::memory_order_release);
}

ServerCapabilities GuiRuntime::GetServerCapabilities() const {
  std::lock_guard lock(server_capabilities_mutex_);
  return server_capabilities_;
}

void GuiRuntime::ClearAccountErrorLocked() {
  account_last_error_.clear();
  account_error_code_.clear();
  account_tls_error_ = false;
}

void GuiRuntime::SetAccountErrorLocked(const AccountApiError& error) {
  account_last_error_ = FormatApiErrorMessage(error);
  account_error_code_ = error.code;
  account_tls_error_ = error.is_tls_error;
}

AccountEndpoint GuiRuntime::CurrentAccountEndpoint() const {
  if (!config_center_) return {};
  auto [host, port, cert] = config_center_->GetActiveSignalEndpoint();
  AccountEndpoint endpoint{std::move(host), port, std::move(cert)};
  endpoint.bypass_tunnels = config_center_->GetNetworkProxy().BypassTunnels();
  return endpoint;
}

void GuiRuntime::PushAccountTask(std::future<void> task) {
  std::lock_guard lock(account_tasks_mutex_);
  account_tasks_.push_back(std::move(task));
}

void GuiRuntime::DrainAccountTasks() {
  std::vector<std::future<void>> tasks;
  {
    std::lock_guard lock(account_tasks_mutex_);
    tasks.swap(account_tasks_);
  }
  for (auto& f : tasks) {
    if (f.valid()) f.wait();
  }
}

void GuiRuntime::LoadAccountSession() {
  if (!path_manager_) return;
  const std::filesystem::path dir = path_manager_->GetConfigPath();
  if (dir.empty()) return;
  account_session_store_ = std::make_unique<AccountSessionStore>(dir);
  std::string load_error;
  auto loaded = account_session_store_->Load(&load_error);
  if (!load_error.empty()) {
    LOG_WARN("Failed to load account session store: {}", load_error);
  }
  const auto endpoint = CurrentAccountEndpoint();
  {
    std::lock_guard lock(account_state_mutex_);
    if (loaded && MatchesAccountServer(*loaded, endpoint))
      account_session_ = std::move(loaded);
    ApplyAccountTrustMeshLocked();
  }
  account_ui_dirty_.store(true, std::memory_order_release);
  if (IsAccountSignedIn()) {
    StartAccountSync();
  }
}

void GuiRuntime::ApplyAccountTrustMeshLocked() {
  const bool eligible = CanConfigureSameAccountControl() && account_device_feed_.Verified() &&
      account_session_ && account_session_->IsSignedIn() &&
      config_center_->IsAccountAutoTrustEnabled() &&
      HasAccountBinding(*account_session_, trusted_devices_->PublicKey());
  if (!eligible) account_mesh_current_.store(false);
  if (!trusted_devices_) return;
  std::vector<TrustedDevices::Device> peers;
  if (eligible) {
    peers.reserve(account_session_->devices.size());
    for (const auto& device : account_session_->devices) {
      if (!device.auto_trust_enabled || device.public_key == trusted_devices_->PublicKey())
        continue;
      peers.push_back({device.public_key, device.DisplayName(), device.device_id,
                       TrustedDevices::Source::Account});
    }
  }
  bool changed = false;
  {
    // Publish the trust snapshot and its freshness as one admission decision.
    std::lock_guard lock(controller_trust_mutex_);
    try {
      changed = trusted_devices_->ReconcileAccountDevices(peers);
      account_mesh_current_.store(eligible);
    } catch (const std::exception& e) {
      account_mesh_current_.store(false);
      LOG_ERROR("Failed to reconcile account trust mesh: {}", e.what());
    }
  }
  if (changed) NoteTrustedDevicesChanged();
}

void GuiRuntime::AccountSignalChanged(bool connected, const PeerEventHandler* source) {
  if (!CanConfigureSameAccountControl()) return;
  std::lock_guard lock(account_state_mutex_);
  if ((source && !source->IsActive()) || !account_device_feed_.SetSubscribed(connected)) return;
  control_activity_events_.clear();
  control_end_requests_.clear();
  account_sync_retry_at_.reset();
  account_mesh_current_.store(false);
  if (account_session_ && account_session_->IsSignedIn()) {
    if (connected) account_sync_requested_ = true;
    account_ui_dirty_.store(true, std::memory_order_release);
  }
}

void GuiRuntime::ReceiveAccountServerEvent(const AccountServerEvent& event,
                                           const PeerEventHandler& source) {
  std::lock_guard lock(account_state_mutex_);
  if (source.IsActive() && account_device_feed_.Subscribed()) ApplyAccountServerEventLocked(event);
}

void GuiRuntime::ApplyAccountServerEventLocked(const AccountServerEvent& event) {
  account_device_feed_.NoteChange();
  if (!account_session_ || !account_session_->IsSignedIn()) return;
  if (event.kind == AccountServerEvent::Kind::DeviceRevoked &&
      ((!event.public_key.empty() && trusted_devices_ && event.public_key == trusted_devices_->PublicKey()) ||
       (!event.device_id.empty() && event.device_id == account_session_->bound_device_id))) {
    ClearAccountSessionLocked();
    account_last_error_ = "device_revoked";
    account_error_code_ = "device_revoked";
  } else {
    if (WithdrawAccountGrant(account_session_->devices, event)) {
      ApplyAccountTrustMeshLocked();
      if (account_session_store_) account_session_store_->Save(*account_session_);
    }
    if (event.kind == AccountServerEvent::Kind::DeviceJoined) {
      account_notification_ = AccountNotification{event.device_id, event.public_key,
          event.device.DisplayName(), {}, true};
    } else if (event.kind == AccountServerEvent::Kind::DeviceRevoked &&
               account_notification_ && account_notification_->device_id == event.device_id) {
      account_notification_.reset();
    }
    account_sync_requested_ = true;
  }
  need_to_send_recent_connections_.store(true, std::memory_order_release);
  account_ui_dirty_.store(true, std::memory_order_release);
}

bool GuiRuntime::HandleAccountEvents() {
  // Prune finished background tasks without holding the mutex across destruction.
  std::vector<std::future<void>> finished;
  {
    std::lock_guard lock(account_tasks_mutex_);
    for (auto it = account_tasks_.begin(); it != account_tasks_.end();) {
      if (!it->valid() ||
          it->wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        finished.push_back(std::move(*it));
        it = account_tasks_.erase(it);
      } else {
        ++it;
      }
    }
  }
  const bool dirty = account_ui_dirty_.exchange(false, std::memory_order_acq_rel);
  bool sync = false;
  {
    std::lock_guard lock(account_state_mutex_);
    if (account_sync_retry_at_ && account_device_feed_.Subscribed() &&
        *account_sync_retry_at_ <= std::chrono::steady_clock::now()) {
      account_sync_requested_ = true;
    }
    sync = account_sync_requested_ && !account_busy_.load(std::memory_order_acquire);
  }
  if (sync) StartAccountSync();
  return dirty;
}

// Caller holds account_state_mutex_. The permission drops before any disk I/O.
void GuiRuntime::ClearAccountSessionLocked() {
  control_activity_events_.clear();
  control_end_requests_.clear();
  account_mesh_current_.store(false);
  account_device_feed_.Invalidate();
  ++account_session_generation_;
  account_sync_requested_ = false;
  account_sync_retry_at_.reset();
  account_session_.reset();
  account_notification_.reset();
  account_totp_required_ = false;
  ClearAccountErrorLocked();
  ApplyAccountTrustMeshLocked();
  if (account_session_store_ && !account_session_store_->Clear())
    LOG_ERROR("Cannot clear the local account session");
}

void GuiRuntime::AccountEndpointChanged() {
  const auto endpoint = CurrentAccountEndpoint();
  {
    std::lock_guard lock(account_state_mutex_);
    if (account_session_ && !MatchesAccountServer(*account_session_, endpoint))
      ClearAccountSessionLocked();
    ClearAccountErrorLocked();
  }
  account_ui_dirty_.store(true, std::memory_order_release);
  TickControllerTrust();
}

void GuiRuntime::StartAccountLogin(const std::string& username,
                                   const std::string& password,
                                   const std::string& totp_code) {
  const AccountEndpoint ep = CurrentAccountEndpoint();
  const std::string device_id = client_id_;
  const std::string pub_key = trusted_devices_ ? trusted_devices_->PublicKey() : "";
  const std::string host_name = GetHostName();
  const std::string platform = CurrentPlatformLabel();
  const bool auto_trust = CanConfigureSameAccountControl() && config_center_->IsAccountAutoTrustEnabled();
  uint64_t generation;

  {
    std::lock_guard lock(account_state_mutex_);
    if (account_logout_pending_ || account_busy_.exchange(true, std::memory_order_acq_rel)) return;
    generation = account_session_generation_;
    ClearAccountErrorLocked();
    account_totp_required_ = false;
  }

  PushAccountTask(std::async(std::launch::async, [this, ep, username, password,
      totp_code, device_id, pub_key, host_name, platform, auto_trust, generation]() {
    AccountLoginParams params;
    params.username = username;
    params.password = password;
    params.totp_code = totp_code;
    params.device_id = device_id;
    params.public_key = pub_key;
    params.host_name = host_name;
    params.wake_mac = lan::GetLocalLanWakeMac();
    params.platform = platform;
    params.auto_trust_enabled = auto_trust;
    if (trusted_devices_) {
      params.sign_transcript = [this](std::string_view transcript) {
        return trusted_devices_->Sign(transcript);
      };
    }

    auto res = AccountSyncClient::Login(ep, params);
    CompleteAccountLogin(ep, generation, std::move(res));
    FinishAccountOperation();
  }));
}

void GuiRuntime::StartAccountRegister(const std::string& invite_code,
                                      const std::string& username,
                                      const std::string& password) {
  const AccountEndpoint ep = CurrentAccountEndpoint();
  const std::string device_id = client_id_;
  const std::string pub_key = trusted_devices_ ? trusted_devices_->PublicKey() : "";
  const std::string host_name = GetHostName();
  const std::string platform = CurrentPlatformLabel();
  const bool auto_trust = CanConfigureSameAccountControl() && config_center_->IsAccountAutoTrustEnabled();
  uint64_t generation;
  {
    std::lock_guard lock(account_state_mutex_);
    if (account_logout_pending_ || account_busy_.exchange(true, std::memory_order_acq_rel)) return;
    generation = account_session_generation_;
    ClearAccountErrorLocked();
    account_totp_required_ = false;
  }
  PushAccountTask(std::async(std::launch::async, [this, ep, invite_code, username,
      password, device_id, pub_key, host_name, platform, auto_trust, generation]() {
    const auto err = AccountSyncClient::Register(ep, invite_code, username, password);
    if (!err.Ok()) {
      {
        std::lock_guard lock(account_state_mutex_);
        if (generation == account_session_generation_ &&
            SameAccountEndpoint(ep, CurrentAccountEndpoint())) SetAccountErrorLocked(err);
      }
      FinishAccountOperation();
      return;
    }

    AccountLoginParams params;
    params.username = username;
    params.password = password;
    params.device_id = device_id;
    params.public_key = pub_key;
    params.host_name = host_name;
    params.wake_mac = lan::GetLocalLanWakeMac();
    params.platform = platform;
    params.auto_trust_enabled = auto_trust;
    if (trusted_devices_) {
      params.sign_transcript = [this](std::string_view transcript) {
        return trusted_devices_->Sign(transcript);
      };
    }
    auto res = AccountSyncClient::Login(ep, params);
    CompleteAccountLogin(ep, generation, std::move(res));
    FinishAccountOperation();
  }));
}

void GuiRuntime::CompleteAccountLogin(const AccountEndpoint& endpoint, uint64_t generation,
                                      AccountSessionResult result) {
  uint64_t roster_revision;
  {
    std::lock_guard lock(account_state_mutex_);
    if (generation != account_session_generation_) {
      if (account_logout_pending_) QueueAccountLogoutLocked(endpoint, result.session);
      return;
    }
    roster_revision = account_device_feed_.Revision();
  }
  bool verified_devices = false;
  std::optional<AccountApiError> followup_error;
  if (result.error.Ok() && result.session.IsSignedIn()) {
    auto devices = AccountSyncClient::ListDevices(endpoint, result.session.access_token);
    verified_devices = devices.error.Ok();
    if (verified_devices) {
      result.session.devices = std::move(devices.devices);
      result.session.router_state = devices.router_state;
      result.session.control_policy = devices.control_policy;
    } else {
      followup_error = std::move(devices.error);
    }
    auto groups = AccountSyncClient::ListGroups(endpoint, result.session.access_token);
    if (groups.error.Ok()) result.session.groups = std::move(groups.groups);
    else if (!followup_error) followup_error = std::move(groups.error);
  }
  std::lock_guard lock(account_state_mutex_);
  const auto current = CurrentAccountEndpoint();
  if (generation != account_session_generation_) {
    if (account_logout_pending_) QueueAccountLogoutLocked(endpoint, result.session);
    return;
  }
  if (endpoint.host != current.host ||
      endpoint.port != current.port || endpoint.ca_cert_path != current.ca_cert_path) return;
  if (!result.error.Ok() || !result.session.IsSignedIn()) {
    account_totp_required_ = result.error.totp_required;
    SetAccountErrorLocked(result.error);
    return;
  }
  account_mesh_current_.store(false);
  account_sync_requested_ = roster_revision != account_device_feed_.Revision() && account_device_feed_.Subscribed();
  account_sync_retry_at_.reset();
  if (!verified_devices && followup_error && !account_sync_requested_ &&
      account_device_feed_.Subscribed()) {
    account_sync_retry_at_ = AccountSyncRetryAt(*followup_error);
  }
  account_device_feed_.ReplaceList(roster_revision, verified_devices);
  ++account_session_generation_;
  account_session_ = std::move(result.session);
  if (followup_error) SetAccountErrorLocked(*followup_error);
  else ClearAccountErrorLocked();
  account_totp_required_ = false;
  ApplyAccountTrustMeshLocked();
  if (account_session_store_) account_session_store_->Save(*account_session_);
  need_to_send_recent_connections_.store(true, std::memory_order_release);
}

AccountControlPolicy GuiRuntime::ControlPolicy() const {
  std::lock_guard lock(account_state_mutex_);
  if (!account_session_ || !account_session_->IsSignedIn()) return {};
  return account_session_->control_policy;
}

bool GuiRuntime::StartControlPolicyUpdate(AccountControlPolicy change) {
  const auto endpoint = CurrentAccountEndpoint();
  AccountSession snapshot;
  uint64_t generation;
  {
    std::lock_guard lock(account_state_mutex_);
    if (!account_session_ || !account_session_->IsSignedIn() ||
        !MatchesAccountServer(*account_session_, endpoint) ||
        change.revision < 0 || change.revision != account_session_->control_policy.revision ||
        account_busy_.exchange(true, std::memory_order_acq_rel)) return false;
    generation = account_session_generation_;
    snapshot = *account_session_;
    ClearAccountErrorLocked();
  }
  PushAccountTask(std::async(std::launch::async,
      [this, endpoint, generation, snapshot = std::move(snapshot), change]() mutable {
    const auto save = [&] {
      return AccountSyncClient::UpdateControlPolicy(endpoint, snapshot.access_token, change);
    };
    auto error = save();
    if (error.http_status == 401 && !snapshot.refresh_token.empty()) {
      error = AccountRuntime(*this).RefreshCredentials(endpoint, generation, snapshot);
      if (error.Ok()) error = save();
    }
    std::lock_guard lock(account_state_mutex_);
    if (account_session_ && generation == account_session_generation_ &&
        SameAccountEndpoint(endpoint, CurrentAccountEndpoint())) {
      if (error.Ok()) {
        account_session_->control_policy = {change.allow_multi_control, change.revision + 1};
        if (account_session_store_) account_session_store_->Save(*account_session_);
        ClearAccountErrorLocked();
      } else {
        if (error.http_status == 401) ClearAccountSessionLocked();
        if (error.http_status == 409) account_sync_requested_ = true;
        SetAccountErrorLocked(error);
      }
    }
    FinishAccountOperation();
  }));
  return true;
}

void GuiRuntime::StartAccountSync() {
  const AccountEndpoint ep = CurrentAccountEndpoint();
  AccountSession snapshot;
  uint64_t revision, generation;
  {
    std::lock_guard lock(account_state_mutex_);
    if (!account_session_ || !account_session_->IsSignedIn() ||
        !MatchesAccountServer(*account_session_, ep)) {
      account_sync_requested_ = false;
      account_sync_retry_at_.reset();
      return;
    }
    if (account_busy_.exchange(true, std::memory_order_acq_rel)) {
      account_sync_requested_ = true;
      return;
    }
    account_sync_requested_ = false;
    account_sync_retry_at_.reset();
    ClearAccountErrorLocked();
    snapshot = *account_session_;
    revision = account_device_feed_.Revision();
    generation = account_session_generation_;
  }

  PushAccountTask(std::async(std::launch::async, [this, ep, revision, generation, snapshot = std::move(snapshot)]() mutable {
    auto devs = AccountSyncClient::ListDevices(ep, snapshot.access_token);
    if (devs.error.http_status == 401 && !snapshot.refresh_token.empty()) {
      auto refreshed = AccountRuntime(*this).RefreshCredentials(ep, generation, snapshot);
      if (refreshed.Ok()) devs = AccountSyncClient::ListDevices(ep, snapshot.access_token);
      else devs.error = std::move(refreshed);
    }
    if (devs.error.Ok()) {
      snapshot.devices = std::move(devs.devices);
      snapshot.router_state = devs.router_state;
      snapshot.control_policy = devs.control_policy;
      std::optional<AccountApiError> metadata_error;
      if (trusted_devices_) {
        metadata_error = SyncLocalMetadata(ep, snapshot, trusted_devices_->PublicKey(),
                                           devs.supports_wake_mac);
      }
      auto grps = AccountSyncClient::ListGroups(ep, snapshot.access_token);
      if (grps.error.Ok()) snapshot.groups = std::move(grps.groups);
      std::lock_guard lock(account_state_mutex_);
      const auto current = CurrentAccountEndpoint();
      if (generation == account_session_generation_ &&
          revision == account_device_feed_.Revision() && MatchesAccountServer(snapshot, current) &&
          ep.ca_cert_path == current.ca_cert_path) {
        account_session_ = std::move(snapshot);
        account_sync_retry_at_.reset();
        account_device_feed_.ReplaceList(revision, true);
        if (metadata_error) SetAccountErrorLocked(*metadata_error);
        else if (!grps.error.Ok()) SetAccountErrorLocked(grps.error);
        else ClearAccountErrorLocked();
        ApplyAccountTrustMeshLocked();
        if (account_session_store_) account_session_store_->Save(*account_session_);
        need_to_send_recent_connections_.store(true, std::memory_order_release);
      }
    } else if (devs.error.http_status == 401) {
      LOG_WARN("Account sync rejected with HTTP 401; session expired");
      std::lock_guard lock(account_state_mutex_);
      if (generation == account_session_generation_ && SameAccountEndpoint(ep, CurrentAccountEndpoint())) {
        ClearAccountSessionLocked();
        SetAccountErrorLocked(devs.error);
        account_last_error_ = "session_expired";
      }
    } else {
      LOG_WARN("Account sync failed (http={}, code={}): {}",
               devs.error.http_status, devs.error.code, devs.error.message);
      std::lock_guard lock(account_state_mutex_);
      if (generation == account_session_generation_ && revision == account_device_feed_.Revision() &&
          SameAccountEndpoint(ep, CurrentAccountEndpoint())) {
        account_device_feed_.Invalidate();
        if (!account_sync_requested_ && account_device_feed_.Subscribed()) {
          account_sync_retry_at_ = AccountSyncRetryAt(devs.error);
        }
        SetAccountErrorLocked(devs.error);
        ApplyAccountTrustMeshLocked();
      }
    }
    FinishAccountOperation();
  }));
}

void GuiRuntime::FinishAccountOperation() {
  account_busy_.store(false, std::memory_order_release);
  account_busy_.notify_all();
  account_ui_dirty_.store(true, std::memory_order_release);
}

// A login or refresh already in flight can rotate the credentials after local logout.
void GuiRuntime::QueueAccountLogoutLocked(const AccountEndpoint& endpoint, AccountSession& session) {
  if (!session.IsSignedIn() || !MatchesAccountServer(session, endpoint)) return;
  auto it = std::find_if(account_logouts_.begin(), account_logouts_.end(), [&](const auto& item) {
    return item.first.host == endpoint.host && item.first.port == endpoint.port &&
           item.first.ca_cert_path == endpoint.ca_cert_path && item.second.username == session.username &&
           item.second.bound_device_id == session.bound_device_id;
  });
  auto& credentials = it == account_logouts_.end()
      ? account_logouts_.emplace_back(endpoint, AccountSession{}).second : it->second;
  credentials.username = std::move(session.username);
  credentials.bound_device_id = std::move(session.bound_device_id);
  credentials.access_token = std::move(session.access_token);
  credentials.refresh_token = std::move(session.refresh_token);
}

void GuiRuntime::StartAccountLogout() {
  const auto endpoint = CurrentAccountEndpoint();
  {
    std::lock_guard lock(account_state_mutex_);
    if (account_logout_pending_) return;
    account_logout_pending_ = true;
    if (account_session_) QueueAccountLogoutLocked(endpoint, *account_session_);
    ClearAccountSessionLocked();
  }
  TickControllerTrust();
  account_ui_dirty_.store(true, std::memory_order_release);
  PushAccountTask(std::async(std::launch::async, [this] {
    account_busy_.wait(true, std::memory_order_acquire);
    decltype(account_logouts_) requests;
    {
      std::lock_guard lock(account_state_mutex_);
      requests.swap(account_logouts_);
    }
    std::optional<AccountApiError> failure;
    for (const auto& [origin, credentials] : requests) {
      auto error = AccountSyncClient::Logout(origin, credentials);
      if (!error.Ok()) failure = std::move(error);
    }
    std::lock_guard lock(account_state_mutex_);
    if (failure) SetAccountErrorLocked(*failure);
    else ClearAccountErrorLocked();
    account_logout_pending_ = false;
    account_ui_dirty_.store(true, std::memory_order_release);
  }));
}

void GuiRuntime::StartAccountRevokeDevice(const std::string& device_id) {
  if (device_id.empty()) return;
  const auto ep = CurrentAccountEndpoint();
  std::string token;
  std::string target_pub;
  uint64_t generation;
  {
    std::lock_guard lock(account_state_mutex_);
    if (!account_session_ || !account_session_->IsSignedIn() ||
        !MatchesAccountServer(*account_session_, ep)) return;
    ClearAccountErrorLocked();
    token = account_session_->access_token;
    generation = account_session_generation_;
    for (const auto& d : account_session_->devices) {
      if (d.device_id == device_id) {
        target_pub = d.public_key;
        break;
      }
    }
  }
  PushAccountTask(std::async(std::launch::async,
      [this, ep, token, device_id, target_pub, generation]() {
    const auto err = AccountSyncClient::RevokeDevice(ep, token, device_id);
    if (err.Ok()) {
      AccountServerEvent synthetic;
      synthetic.kind = AccountServerEvent::Kind::DeviceRevoked;
      synthetic.device_id = device_id;
      synthetic.public_key = target_pub;
      synthetic.reason = "revoked";
      std::lock_guard lock(account_state_mutex_);
      if (!account_session_ || account_session_generation_ != generation) return;
      ClearAccountErrorLocked();
      ApplyAccountServerEventLocked(synthetic);
    } else {
      std::lock_guard lock(account_state_mutex_);
      if (account_session_generation_ != generation || !SameAccountEndpoint(ep, CurrentAccountEndpoint())) return;
      SetAccountErrorLocked(err);
      account_ui_dirty_.store(true, std::memory_order_release);
    }
  }));
}

void GuiRuntime::StartAccountSetHostAutoTrust(bool enabled) {
  if (config_center_->SetAccountAutoTrustEnabled(enabled) != 0) {
    std::lock_guard lock(account_state_mutex_);
    ClearAccountErrorLocked();
    account_last_error_ = "account_trust_setting_save_failed";
    account_error_code_ = "account_trust_setting_save_failed";
    account_ui_dirty_.store(true, std::memory_order_release);
    return;
  }
  const auto ep = CurrentAccountEndpoint();
  std::string token;
  std::string bound_id;
  uint64_t generation;
  {
    std::lock_guard lock(account_state_mutex_);
    generation = account_session_generation_;
    ClearAccountErrorLocked();
    if (account_session_ && account_session_->IsSignedIn() &&
        MatchesAccountServer(*account_session_, ep)) {
      token = account_session_->access_token;
      bound_id = account_session_->bound_device_id;
    }
    ApplyAccountTrustMeshLocked();
  }
  TickControllerTrust();
  account_ui_dirty_.store(true, std::memory_order_release);

  if (!token.empty() && !bound_id.empty()) {
    PushAccountTask(std::async(std::launch::async, [this, ep, token, bound_id, enabled, generation]() {
      AccountDevicePatch patch;
      patch.auto_trust_enabled = enabled;
      const auto updated = AccountSyncClient::UpdateDevice(ep, token, bound_id, patch);
      std::lock_guard lock(account_state_mutex_);
      if (!account_session_ || account_session_generation_ != generation) return;
      if (updated.error.Ok()) {
        ClearAccountErrorLocked();
        account_device_feed_.NoteChange();
        account_sync_requested_ = true;
      } else if (SameAccountEndpoint(ep, CurrentAccountEndpoint())) {
        SetAccountErrorLocked(updated.error);
        account_ui_dirty_.store(true, std::memory_order_release);
      }
    }));
  }
}

void GuiRuntime::StartAccountCreateGroup(const std::string& name) {
  if (name.empty()) return;
  const auto ep = CurrentAccountEndpoint();
  uint64_t generation;
  std::string token;
  {
    std::lock_guard lock(account_state_mutex_);
    if (!account_session_ || !account_session_->IsSignedIn() || !MatchesAccountServer(*account_session_, ep)) return;
    generation = account_session_generation_;
    ClearAccountErrorLocked();
    token = account_session_->access_token;
  }
  PushAccountTask(std::async(std::launch::async, [this, ep, token, name, generation]() {
    auto res = AccountSyncClient::CreateGroup(ep, token, name, 0);
    if (res.error.Ok() && !res.group.id.empty()) {
      std::lock_guard lock(account_state_mutex_);
      if (account_session_ && generation == account_session_generation_) {
        ClearAccountErrorLocked();
        account_session_->groups.push_back(std::move(res.group));
        if (account_session_store_) {
          account_session_store_->Save(*account_session_);
        }
      }
      account_ui_dirty_.store(true, std::memory_order_release);
    } else if (!res.error.Ok()) {
      std::lock_guard lock(account_state_mutex_);
      if (generation == account_session_generation_ && SameAccountEndpoint(ep, CurrentAccountEndpoint())) {
        SetAccountErrorLocked(res.error);
        account_ui_dirty_.store(true, std::memory_order_release);
      }
    }
  }));
}

void GuiRuntime::StartAccountDeleteGroup(const std::string& group_id) {
  if (group_id.empty()) return;
  const auto ep = CurrentAccountEndpoint();
  uint64_t generation;
  std::string token;
  {
    std::lock_guard lock(account_state_mutex_);
    if (!account_session_ || !account_session_->IsSignedIn() || !MatchesAccountServer(*account_session_, ep)) return;
    generation = account_session_generation_;
    ClearAccountErrorLocked();
    token = account_session_->access_token;
  }
  PushAccountTask(std::async(std::launch::async,
      [this, ep, token, group_id, generation]() {
    const auto err = AccountSyncClient::DeleteGroup(ep, token, group_id);
    if (err.Ok()) {
      std::lock_guard lock(account_state_mutex_);
      if (account_session_ && generation == account_session_generation_) {
        ClearAccountErrorLocked();
        auto& gs = account_session_->groups;
        gs.erase(std::remove_if(gs.begin(), gs.end(),
                                [&](const AccountGroup& g) { return g.id == group_id; }),
                 gs.end());
        if (account_session_store_) {
          account_session_store_->Save(*account_session_);
        }
      }
      account_ui_dirty_.store(true, std::memory_order_release);
    } else {
      std::lock_guard lock(account_state_mutex_);
      if (generation == account_session_generation_ && SameAccountEndpoint(ep, CurrentAccountEndpoint())) {
        SetAccountErrorLocked(err);
        account_ui_dirty_.store(true, std::memory_order_release);
      }
    }
  }));
}

void GuiRuntime::DismissAccountNotification() {
  std::lock_guard lock(account_state_mutex_);
  account_notification_.reset();
  account_ui_dirty_.store(true, std::memory_order_release);
}

bool GuiRuntime::IsAccountSignedIn() const {
  std::lock_guard lock(account_state_mutex_);
  return account_session_ && account_session_->IsSignedIn();
}

bool GuiRuntime::IsAccountBusy() const {
  std::lock_guard lock(account_state_mutex_);
  return account_logout_pending_ || account_busy_.load(std::memory_order_acquire);
}

std::string GuiRuntime::AccountUsername() const {
  std::lock_guard lock(account_state_mutex_);
  return account_session_ ? account_session_->username : std::string{};
}

std::string GuiRuntime::AccountError() const {
  std::lock_guard lock(account_state_mutex_);
  return account_last_error_;
}

std::string GuiRuntime::AccountErrorCode() const {
  std::lock_guard lock(account_state_mutex_);
  return account_error_code_;
}

bool GuiRuntime::AccountTlsError() const {
  std::lock_guard lock(account_state_mutex_);
  return account_tls_error_;
}

bool GuiRuntime::AccountTotpRequired() const {
  std::lock_guard lock(account_state_mutex_);
  return account_totp_required_;
}

std::vector<AccountDevice> GuiRuntime::AccountSyncedDevices() const {
  std::lock_guard lock(account_state_mutex_);
  return account_session_ ? account_session_->devices : std::vector<AccountDevice>{};
}

std::vector<AccountGroup> GuiRuntime::AccountSyncedGroups() const {
  std::lock_guard lock(account_state_mutex_);
  return account_session_ ? account_session_->groups : std::vector<AccountGroup>{};
}

std::optional<AccountNotification> GuiRuntime::ActiveAccountNotification() const {
  std::lock_guard lock(account_state_mutex_);
  return account_notification_;
}

}  // namespace crossdesk

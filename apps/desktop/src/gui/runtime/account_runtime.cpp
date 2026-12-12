/*
 * Copyright (c) 2026 Farlink Contributors
 */

#include "runtime/gui_runtime.h"

#include <algorithm>
#include <chrono>
#include <utility>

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

}  // namespace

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
  return {std::move(host), port, std::move(cert)};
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
    if (verified_devices) result.session.devices = std::move(devices.devices);
    else followup_error = std::move(devices.error);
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
      auto refreshed = AccountSyncClient::Refresh(ep, snapshot);
      if (refreshed.error.Ok()) {
        snapshot = std::move(refreshed.session);
        // Rotation invalidates the old refresh token, even if a pending
        // revocation or reconnect makes this request's device list stale.
        {
          std::lock_guard lock(account_state_mutex_);
          if (account_session_ && generation == account_session_generation_) {
            account_session_->access_token = snapshot.access_token;
            account_session_->refresh_token = snapshot.refresh_token;
            account_session_->access_expires_at = snapshot.access_expires_at;
            account_session_->refresh_expires_at = snapshot.refresh_expires_at;
            if (account_session_store_) account_session_store_->Save(*account_session_);
          } else if (account_logout_pending_) {
            QueueAccountLogoutLocked(ep, snapshot);
            FinishAccountOperation();
            return;
          }
        }
        devs = AccountSyncClient::ListDevices(ep, snapshot.access_token);
      } else {
        devs.error = std::move(refreshed.error);
      }
    }
    if (devs.error.Ok()) {
      snapshot.devices = std::move(devs.devices);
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
        if (grps.error.Ok()) ClearAccountErrorLocked();
        else SetAccountErrorLocked(grps.error);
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

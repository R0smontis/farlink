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

AccountEndpoint GuiRuntime::CurrentAccountEndpoint() const {
  AccountEndpoint ep;
  if (!config_center_) return ep;
  const bool self_hosted = config_center_->IsSelfHosted();
  if (self_hosted) {
    ep.host = config_center_->GetSignalServerHost();
    ep.port = config_center_->GetSignalServerPort();
    ep.ca_cert_path = config_center_->GetSignalServerCaCertPath();
  } else {
    ep.host = config_center_->GetDefaultServerHost();
    ep.port = config_center_->GetDefaultSignalServerPort();
  }
  ep.use_tls = true;
  return ep;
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
  {
    std::lock_guard lock(account_state_mutex_);
    account_session_ = std::move(loaded);
    ApplyAccountTrustMeshLocked();
  }
  account_ui_dirty_.store(true, std::memory_order_release);
  if (IsAccountSignedIn()) {
    StartAccountSync();
  }
}

void GuiRuntime::ApplyAccountTrustMeshLocked() {
  if (!trusted_devices_) return;
  const bool allow_auto =
      !config_center_ || config_center_->IsAccountAutoTrustEnabled();
  if (!account_session_ || !account_session_->IsSignedIn() || !allow_auto) {
    try {
      if (trusted_devices_->ClearAccountDevices()) {
        NoteTrustedDevicesChanged();
      }
    } catch (const std::exception& e) {
      LOG_ERROR("Failed to clear account trusted devices: {}", e.what());
    }
    return;
  }
  std::vector<TrustedDevices::Device> peers;
  peers.reserve(account_session_->devices.size());
  for (const auto& d : account_session_->devices) {
    if (!d.auto_trust_enabled) continue;
    if (d.public_key.empty() || d.public_key == trusted_devices_->PublicKey()) {
      continue;
    }
    TrustedDevices::Device td;
    td.public_key = d.public_key;
    td.name = d.DisplayName();
    td.device_id = d.device_id;
    td.source = TrustedDevices::Source::Account;
    peers.push_back(std::move(td));
  }
  try {
    if (trusted_devices_->ReconcileAccountDevices(peers)) {
      NoteTrustedDevicesChanged();
    }
  } catch (const std::exception& e) {
    LOG_ERROR("Failed to reconcile account trust mesh: {}", e.what());
  }
}

void GuiRuntime::EnqueueAccountServerEvent(AccountServerEvent event) {
  std::lock_guard lock(account_state_mutex_);
  pending_account_events_.push_back(std::move(event));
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
  std::deque<AccountServerEvent> batch;
  {
    std::lock_guard lock(account_state_mutex_);
    batch.swap(pending_account_events_);
  }

  bool dirty = account_ui_dirty_.exchange(false, std::memory_order_acq_rel);
  if (batch.empty()) return dirty;

  const std::string local_pub =
      trusted_devices_ ? trusted_devices_->PublicKey() : std::string{};
  const bool allow_auto =
      !config_center_ || config_center_->IsAccountAutoTrustEnabled();

  for (const auto& ev : batch) {
    dirty = true;
    if (ev.kind == AccountServerEvent::Kind::DeviceJoined ||
        ev.kind == AccountServerEvent::Kind::DeviceUpdated) {
      {
        std::lock_guard lock(account_state_mutex_);
        if (account_session_ && account_session_->IsSignedIn()) {
          auto& devs = account_session_->devices;
          auto it = std::find_if(devs.begin(), devs.end(), [&](const AccountDevice& d) {
            return d.device_id == ev.device.device_id;
          });
          if (it != devs.end()) {
            *it = ev.device;
          } else {
            devs.push_back(ev.device);
          }
          if (account_session_store_) {
            account_session_store_->Save(*account_session_);
          }
          if (ev.kind == AccountServerEvent::Kind::DeviceJoined &&
              ev.device.public_key != local_pub) {
            AccountNotification note;
            note.device_id = ev.device.device_id;
            note.public_key = ev.device.public_key;
            note.device_name = ev.device.DisplayName();
            note.can_revoke = true;
            account_notification_ = std::move(note);
          }
        }
      }
      if (trusted_devices_ && ev.device.public_key != local_pub) {
        if (allow_auto && ev.device.auto_trust_enabled) {
          TrustedDevices::Device td{ev.device.public_key, ev.device.DisplayName(),
                                    ev.device.device_id,
                                    TrustedDevices::Source::Account};
          try {
            if (trusted_devices_->UpsertAccountDevice(td)) {
              NoteTrustedDevicesChanged();
              PublishSharedIdentity();
            }
          } catch (const std::exception& e) {
            LOG_ERROR("Cannot upsert joined account peer: {}", e.what());
          }
        } else {
          RevokeAccountTrustedDevice(ev.device.public_key);
        }
      }
      need_to_send_recent_connections_.store(true, std::memory_order_release);
    } else if (ev.kind == AccountServerEvent::Kind::DeviceRevoked) {
      const bool self_revoked =
          (!local_pub.empty() && ev.public_key == local_pub) ||
          (client_id_[0] != '\0' && ev.device_id == client_id_);
      if (self_revoked) {
        LOG_WARN("Local device revoked from account (reason={}); signing out",
                 ev.reason);
        {
          std::lock_guard lock(account_state_mutex_);
          account_session_.reset();
          account_notification_.reset();
          if (account_session_store_) account_session_store_->Clear();
        }
        RevokeAllAccountTrustedDevices();
      } else {
        {
          std::lock_guard lock(account_state_mutex_);
          if (account_session_) {
            auto& devs = account_session_->devices;
            devs.erase(std::remove_if(devs.begin(), devs.end(),
                                      [&](const AccountDevice& d) {
                                        return (!ev.device_id.empty() &&
                                                d.device_id == ev.device_id) ||
                                               (!ev.public_key.empty() &&
                                                d.public_key == ev.public_key);
                                      }),
                       devs.end());
            if (account_session_store_) {
              account_session_store_->Save(*account_session_);
            }
            if (account_notification_ &&
                account_notification_->device_id == ev.device_id) {
              account_notification_.reset();
            }
          }
        }
        if (!ev.public_key.empty()) {
          RevokeAccountTrustedDevice(ev.public_key);
        }
      }
      need_to_send_recent_connections_.store(true, std::memory_order_release);
    }
  }
  return dirty;
}

void GuiRuntime::StartAccountLogin(const std::string& username,
                                   const std::string& password,
                                   const std::string& totp_code) {
  if (account_busy_.exchange(true, std::memory_order_acq_rel)) return;
  const AccountEndpoint ep = CurrentAccountEndpoint();
  const std::string device_id = client_id_;
  const std::string pub_key = trusted_devices_ ? trusted_devices_->PublicKey() : "";
  const std::string host_name = GetHostName();
  const std::string platform = CurrentPlatformLabel();
  const bool auto_trust =
      !config_center_ || config_center_->IsAccountAutoTrustEnabled();

  {
    std::lock_guard lock(account_state_mutex_);
    account_last_error_.clear();
    account_totp_required_ = false;
  }

  PushAccountTask(std::async(std::launch::async, [this, ep, username,
                                                           password, totp_code,
                                                           device_id, pub_key,
                                                           host_name, platform,
                                                           auto_trust]() {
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
    if (res.error.Ok()) {
      auto devs = AccountSyncClient::ListDevices(ep, res.session.access_token);
      if (devs.error.Ok()) res.session.devices = std::move(devs.devices);
      auto grps = AccountSyncClient::ListGroups(ep, res.session.access_token);
      if (grps.error.Ok()) res.session.groups = std::move(grps.groups);
      {
        std::lock_guard lock(account_state_mutex_);
        account_session_ = std::move(res.session);
        account_last_error_.clear();
        account_totp_required_ = false;
        if (account_session_store_) {
          account_session_store_->Save(*account_session_);
        }
        ApplyAccountTrustMeshLocked();
      }
      PublishSharedIdentity();
      need_to_send_recent_connections_.store(true, std::memory_order_release);
    } else {
      std::lock_guard lock(account_state_mutex_);
      account_totp_required_ = res.error.totp_required;
      account_last_error_ = FormatApiErrorMessage(res.error);
    }
    account_busy_.store(false, std::memory_order_release);
    account_ui_dirty_.store(true, std::memory_order_release);
  }));
}

void GuiRuntime::StartAccountRegister(const std::string& invite_code,
                                      const std::string& username,
                                      const std::string& password) {
  if (account_busy_.exchange(true, std::memory_order_acq_rel)) return;
  const AccountEndpoint ep = CurrentAccountEndpoint();
  const std::string device_id = client_id_;
  const std::string pub_key = trusted_devices_ ? trusted_devices_->PublicKey() : "";
  const std::string host_name = GetHostName();
  const std::string platform = CurrentPlatformLabel();
  const bool auto_trust =
      !config_center_ || config_center_->IsAccountAutoTrustEnabled();
  {
    std::lock_guard lock(account_state_mutex_);
    account_last_error_.clear();
    account_totp_required_ = false;
  }
  PushAccountTask(std::async(std::launch::async, [this, ep, invite_code,
                                                  username, password,
                                                  device_id, pub_key,
                                                  host_name, platform,
                                                  auto_trust]() {
    const auto err = AccountSyncClient::Register(ep, invite_code, username, password);
    if (!err.Ok()) {
      {
        std::lock_guard lock(account_state_mutex_);
        account_last_error_ = FormatApiErrorMessage(err);
      }
      account_busy_.store(false, std::memory_order_release);
      account_ui_dirty_.store(true, std::memory_order_release);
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
    if (res.error.Ok()) {
      auto devs = AccountSyncClient::ListDevices(ep, res.session.access_token);
      if (devs.error.Ok()) res.session.devices = std::move(devs.devices);
      auto grps = AccountSyncClient::ListGroups(ep, res.session.access_token);
      if (grps.error.Ok()) res.session.groups = std::move(grps.groups);
      {
        std::lock_guard lock(account_state_mutex_);
        account_session_ = std::move(res.session);
        account_last_error_.clear();
        account_totp_required_ = false;
        if (account_session_store_) {
          account_session_store_->Save(*account_session_);
        }
        ApplyAccountTrustMeshLocked();
      }
      PublishSharedIdentity();
      need_to_send_recent_connections_.store(true, std::memory_order_release);
    } else {
      std::lock_guard lock(account_state_mutex_);
      account_totp_required_ = res.error.totp_required;
      account_last_error_ = FormatApiErrorMessage(res.error);
    }
    account_busy_.store(false, std::memory_order_release);
    account_ui_dirty_.store(true, std::memory_order_release);
  }));
}

void GuiRuntime::StartAccountSync() {
  AccountSession snapshot;
  {
    std::lock_guard lock(account_state_mutex_);
    if (!account_session_ || !account_session_->IsSignedIn()) return;
    snapshot = *account_session_;
  }
  if (account_busy_.exchange(true, std::memory_order_acq_rel)) return;
  const AccountEndpoint ep = CurrentAccountEndpoint();

  PushAccountTask(std::async(std::launch::async, [this, ep, snapshot]() mutable {
    auto devs = AccountSyncClient::ListDevices(ep, snapshot.access_token);
    if (devs.error.http_status == 401 && !snapshot.refresh_token.empty()) {
      auto refreshed = AccountSyncClient::Refresh(ep, snapshot);
      if (refreshed.error.Ok()) {
        snapshot = std::move(refreshed.session);
        devs = AccountSyncClient::ListDevices(ep, snapshot.access_token);
      }
    }
    if (devs.error.Ok()) {
      snapshot.devices = std::move(devs.devices);
      auto grps = AccountSyncClient::ListGroups(ep, snapshot.access_token);
      if (grps.error.Ok()) snapshot.groups = std::move(grps.groups);
      {
        std::lock_guard lock(account_state_mutex_);
        account_session_ = std::move(snapshot);
        account_last_error_.clear();
        if (account_session_store_) {
          account_session_store_->Save(*account_session_);
        }
        ApplyAccountTrustMeshLocked();
      }
      PublishSharedIdentity();
      need_to_send_recent_connections_.store(true, std::memory_order_release);
    } else if (devs.error.http_status == 401) {
      LOG_WARN("Account sync rejected with HTTP 401; session expired");
      std::lock_guard lock(account_state_mutex_);
      account_last_error_ = "session_expired";
    } else {
      LOG_WARN("Account sync failed (http={}, code={}): {}",
               devs.error.http_status, devs.error.code, devs.error.message);
    }
    account_busy_.store(false, std::memory_order_release);
    account_ui_dirty_.store(true, std::memory_order_release);
  }));
}

void GuiRuntime::StartAccountLogout() {
  std::string token;
  {
    std::lock_guard lock(account_state_mutex_);
    if (account_session_) token = account_session_->access_token;
    account_session_.reset();
    account_notification_.reset();
    account_last_error_.clear();
    account_totp_required_ = false;
    if (account_session_store_) account_session_store_->Clear();
  }
  RevokeAllAccountTrustedDevices();
  account_ui_dirty_.store(true, std::memory_order_release);

  if (!token.empty()) {
    const AccountEndpoint ep = CurrentAccountEndpoint();
    PushAccountTask(std::async(std::launch::async, [ep, token]() {
      (void)AccountSyncClient::Logout(ep, token, true);
    }));
  }
}

void GuiRuntime::StartAccountRevokeDevice(const std::string& device_id) {
  if (device_id.empty()) return;
  std::string token;
  std::string target_pub;
  {
    std::lock_guard lock(account_state_mutex_);
    if (!account_session_ || !account_session_->IsSignedIn()) return;
    token = account_session_->access_token;
    for (const auto& d : account_session_->devices) {
      if (d.device_id == device_id) {
        target_pub = d.public_key;
        break;
      }
    }
  }
  const AccountEndpoint ep = CurrentAccountEndpoint();
  PushAccountTask(std::async(std::launch::async,
                                      [this, ep, token, device_id, target_pub]() {
    const auto err = AccountSyncClient::RevokeDevice(ep, token, device_id);
    if (err.Ok()) {
      AccountServerEvent synthetic;
      synthetic.kind = AccountServerEvent::Kind::DeviceRevoked;
      synthetic.device_id = device_id;
      synthetic.public_key = target_pub;
      synthetic.reason = "revoked";
      EnqueueAccountServerEvent(std::move(synthetic));
    } else {
      std::lock_guard lock(account_state_mutex_);
      account_last_error_ = FormatApiErrorMessage(err);
      account_ui_dirty_.store(true, std::memory_order_release);
    }
  }));
}

void GuiRuntime::StartAccountSetHostAutoTrust(bool enabled) {
  if (config_center_) {
    config_center_->SetAccountAutoTrustEnabled(enabled);
  }
  std::string token;
  std::string bound_id = client_id_;
  {
    std::lock_guard lock(account_state_mutex_);
    if (account_session_ && account_session_->IsSignedIn()) {
      token = account_session_->access_token;
      if (!account_session_->bound_device_id.empty()) {
        bound_id = account_session_->bound_device_id;
      }
      for (auto& d : account_session_->devices) {
        if (d.device_id == bound_id) d.auto_trust_enabled = enabled;
      }
    }
    if (enabled) {
      ApplyAccountTrustMeshLocked();
    }
  }
  if (!enabled) {
    RevokeAllAccountTrustedDevices();
  } else {
    PublishSharedIdentity();
  }
  account_ui_dirty_.store(true, std::memory_order_release);

  if (!token.empty() && !bound_id.empty()) {
    const AccountEndpoint ep = CurrentAccountEndpoint();
    PushAccountTask(std::async(std::launch::async,
                                        [ep, token, bound_id, enabled]() {
      AccountDevicePatch patch;
      patch.auto_trust_enabled = enabled;
      (void)AccountSyncClient::UpdateDevice(ep, token, bound_id, patch);
    }));
  }
}

void GuiRuntime::StartAccountCreateGroup(const std::string& name) {
  if (name.empty()) return;
  std::string token;
  {
    std::lock_guard lock(account_state_mutex_);
    if (!account_session_ || !account_session_->IsSignedIn()) return;
    token = account_session_->access_token;
  }
  const AccountEndpoint ep = CurrentAccountEndpoint();
  PushAccountTask(std::async(std::launch::async, [this, ep, token, name]() {
    auto res = AccountSyncClient::CreateGroup(ep, token, name, 0);
    if (res.error.Ok() && !res.group.id.empty()) {
      std::lock_guard lock(account_state_mutex_);
      if (account_session_) {
        account_session_->groups.push_back(std::move(res.group));
        if (account_session_store_) {
          account_session_store_->Save(*account_session_);
        }
      }
      account_ui_dirty_.store(true, std::memory_order_release);
    }
  }));
}

void GuiRuntime::StartAccountDeleteGroup(const std::string& group_id) {
  if (group_id.empty()) return;
  std::string token;
  {
    std::lock_guard lock(account_state_mutex_);
    if (!account_session_ || !account_session_->IsSignedIn()) return;
    token = account_session_->access_token;
  }
  const AccountEndpoint ep = CurrentAccountEndpoint();
  PushAccountTask(std::async(std::launch::async,
                                      [this, ep, token, group_id]() {
    const auto err = AccountSyncClient::DeleteGroup(ep, token, group_id);
    if (err.Ok()) {
      std::lock_guard lock(account_state_mutex_);
      if (account_session_) {
        auto& gs = account_session_->groups;
        gs.erase(std::remove_if(gs.begin(), gs.end(),
                                [&](const AccountGroup& g) { return g.id == group_id; }),
                 gs.end());
        if (account_session_store_) {
          account_session_store_->Save(*account_session_);
        }
      }
      account_ui_dirty_.store(true, std::memory_order_release);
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
  return account_busy_.load(std::memory_order_acquire);
}

std::string GuiRuntime::AccountUsername() const {
  std::lock_guard lock(account_state_mutex_);
  return account_session_ ? account_session_->username : std::string{};
}

std::string GuiRuntime::AccountError() const {
  std::lock_guard lock(account_state_mutex_);
  return account_last_error_;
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

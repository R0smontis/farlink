// SPDX-License-Identifier: GPL-3.0-only
#include "runtime/gui_runtime.h"
#include "runtime/peer_event_handler.h"
#include "runtime/peer_transport.h"
#include "control_activity.h"
#include <algorithm>
#include <chrono>
#include <set>

namespace crossdesk {
namespace {
using Json = nlohmann::json;
using namespace std::chrono_literals;

bool BoundTo(const AccountSession& session, const std::string& id,
             const std::string& key, bool trusted) {
  return std::any_of(session.devices.begin(), session.devices.end(), [&](const auto& device) {
    return device.device_id == id && device.public_key == key &&
           (!trusted || device.auto_trust_enabled);
  });
}
}  // namespace

bool GuiRuntime::ValidControlPeerLocked(const std::string& peer, const std::string& key,
                                        bool manage) const {
  return CanConfigureSameAccountControl() && signal_connected_ && account_session_ &&
      account_session_->IsSignedIn() && account_device_feed_.Verified() &&
      account_session_->bound_device_id == client_id_ && peer != client_id_ &&
      BoundTo(*account_session_, client_id_, trusted_devices_->PublicKey(), manage) &&
      BoundTo(*account_session_, peer, key, manage) &&
      (!manage || (AllowAccountTrust() && trusted_devices_->Contains(key, true)));
}

void GuiRuntime::ReceiveControlSignal(const Json& message, const PeerEventHandler& source) {
  if (message.at("type") == "account_control_policy_changed") {
    std::lock_guard lock(account_state_mutex_);
    if (source.IsActive() && account_session_ && account_session_->IsSignedIn())
      account_sync_requested_ = true;
    return;
  }
  const bool end = message.at("type") == "control_disconnect";
  const char* id = end ? "from" : "host_id";
  const char* key = end ? "from_key" : "host_key";
  if (!message.contains(id) || !message.at(id).is_string() ||
      !message.contains(key) || !message.at(key).is_string()) return;
  const auto& peer = message.at(id).get_ref<const std::string&>();
  std::lock_guard lock(account_state_mutex_);
  if (!source.IsActive() || !ValidControlPeerLocked(peer, message.at(key), end) ||
      message.value("to", Json{}) != client_id_ ||
      message.value("to_key", Json{}) != trusted_devices_->PublicKey()) return;
  if (end) {
    if (control_end_requests_.size() >= 16) return;
    control_end_requests_.push_back(message);
  } else {
    if (!message.contains("sessions") || !message.at("sessions").is_array() ||
        message.at("sessions").size() > control_activity::kMaxRows) return;
    control_activity_events_[peer] = message;
  }
  account_ui_dirty_.store(true, std::memory_order_release);
}

void GuiRuntime::AppendControlEvents(Json& snapshot) {
  std::lock_guard lock(account_state_mutex_);
  for (const auto& [peer, event] : control_activity_events_) {
    if (ValidControlPeerLocked(peer, event.at("host_key"), false)) {
      auto& row = snapshot["control_events"].emplace_back(event);
      row["can_manage"] = event.value("can_manage", Json{}) == true &&
          ValidControlPeerLocked(peer, event.at("host_key"), true);
    }
  }
  control_activity_events_.clear();
}

bool GuiRuntime::RequestControlDisconnect(const Json& request) {
  if (!peer_ || !GetServerCapabilities().control_activity_v1) return false;
  try {
    const auto& to = request.at("to").get_ref<const std::string&>();
    const auto& key = request.at("to_key").get_ref<const std::string&>();
    std::string raw;
    {
      std::lock_guard lock(account_state_mutex_);
      if (!ValidControlPeerLocked(to, key, true)) return false;
      raw = control_activity::Disconnect(request, client_id_, *trusted_devices_);
    }
    return !raw.empty() && PeerSendSignalMessage(peer_, raw.data(), raw.size()) == 0;
  } catch (...) { return false; }
}

bool GuiRuntime::ApplyControlDisconnect(const Json& request) {
  try {
    const auto& from = request.at("from").get_ref<const std::string&>();
    const auto& key = request.at("from_key").get_ref<const std::string&>();
    const auto& nonce = request.at("nonce").get_ref<const std::string&>();
    const auto now = mobile_controller::DisplayInviteNow();
    const auto issued = request.at("time").get<int64_t>();
    const auto text = control_activity::Transcript(request);
    if (text.empty() || issued < now - 30 || issued > now + 5 ||
        !TrustedDevices::VerifySignature(key, text, request.at("signature"))) return false;
    std::erase_if(handled_control_requests_, [&](const auto& entry) { return entry.second < now; });
    if (!handled_control_requests_.emplace(nonce, issued + 30).second) return false;
    {
      std::lock_guard lock(account_state_mutex_);
      if (control_generation_ != account_session_generation_ ||
          !ValidControlPeerLocked(from, key, true) || request.at("to") != client_id_ ||
          request.at("to_key") != trusted_devices_->PublicKey()) return false;
    }

    const bool takeover = request.contains("takeover");
    if (takeover && ControlPolicy().allow_multi_control) return false;
    std::vector<std::pair<std::string, uint64_t>> targets;
    {
      std::shared_lock lock(connection_status_mutex_);
      if (takeover) {
        const auto pending = std::find_if(published_controls_.begin(), published_controls_.end(),
            [&](const auto& pair) { return pair.second.handle == request.at("takeover").get_ref<const std::string&>(); });
        if (pending == published_controls_.end() || !pending->second.pending ||
            pending->second.controller != from) return false;
        const auto* next = incoming_sessions_.Find(pending->first, pending->second.ticket);
        if (!next || !next->pending_control || !next->video ||
            next->control_deadline <= IncomingSessions::Clock::now()) return false;
        // Only the first pending admission can take over. Competing attempts
        // may neither end the current session nor immediately replace its successor.
        for (const auto& [id, entry] : incoming_sessions_.rows()) {
          if (entry.pending_control && entry.ticket < next->ticket &&
              entry.control_deadline > IncomingSessions::Clock::now()) return false;
        }
      }
      for (const auto& handle : request.at("handles")) {
        const auto it = std::find_if(published_controls_.begin(), published_controls_.end(),
            [&](const auto& pair) { return pair.second.handle == handle.get_ref<const std::string&>(); });
        if (it == published_controls_.end() || !it->second.can_disconnect) return false;
        const auto* entry = incoming_sessions_.Find(it->first, it->second.ticket);
        if (!entry || !entry->video || entry->pending_control || (takeover && entry->watch_only))
          return false;
        targets.emplace_back(it->first, it->second.ticket);
      }
    }
    // The normal disconnect path rechecks each ticket and sends the explicit
    // host-disconnect notice, including for a LAN controller.
    for (const auto& [remote, ticket] : targets) DisconnectIncomingSession(remote, ticket);
    return true;
  } catch (...) { return false; }
}

void GuiRuntime::TickControlActivity() {
  const auto now = std::chrono::steady_clock::now();
  if (now < next_control_check_) return;
  next_control_check_ = now + 350ms;
  // Also enforce the last synchronized account setting for direct LAN
  // connections when the signaling service is temporarily unreachable.
  const auto policy = ControlPolicy();
  std::vector<std::pair<std::string, uint64_t>> expired;
  {
    std::unique_lock lock(connection_status_mutex_);
    incoming_sessions_.SetAllowMultiControl(policy.allow_multi_control);
    expired = incoming_sessions_.ReconcileControl(now);
  }
  for (const auto& [id, ticket] : expired) DisconnectIncomingSession(id, ticket);
  if (!CanConfigureSameAccountControl() || !peer_ || !signal_connected_ ||
      !GetServerCapabilities().control_activity_v1) {
    published_controls_.clear();
    return;
  }
  std::deque<Json> requests;
  bool share = false;
  {
    std::lock_guard lock(account_state_mutex_);
    requests.swap(control_end_requests_);
    if (control_generation_ != account_session_generation_) {
      control_generation_ = account_session_generation_;
      published_controls_.clear();
    }
    share = account_session_ && account_session_->IsSignedIn() &&
        account_session_->bound_device_id == client_id_ && account_device_feed_.Verified() &&
        BoundTo(*account_session_, client_id_, trusted_devices_->PublicKey(), false);
  }
  for (const auto& request : requests) ApplyControlDisconnect(request);

  std::map<std::string, PublishedControl> active;
  Json rows = Json::array();
  const bool manage = share && AllowAccountTrust();
  if (share) {
    std::map<std::string, IncomingSessions::Entry> viewers;
    {
      std::shared_lock lock(connection_status_mutex_);
      for (const auto& [id, entry] : incoming_sessions_.rows()) {
        if (!entry.video) continue;
        const auto sub = preview_subscriptions_.Get(id);
        if (sub && sub->fps == 0) continue;
        viewers.emplace(id, entry);
      }
    }
    if (viewers.size() > control_activity::kMaxRows) return;
    for (const auto& [id, entry] : viewers) {
      auto& row = active[id];
      auto old = published_controls_.find(id);
      if (old != published_controls_.end() && old->second.ticket == entry.ticket) {
        row.handle = old->second.handle;
      } else {
        try { row.handle = TrustedDevices::Nonce(); } catch (...) { return; }
      }
      row.ticket = entry.ticket;
      row.watch_only = entry.RequestsWatchOnly();
      row.pending = entry.pending_control;
      row.can_disconnect = id.starts_with("lan/") || entry.transport != 0;
      // Identity always comes from proof, never from a claimed host name,
      // network address, controller socket ID or thumbnail.
      if (const auto peer = VerifiedController(id)) {
        std::lock_guard lock(account_state_mutex_);
        if (!account_session_ || control_generation_ != account_session_generation_) return;
        for (const auto& device : account_session_->devices) {
          if (!peer->public_key.empty() && device.public_key == peer->public_key) {
            row.controller = device.device_id;
            break;
          }
        }
      }
      const auto age = IncomingSessions::Clock::now() - entry.connected;
      // A password-based LAN viewer may be admitted just before its device
      // proof arrives. Don't briefly count that same viewer as an outsider.
      if (row.controller.empty() && old == published_controls_.end() && age < 1500ms) {
        active.erase(id);
        continue;
      }
      const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(age).count();
      rows.push_back({{"handle", row.handle}, {"device_id", row.controller},
                      {"watch_only", row.watch_only}, {"pending", row.pending},
                      {"can_disconnect", row.can_disconnect},
                      {"elapsed_seconds", seconds}});
    }
  }
  if (active == published_controls_ &&
      (active.empty() || (manage == reported_manageable_ && now < next_control_heartbeat_))) return;
  const auto report = Json{{"type", "control_activity"}, {"can_manage", manage},
                           {"sessions", std::move(rows)}}.dump();
  if (PeerSendSignalMessage(peer_, report.data(), report.size()) == 0) {
    published_controls_ = std::move(active);
    reported_manageable_ = manage;
    next_control_heartbeat_ = now + 5s;
  }
}
}  // namespace crossdesk

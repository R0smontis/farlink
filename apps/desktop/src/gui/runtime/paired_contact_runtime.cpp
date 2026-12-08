/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-29
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include <remote_action.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <utility>

#include "network/lan/paired_contacts.h"
#include "platform.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "thumbnail.h"

namespace crossdesk {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kTickInterval = std::chrono::seconds(1);
constexpr auto kChallengeRetry = std::chrono::seconds(2);
constexpr auto kChallengeTimeout = std::chrono::seconds(5);
constexpr auto kRefreshInterval = std::chrono::seconds(30);
constexpr auto kResponseRetry = std::chrono::seconds(1);
constexpr auto kControlRate = std::chrono::seconds(1);
constexpr size_t kMaxPendingBundles = 8;
constexpr uint64_t kMaxClockSkewSeconds = 900;
constexpr uint64_t kMaxContactAgeSeconds = 86400;

bool IsDirectControllerId(const std::string& id) {
  return id.rfind("lan/", 0) == 0;
}

uint64_t UnixSeconds() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

bool FreshTimestamp(uint64_t issued_at, uint64_t max_age) {
  const auto now = UnixSeconds();
  return issued_at > 0 && issued_at <= now + kMaxClockSkewSeconds &&
         now <= issued_at + max_age;
}

std::string SafeLabel(std::string value) {
  if (value.size() > 128) value.resize(128);
  for (auto& c : value)
    if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = '?';
  return value;
}

}  // namespace

void GuiRuntime::InitializePairedContacts(
    const std::filesystem::path& directory) {
  try {
    paired_contacts_ = std::make_unique<lan::PairedContactsStore>(directory);
    paired_contacts_purged_ = false;
  } catch (const std::exception& error) {
    LOG_ERROR("Cannot load paired contact cache: {}", error.what());
    paired_contacts_.reset();
  }
}

void GuiRuntime::NoteTrustedDevicesChanged() {
  std::lock_guard lock(paired_contacts_mutex_);
  ++paired_contacts_generation_;
}

void GuiRuntime::RemovePairedContactsIntroducedBy(
    const std::string& public_key) {
  if (!paired_contacts_) return;
  const auto contacts = paired_contacts_->Contacts();
  bool removed = false;
  for (const auto& contact : contacts) {
    if (contact.introduced_by != public_key) continue;
    if (thumbnail_ && thumbnail_->DeletePairedContactRecord(contact.public_key) > 0)
      reload_recent_connections_ = true;
    {
      std::lock_guard lock(paired_contacts_mutex_);
      paired_contact_materialized_.erase(contact.lan_id);
    }
    removed = true;
  }
  if (removed) {
    try {
      paired_contacts_->RemoveIntroducedBy(public_key);
    } catch (const std::exception& error) {
      LOG_WARN("Cannot persist paired contact removal: {}", error.what());
    }
  }
  std::lock_guard lock(paired_contacts_mutex_);
  known_lan_ids_.erase(public_key);
}

bool GuiRuntime::PairedContactRecordLanId(const std::string& record_id,
                                          std::string* lan_id) const {
  if (!paired_contacts_ || !lan_id) return false;
  const auto contacts = paired_contacts_->Contacts();
  for (const auto& contact : contacts) {
    if (Thumbnail::PairedContactRecordId(contact.public_key) != record_id)
      continue;
    *lan_id = contact.lan_id;
    return true;
  }
  return false;
}

void GuiRuntime::HandlePairedContactsHostInfo(
    const std::string& id, const nlohmann::json& message) {
  if (!IsDirectControllerId(id)) return;
  const auto version =
      message.find(lan::kPairedContactsCapabilityField);
  const bool advertised =
      version != message.end() && version->is_number_integer() &&
      *version == lan::kPairedContactsVersion;
  std::lock_guard lock(paired_contacts_mutex_);
  auto& peer = paired_contacts_peers_[id];
  if (peer.handshake.SetRemoteSupports(advertised) && advertised)
    peer.next_challenge = std::chrono::steady_clock::now();
}

bool GuiRuntime::PairedContactsSessionMatches(const std::string& id,
                                              PeerEventHandler* events,
                                              bool* controller_side) {
  if (!IsDirectControllerId(id) || !events || !events->DataAllowed())
    return false;
  if (auto props = FindRemoteSession(id)) {
    if (controller_side) *controller_side = true;
    return props->lan_session_ && !props->closing_ &&
           props->peer_events_.get() == events;
  }
  if (controller_side) *controller_side = false;
  const auto current = ControllerEvents(id);
  return current && current.get() == events;
}

bool GuiRuntime::PairedContactsPeerIdentityVerified(const std::string& id,
                                                    bool controller_side) {
  if (controller_side) {
    std::lock_guard lock(paired_contacts_mutex_);
    const auto it = paired_contacts_peers_.find(id);
    return it != paired_contacts_peers_.end() &&
           it->second.handshake.peer_verified();
  }
  const auto verified = VerifiedController(id);
  const bool allow_account =
      !config_center_ || config_center_->IsAccountAutoTrustEnabled();
  return verified && trusted_devices_ &&
         trusted_devices_->Contains(verified->public_key, allow_account);
}

bool GuiRuntime::HandlePairedContactsChallenge(
    const std::string& id, PeerEventHandler* events,
    const nlohmann::json& message) {
  if (!config_center_ || !config_center_->DiscoverPairedShortcuts()) return true;
  bool controller_side = false;
  if (!PairedContactsSessionMatches(id, events, &controller_side)) return true;
  std::string nonce;
  uint64_t revision = 0;
  try {
    const auto revision_field = message.find("revision");
    if (revision_field != message.end()) {
      if (!revision_field->is_number_unsigned()) return true;
      revision = revision_field->get<uint64_t>();
    }
    if (message.size() != (revision_field == message.end() ? 3u : 4u) ||
        message.at("version") != lan::kPairedContactsVersion ||
        !message.at("nonce").is_string())
      return true;
    nonce = message.at("nonce").get<std::string>();
  } catch (const std::exception&) {
    return true;
  }
  const auto now = Clock::now();
  std::lock_guard lock(paired_contacts_mutex_);
  auto& peer = paired_contacts_peers_[id];
  if (peer.last_challenge_receive != Clock::time_point{} &&
      now - peer.last_challenge_receive < kControlRate)
    return true;
  peer.last_challenge_receive = now;
  const auto result = peer.handshake.ReceiveChallenge(nonce);
  if (result != lan::PairedContactHandshakeResult::accepted) return true;
  // A peer announces a changed contact list in its next challenge. Keep an
  // unanswered nonce valid when both sides challenge each other concurrently.
  const bool list_changed = revision != peer.remote_generation;
  peer.remote_generation = revision;
  if (!peer.handshake.challenge_outstanding() ||
      (list_changed && peer.handshake.response_accepted())) {
    peer.handshake.ExpireChallenge();
    peer.next_challenge = now;
  }
  peer.next_response = now;
  return true;
}

bool GuiRuntime::HandlePairedContactsOptOut(
    const std::string& id, PeerEventHandler* events, std::string_view wire) {
  if (!trusted_devices_) return true;
  bool controller_side = false;
  if (!PairedContactsSessionMatches(id, events, &controller_side)) return true;
  const auto verify =
      [this](std::string_view public_key, std::string_view transcript,
             std::string_view signature) {
        if (!trusted_devices_) return false;
        const std::string key(public_key);
        const bool allow_account =
            !config_center_ || config_center_->IsAccountAutoTrustEnabled();
        if (!trusted_devices_->Contains(key, allow_account)) return false;
        return TrustedDevices::VerifySignature(
            key, transcript, std::string(signature));
      };
  std::string error;
  const auto opt_out =
      lan::ParseSignedPairedContactOptOut(wire, verify, &error);
  if (!opt_out || !FreshTimestamp(opt_out->issued_at, kMaxContactAgeSeconds)) {
    LOG_DEBUG("Rejected paired contact opt-out from {}: {}", id, error);
    return true;
  }
  std::string expected_key;
  if (!controller_side) {
    const auto verified = VerifiedController(id);
    const bool allow_account =
        !config_center_ || config_center_->IsAccountAutoTrustEnabled();
    if (!verified ||
        !trusted_devices_->Contains(verified->public_key, allow_account))
      return true;
    expected_key = verified->public_key;
  }
  const auto now = Clock::now();
  {
    std::lock_guard lock(paired_contacts_mutex_);
    const auto it = paired_contacts_peers_.find(id);
    if (it == paired_contacts_peers_.end()) return true;
    auto& peer = it->second;
    if (peer.last_opt_out_receive != Clock::time_point{} &&
        now - peer.last_opt_out_receive < kControlRate)
      return true;
    peer.last_opt_out_receive = now;
    if (controller_side) expected_key = peer.handshake.verified_peer_key();
    if (expected_key.empty() || expected_key != opt_out->sender_public_key)
      return true;
    if (opt_out->issued_at < peer.opt_out_issued_at ||
        (opt_out->issued_at == peer.opt_out_issued_at &&
         opt_out->nonce == peer.opt_out_nonce))
      return true;
    peer.opt_out_issued_at = opt_out->issued_at;
    peer.opt_out_nonce = opt_out->nonce;
    peer.handshake.OnRemoteOptOut();
    peer.opt_out_sent = false;
    known_lan_ids_.erase(expected_key);
    pending_paired_contacts_.erase(
        std::remove_if(pending_paired_contacts_.begin(),
                       pending_paired_contacts_.end(),
                       [&](const auto& pending) { return pending.from == id; }),
        pending_paired_contacts_.end());
    if (pending_paired_opt_outs_.size() >= kMaxPendingBundles)
      pending_paired_opt_outs_.erase(pending_paired_opt_outs_.begin());
    pending_paired_opt_outs_.push_back({expected_key});
  }
  // Store and recent-list updates stay on the UI tick; the transport callback
  // only records the verified withdrawal.
  return true;
}

bool GuiRuntime::HandlePairedContactsMessage(const std::string& id,
                                             PeerEventHandler* events,
                                             const char* data, size_t size) {
  if (!data || size == 0 || size > lan::kPairedContactsMaxWireBytes)
    return false;
  const auto document =
      nlohmann::json::parse(data, data + size, nullptr, false);
  if (!document.is_object()) return false;
  const auto type = document.find("type");
  if (type == document.end()) return false;
  if (type->is_number_integer() &&
      *type == static_cast<int>(ControlType::host_infomation)) {
    // Host information can be larger than the device-trust parser's early cap.
    // Read only the optional contact capability here and leave the message to
    // its existing handler.
    bool controller_side = false;
    if (PairedContactsSessionMatches(id, events, &controller_side))
      HandlePairedContactsHostInfo(id, document);
    return false;
  }
  if (!type->is_string()) return false;
  if (*type == lan::kPairedContactsChallengeType)
    return HandlePairedContactsChallenge(id, events, document);
  if (*type == lan::kPairedContactsOptOutType)
    return HandlePairedContactsOptOut(id, events, std::string_view(data, size));
  if (*type != lan::kPairedContactsMessageType) return false;
  // From here on this is our response: consume it even when rejected.
  if (!config_center_ || !config_center_->DiscoverPairedShortcuts()) return true;
  if (!trusted_devices_) return true;
  bool controller_side = false;
  if (!PairedContactsSessionMatches(id, events, &controller_side)) return true;
  std::shared_ptr<RemoteSession> props;
  std::optional<TrustedDevices::Device> verified;
  if (controller_side) {
    props = FindRemoteSession(id);
    if (!props) return true;
  } else {
    verified = VerifiedController(id);
    if (!verified) return true;
  }
  const auto verify =
      [this](std::string_view public_key, std::string_view transcript,
             std::string_view signature) {
        if (!trusted_devices_) return false;
        const std::string key(public_key);
        const bool allow_account =
            !config_center_ || config_center_->IsAccountAutoTrustEnabled();
        if (!trusted_devices_->Contains(key, allow_account)) return false;
        return TrustedDevices::VerifySignature(
            key, transcript, std::string(signature));
      };
  std::string error;
  auto bundle = lan::ParseSignedPairedContacts(
      std::string_view(data, size), verify, &error);
  if (!bundle) {
    LOG_DEBUG("Rejected paired contacts from {}: {}", id, error);
    return true;
  }
  const bool allow_account =
      !config_center_ || config_center_->IsAccountAutoTrustEnabled();
  if (!trusted_devices_->Contains(bundle->sender_public_key, allow_account))
    return true;
  if (!FreshTimestamp(bundle->issued_at, kMaxContactAgeSeconds)) return true;
  // The host uses its persistent LAN ID on the wire. A controller uses a
  // random ID assigned by this host for this connection. Bind its trust proof
  // to that wire ID and key; its nonce-signed response supplies its LAN ID.
  const bool identity_matches =
      controller_side
          ? (props->lan_session_ &&
             props->lan_session_->target.device_id == bundle->sender_lan_id)
          : (verified->public_key == bundle->sender_public_key &&
             verified->device_id == events->WireId(id));
  if (!identity_matches) return true;
  std::lock_guard lock(paired_contacts_mutex_);
  const auto it = paired_contacts_peers_.find(id);
  if (it == paired_contacts_peers_.end()) return true;
  auto& peer = it->second;
  if (!peer.handshake.IsExpectedResponse(bundle->nonce)) return true;
  peer.handshake.MarkResponseAccepted();
  peer.handshake.MarkPeerVerified(bundle->sender_public_key);
  peer.ever_verified = true;
  auto& lan_id = known_lan_ids_[bundle->sender_public_key];
  if (lan_id != bundle->sender_lan_id) {
    lan_id = bundle->sender_lan_id;
    ++paired_contacts_generation_;
  }
  if (pending_paired_contacts_.size() >= kMaxPendingBundles)
    pending_paired_contacts_.erase(pending_paired_contacts_.begin());
  pending_paired_contacts_.push_back({std::move(*bundle), id});
  return true;
}

void GuiRuntime::ForgetPairedContactsPeer(const std::string& id) {
  std::lock_guard lock(paired_contacts_mutex_);
  paired_contacts_peers_.erase(id);
  pending_paired_contacts_.erase(
      std::remove_if(pending_paired_contacts_.begin(),
                     pending_paired_contacts_.end(),
                     [&](const auto& pending) { return pending.from == id; }),
      pending_paired_contacts_.end());
}

void GuiRuntime::NotePairedContactRemoved(const std::string& record_id) {
  if (!paired_contacts_ || record_id.empty()) return;
  const auto contacts = paired_contacts_->Contacts();
  for (const auto& contact : contacts) {
    if (Thumbnail::PairedContactRecordId(contact.public_key) != record_id)
      continue;
    try {
      paired_contacts_->Dismiss(contact.lan_id);
    } catch (const std::exception& error) {
      LOG_WARN("Cannot persist paired contact dismissal: {}", error.what());
    }
    std::lock_guard lock(paired_contacts_mutex_);
    paired_contact_materialized_.erase(contact.lan_id);
    return;
  }
}

void GuiRuntime::TickPairedContacts() {
  if (!config_center_ || stopping_) return;
  const auto now = Clock::now();
  if (now < next_paired_contacts_tick_) return;
  next_paired_contacts_tick_ = now + kTickInterval;

  std::vector<PendingPairedOptOut> opt_outs;
  {
    std::lock_guard lock(paired_contacts_mutex_);
    opt_outs.swap(pending_paired_opt_outs_);
  }
  for (const auto& opt_out : opt_outs)
    RemovePairedContactsIntroducedBy(opt_out.introducer);

  if (!config_center_->DiscoverPairedShortcuts()) {
    if (!paired_contacts_purged_) {
      if (paired_contacts_) {
        const auto contacts = paired_contacts_->Contacts();
        for (const auto& contact : contacts) {
          if (thumbnail_ &&
              thumbnail_->DeletePairedContactRecord(contact.public_key) > 0)
            reload_recent_connections_ = true;
        }
        try {
          paired_contacts_->ClearContacts();
        } catch (const std::exception& error) {
          LOG_WARN("Cannot persist paired contact opt-out: {}", error.what());
        }
      }
      {
        std::lock_guard lock(paired_contacts_mutex_);
        for (auto& [_, peer] : paired_contacts_peers_) {
          peer.handshake.OnLocalOptOut();
          peer.opt_out_sent = false;
        }
        pending_paired_contacts_.clear();
        known_lan_ids_.clear();
        paired_contact_materialized_.clear();
      }
      paired_contacts_purged_ = true;
    }
    // Withdraw capability from peers that had it. The signed opt-out carries
    // no contacts; retry only while this session remains connected.
    std::vector<std::string> targets;
    {
      std::lock_guard lock(paired_contacts_mutex_);
      for (const auto& [id, peer] : paired_contacts_peers_) {
        if (peer.opt_out_sent) continue;
        if (peer.handshake.remote_supports() ||
            peer.handshake.peer_verified())
          targets.push_back(id);
      }
    }
    for (const auto& id : targets) {
      if (!SendPairedContactsOptOut(id)) continue;
      std::lock_guard lock(paired_contacts_mutex_);
      paired_contacts_peers_[id].opt_out_sent = true;
    }
    return;
  }

  if (paired_contacts_purged_) {
    paired_contacts_purged_ = false;
    std::lock_guard lock(paired_contacts_mutex_);
    for (auto& [_, peer] : paired_contacts_peers_) {
      peer.opt_out_sent = false;
      peer.exchange_generation = 0;
      peer.next_challenge = now;
      peer.next_response = now;
    }
  }
  if (!paired_contacts_ || !trusted_devices_ || !lan_) return;

  // 1. Drain responses verified on the transport thread. Applying them here
  // keeps disk writes and recent-list updates on the UI thread.
  std::vector<PendingPairedContacts> pending;
  {
    std::lock_guard lock(paired_contacts_mutex_);
    pending.swap(pending_paired_contacts_);
  }
  const auto own_public_key = trusted_devices_->PublicKey();
  const std::string own_lan_id = lan_->identity().id();
  for (const auto& item : pending) {
    if (!trusted_devices_->Contains(item.bundle.sender_public_key)) continue;
    {
      std::lock_guard lock(paired_contacts_mutex_);
      const auto it = paired_contacts_peers_.find(item.from);
      if (it == paired_contacts_peers_.end() ||
          it->second.handshake.verified_peer_key() !=
              item.bundle.sender_public_key)
        continue;
    }
    try {
      const auto applied = lan::ApplyPairedContactBundle(
          *paired_contacts_, item.bundle, own_public_key, own_lan_id,
          UnixSeconds());
      for (const auto& contact : applied.retracted) {
        if (thumbnail_ &&
            thumbnail_->DeletePairedContactRecord(contact.public_key) > 0)
          reload_recent_connections_ = true;
        std::lock_guard lock(paired_contacts_mutex_);
        paired_contact_materialized_.erase(contact.lan_id);
      }
    } catch (const std::exception& error) {
      LOG_WARN("Cannot persist paired contacts: {}", error.what());
    }
  }

  // 2. Materialize credential-free quick entries only from fresh local
  // beacons. Manual-record detection uses the already-loaded recent snapshot;
  // no JSON is read unless an entry actually changes.
  if (thumbnail_) {
    std::set<std::string> manual_lan_ids;
    std::set<std::string> auto_record_ids;
    for (const auto& [_, recent] : recent_connections_) {
      if (recent.lan.device_id.empty()) continue;
      if (recent.auto_paired)
        auto_record_ids.insert(recent.remote_id);
      else
        manual_lan_ids.insert(recent.lan.device_id);
    }
    const auto contacts = paired_contacts_->Contacts();
    std::vector<lan::PairedContact> eligible;
    for (const auto& contact : contacts) {
      if (!trusted_devices_->Contains(contact.introduced_by)) continue;
      if (manual_lan_ids.count(contact.lan_id)) {
        const auto auto_id = Thumbnail::PairedContactRecordId(contact.public_key);
        if (auto_record_ids.count(auto_id) &&
            thumbnail_->DeletePairedContactRecord(contact.public_key) > 0)
          reload_recent_connections_ = true;
        paired_contact_materialized_.erase(contact.lan_id);
        continue;
      }
      eligible.push_back(contact);
    }
    const auto peers = lan_->DiscoveredPeers();
    const auto reachable =
        lan::ReachablePairedContacts(eligible, peers, own_lan_id);
    for (const auto& entry : reachable) {
      const auto previous =
          paired_contact_materialized_.find(entry.contact.lan_id);
      if (previous != paired_contact_materialized_.end() &&
          previous->second.address == entry.address &&
          previous->second.port == entry.port &&
          previous->second.name == entry.contact.name)
        continue;
      const Thumbnail::LanTarget target{entry.address,
                                        entry.contact.lan_id, entry.port};
      const int result = thumbnail_->SavePairedContact(
          entry.contact.public_key, entry.contact.introduced_by,
          entry.contact.name, target);
      if (result > 0) {
        paired_contact_materialized_[entry.contact.lan_id] =
            {entry.address, entry.contact.name, entry.port};
        reload_recent_connections_ = true;
        LOG_INFO("Paired contact {} is reachable at {}:{}",
                 entry.contact.lan_id, entry.address, entry.port);
      } else if (result == 0) {
        paired_contact_materialized_[entry.contact.lan_id] =
            {entry.address, entry.contact.name, entry.port};
      }
    }
  }

  // 3. Advance the challenge/response handshake for every connected direct
  // peer. Contact contents are only placed in a response after a per-session
  // identity proof and matching challenge nonce.
  std::vector<std::pair<std::string, bool>> peers;
  {
    std::shared_lock lock(connection_status_mutex_);
    for (const auto& [id, status] : connection_status_)
      if (IsDirectControllerId(id) &&
          status == MiniRtcConnectionStatus::MiniRtcConnectionConnected)
        peers.emplace_back(id, false);
  }
  {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, props] : remote_sessions_) {
      if (!props || !props->lan_session_ || props->closing_) continue;
      if (props->connection_status_ !=
          MiniRtcConnectionStatus::MiniRtcConnectionConnected)
        continue;
      peers.emplace_back(id, true);
    }
  }
  for (const auto& [id, controller_side] : peers)
    TickPairedContactsPeer(id, controller_side);
}

void GuiRuntime::TickPairedContactsPeer(const std::string& id,
                                        bool controller_side) {
  if (!paired_contacts_ || !trusted_devices_ || !lan_) return;
  const auto now = Clock::now();
  const bool external_identity =
      controller_side ? false : PairedContactsPeerIdentityVerified(id, false);
  std::string challenge_nonce;
  std::string response_nonce;
  bool start_challenge = false;
  bool send_response = false;
  {
    std::lock_guard lock(paired_contacts_mutex_);
    const auto it = paired_contacts_peers_.find(id);
    if (it == paired_contacts_peers_.end()) return;
    auto& peer = it->second;
    if (!peer.handshake.remote_supports() && !peer.ever_verified) return;
    const auto generation = paired_contacts_generation_;
    if (peer.exchange_generation != generation) {
      peer.handshake.ExpireChallenge();
      peer.exchange_generation = generation;
      peer.next_challenge = now;
    }
    if (peer.handshake.challenge_outstanding()) {
      const bool retry_due = !peer.handshake.response_accepted() &&
                             now >= peer.challenge_deadline;
      if (now >= peer.next_challenge || retry_due) {
        peer.handshake.ExpireChallenge();
        peer.next_challenge =
            peer.handshake.remote_supports() ? now : now + kRefreshInterval;
      }
    }
    if (!peer.handshake.challenge_outstanding() && now >= peer.next_challenge &&
        (controller_side || external_identity)) {
      try {
        const auto nonce = lan::RandomHex(16);
        const auto started = peer.handshake.StartChallenge(nonce);
        if (started) {
          challenge_nonce = *started;
          start_challenge = true;
        }
      } catch (const std::exception& error) {
        LOG_WARN("Cannot create paired contact challenge: {}", error.what());
        peer.next_challenge = now + kRefreshInterval;
      }
    }
    const bool identity_verified =
        controller_side ? peer.handshake.peer_verified() : external_identity;
    if (peer.handshake.ResponseDue(identity_verified, !controller_side) &&
        now >= peer.next_response) {
      response_nonce = peer.handshake.peer_challenge_nonce();
      send_response = true;
    }
  }
  if (start_challenge) {
    const bool sent = SendPairedContactsChallenge(id);
    std::lock_guard lock(paired_contacts_mutex_);
    const auto it = paired_contacts_peers_.find(id);
    if (it != paired_contacts_peers_.end()) {
      auto& peer = it->second;
      if (peer.handshake.challenge_nonce() == challenge_nonce) {
        if (sent) {
          peer.challenge_deadline = now + kChallengeTimeout;
          peer.next_challenge = now + kRefreshInterval;
        } else {
          peer.handshake.ExpireChallenge();
          peer.next_challenge = now + kChallengeRetry;
        }
      }
    }
  }
  if (send_response) {
    const bool sent = SendPairedContactsResponse(id, response_nonce);
    std::lock_guard lock(paired_contacts_mutex_);
    const auto it = paired_contacts_peers_.find(id);
    if (it != paired_contacts_peers_.end()) {
      auto& peer = it->second;
      if (peer.handshake.peer_challenge_nonce() == response_nonce) {
        if (sent) peer.handshake.MarkResponseSent();
        peer.next_response = now + kResponseRetry;
      }
    }
  }
}

bool GuiRuntime::SendPairedContactsPayload(const std::string& id,
                                           const std::string& payload) {
  if (!lan_) return false;
  if (auto props = FindRemoteSession(id)) {
    if (!props->lan_session_ || !props->peer_ || !props->peer_events_ ||
        props->closing_ ||
        props->connection_status_ !=
            MiniRtcConnectionStatus::MiniRtcConnectionConnected)
      return false;
    auto events = props->peer_events_;
    auto callback = events->EnterCallback();
    if (!callback || !events->DataAllowed()) return false;
    const auto wire = events->WireId(id);
    return PeerSendReliableDataFrameToPeer(
               props->peer_, payload.data(), payload.size(),
               control_data_label_.c_str(), wire.data(), wire.size()) == 0;
  }
  return SendControllerData(id, payload.data(), payload.size(),
                            control_data_label_.c_str()) == 0;
}

bool GuiRuntime::SendPairedContactsChallenge(const std::string& id) {
  std::string nonce;
  uint64_t revision;
  {
    std::lock_guard lock(paired_contacts_mutex_);
    const auto it = paired_contacts_peers_.find(id);
    if (it == paired_contacts_peers_.end() ||
        !it->second.handshake.challenge_outstanding())
      return false;
    nonce = it->second.handshake.challenge_nonce();
    revision = it->second.exchange_generation;
  }
  const auto payload =
      nlohmann::json{{"type", lan::kPairedContactsChallengeType},
                     {"version", lan::kPairedContactsVersion},
                     {"revision", revision},
                     {"nonce", nonce}}
          .dump();
  return SendPairedContactsPayload(id, payload);
}

bool GuiRuntime::SendPairedContactsResponse(const std::string& id,
                                            const std::string& nonce) {
  if (!paired_contacts_ || !trusted_devices_ || !lan_) return false;
  if (!lan::IsLowerHex(nonce, 16)) return false;
  const auto own_public_key = trusted_devices_->PublicKey();
  const auto own_lan_id = lan_->identity().id();
  if (!lan::IsLowerHex(own_lan_id, 16) ||
      !lan::IsLowerHex(own_public_key, 32))
    return false;
  lan::PairedContactBundle bundle;
  bundle.sender_public_key = own_public_key;
  bundle.sender_lan_id = own_lan_id;
  bundle.sender_name = SafeLabel(GetHostName());
  bundle.issued_at = UnixSeconds();
  bundle.nonce = nonce;
  const auto devices = trusted_devices_->List();
  bundle.contacts.reserve(devices.size());
  {
    std::lock_guard lock(paired_contacts_mutex_);
    for (const auto& device : devices) {
      if (device.public_key == own_public_key) continue;
      const auto it = known_lan_ids_.find(device.public_key);
      const auto& lan_id = it == known_lan_ids_.end() ? device.device_id : it->second;
      if (!lan::IsLowerHex(lan_id, 16) || lan_id == own_lan_id) continue;
      bundle.contacts.push_back({lan_id, device.public_key, SafeLabel(device.name), {}, 0});
    }
  }
  std::string error;
  const auto payload = lan::BuildSignedPairedContacts(
      bundle,
      [this](std::string_view transcript) {
        return trusted_devices_->Sign(transcript);
      },
      &error);
  if (payload.empty()) {
    LOG_WARN("Cannot build paired contact response: {}", error);
    return false;
  }
  return SendPairedContactsPayload(id, payload);
}

bool GuiRuntime::SendPairedContactsOptOut(const std::string& id) {
  if (!trusted_devices_) return false;
  lan::PairedContactOptOut opt_out;
  opt_out.sender_public_key = trusted_devices_->PublicKey();
  opt_out.issued_at = UnixSeconds();
  try {
    opt_out.nonce = lan::RandomHex(16);
  } catch (const std::exception&) {
    return false;
  }
  std::string error;
  const auto payload = lan::BuildSignedPairedContactOptOut(
      opt_out,
      [this](std::string_view transcript) {
        return trusted_devices_->Sign(transcript);
      },
      &error);
  if (payload.empty()) {
    LOG_WARN("Cannot build paired contact opt-out: {}", error);
    return false;
  }
  return SendPairedContactsPayload(id, payload);
}

}  // namespace crossdesk

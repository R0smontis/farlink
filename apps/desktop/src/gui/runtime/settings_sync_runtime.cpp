/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "runtime/gui_runtime.h"

#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/headless/headless_console.h"
#endif
#ifdef _WIN32
#include "interactive_desktop.h"
#endif

namespace crossdesk {
namespace {
using namespace settings_sync;
static_assert(kMaxSnapshotBytes == ConfigCenter::kMaxPortablePreferencesBytes);

#ifdef _WIN32
std::string_view RelayBytes(const nlohmann::json& message) {
  const auto& bytes = message.at("bytes").get_binary();
  if (bytes.empty()) return {};
  return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

nlohmann::json SnapshotBytes(std::string_view bytes) {
  return nlohmann::json::binary(std::vector<uint8_t>(bytes.begin(), bytes.end()));
}
#endif
}  // namespace

bool GuiRuntime::SettingsSyncAvailable() const {
#if defined(__OHOS__)
  return false;
#elif defined(__linux__)
  return !HeadlessConsole::Instance().active();
#elif defined(_WIN32)
  return !unattended_host_ || (local_gui_ready_ && local_gui_settings_sync_);
#else
  return UserSessionFeaturesAvailable();
#endif
}

bool GuiRuntime::CanRequestSettingsSync(const RemoteSession& session) const {
  return SettingsSyncAvailable() && session.peer_ && !session.closing_ &&
         session.control_mouse_ && !session.watch_only_ && !session.view_only_locked_ &&
         session.supports_settings_sync_ &&
         session.connection_status_ == MiniRtcConnectionStatus::MiniRtcConnectionConnected &&
         session.net_traffic_stats_.SrtpActive();
}

bool GuiRuntime::SendSettingsSyncFrame(RemoteSession& session, const Frame& frame) {
  if (!session.peer_ || !session.peer_events_ || session.closing_ ||
      session.connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected ||
      !session.net_traffic_stats_.SrtpActive())
    return false;
  const auto events = session.peer_events_;
  const auto lease = events->EnterCallback();
  if (!lease || !events->DataAllowed()) return false;
  const auto bytes = Encode(frame);
  if (bytes.empty()) return false;
  const auto id = events->WireId(session.remote_id_);
  return PeerSendReliableDataFrameToPeer(session.peer_, bytes.data(), bytes.size(),
      kSettingsSyncStream, id.data(), id.size()) == 0;
}

void GuiRuntime::CancelSettingsSync(RemoteSession& session) {
  std::optional<Frame> cancel;
  {
    std::lock_guard lock(session.settings_sync_mutex_);
    cancel = session.settings_sync_.Cancel();
  }
  if (cancel) SendSettingsSyncFrame(session, *cancel);
}

void GuiRuntime::HandleSettingsSyncFrame(const std::string& id, PeerEventHandler* source,
                                         std::string_view data) {
  const auto frame = Decode(data);
  if (!frame) return;
  const auto now = Clock::now();
  if (auto viewer = FindRemoteSession(id)) {
    if (viewer->peer_events_.get() != source || viewer->closing_ ||
        viewer->watch_only_ || viewer->view_only_locked_ ||
        !viewer->supports_settings_sync_ ||
        viewer->connection_status_ != MiniRtcConnectionStatus::MiniRtcConnectionConnected ||
        !viewer->net_traffic_stats_.SrtpActive())
      return;
    std::lock_guard lock(viewer->settings_sync_mutex_);
    viewer->settings_sync_.Receive(*frame, now);
    return;
  }
  if (!IsAuthorizedController(id) || !PortForwardSessionSecure(id)) return;
  const auto events = ControllerEvents(id);
  if (events.get() != source) return;
  std::optional<Code> rejection;
  {
    std::lock_guard lock(host_settings_sync_mutex_);
    auto& pending = host_settings_sync_;
    const bool same_request = pending && pending->remote_id == id &&
        pending->source == events && pending->offer.id == frame->id;
    if (auto offer = Offer::Begin(*frame)) {
      if (!SettingsSyncAvailable()) {
        rejection = Code::unavailable;
      } else if (pending || now < next_settings_offer_) {
        if (!same_request) rejection = Code::busy;
      } else {
        pending.emplace(HostSettingsOffer{id, events, std::move(*offer), now + kOfferTimeout});
        next_settings_offer_ = now + kSettingsOfferCooldown;
      }
    } else if (same_request && !pending->withdrawn && now < pending->deadline) {
      if (frame->kind == Kind::cancel) {
        pending->withdrawn = true;
      } else if ((frame->kind == Kind::chunk || frame->kind == Kind::last_chunk) &&
                 !pending->offer.Ready() && !pending->offer.Append(*frame)) {
        pending->withdrawn = true;
        rejection = Code::invalid;
      }
    }
  }
  if (rejection) {
    const auto reply = Encode({Kind::result, frame->id, *rejection, {}});
    SendControllerData(id, reply.data(), reply.size(), kSettingsSyncStream);
  }
}

void GuiRuntime::WithdrawSettingsSync(const std::string& id, PeerEventHandler* source) {
  std::lock_guard lock(host_settings_sync_mutex_);
  if (host_settings_sync_ && host_settings_sync_->remote_id == id &&
      host_settings_sync_->source.get() == source)
    host_settings_sync_->withdrawn = true;
}

bool GuiRuntime::SettingsSyncControllerLive(const HostSettingsOffer& pending) {
  if (pending.withdrawn || ControllerEvents(pending.remote_id) != pending.source ||
      !pending.source->DataAllowed() || !IsAuthorizedController(pending.remote_id))
    return false;
#ifdef _WIN32
  // Mirrored offers only arrive on the authenticated local pipe. The service
  // enforced RTC admission before leasing the prompt to this frontend.
  if (managed_host_frontend_ && !pending.source->IsDirect()) {
    if (!pending.relay_epoch || GetTickCount64() >= pending.relay_until) return false;
    std::lock_guard lock(local_host_state_mutex_);
    const auto it = mirrored_controllers_.find(pending.remote_id);
    return it != mirrored_controllers_.end() && it->second == pending.relay_epoch;
  }
#endif
  return PortForwardSessionSecure(pending.remote_id);
}

bool GuiRuntime::SendSettingsSyncReply(const HostSettingsOffer& pending,
                                      Code code, std::string_view snapshot) {
#ifdef _WIN32
  if (managed_host_frontend_ && pending.relay_epoch) {
    return SendLocalHostCommand({{"op", "settings_sync_result"},
        {"id", pending.remote_id}, {"epoch", pending.relay_epoch},
        {"until", pending.relay_until},
        {"request", pending.offer.id}, {"code", static_cast<uint8_t>(code)},
        {"bytes", SnapshotBytes(snapshot)}});
  }
#endif
  const auto send = [&](const Frame& frame) {
    const auto wire = Encode(frame);
    return SendControllerData(pending.remote_id, wire.data(), wire.size(),
                              kSettingsSyncStream) == 0;
  };
  if (code == Code::ok && pending.offer.direction == Kind::pull)
    return SendSnapshot(pending.offer.id, snapshot, send);
  return send({Kind::result, pending.offer.id, code, {}});
}

#ifdef _WIN32
void GuiRuntime::PollSettingsSyncRelay() {
  std::lock_guard lock(host_settings_sync_mutex_);
  if (!host_settings_sync_) return;
  auto& pending = *host_settings_sync_;
  const auto now = Clock::now();
  const bool live = SettingsSyncControllerLive(pending);
  if (pending.relay_until) {
    // Leave the service gate closed for the entire lease even if the transport
    // drops or the GUI detaches. A stale window must never become remotely
    // clickable before its decision handler has lost authority.
    if (GetTickCount64() < pending.relay_until) {
      if (!live && !pending.relay_withdrawal_sent) {
        pending.relay_withdrawal_sent = SendLocalHostCommand({
            {"op", "settings_sync_withdraw"}, {"id", pending.remote_id},
            {"epoch", pending.relay_epoch}, {"request", pending.offer.id},
            {"until", pending.relay_until}});
      }
      return;
    }
  } else if (live && now < pending.deadline && SettingsSyncAvailable() &&
             IsCurrentSessionUserDesktopActive()) {
    if (!pending.offer.Ready()) return;
    remote_input_.SetPaused(true);
    if (!remote_input_.PauseDrained()) return;
    if (pending.input_drained_at == Clock::time_point{}) pending.input_drained_at = now;
    if (now < pending.input_drained_at + kSettingsConsentSettle) return;
    uint64_t epoch = 0;
    {
      std::lock_guard state_lock(local_host_state_mutex_);
      const auto it = local_controller_info_.find(pending.remote_id);
      if (it != local_controller_info_.end()) epoch = it->second.value("epoch", uint64_t{0});
    }
    if (epoch) {
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
          pending.deadline - now).count();
      const uint64_t until = GetTickCount64() + remaining;
      const auto snapshot = pending.offer.TakeSnapshot();
      if (SendLocalHostCommand({{"op", "settings_sync_offer"}, {"id", pending.remote_id},
          {"epoch", epoch}, {"request", pending.offer.id}, {"until", until},
          {"push", pending.offer.direction == Kind::push}, {"bytes", SnapshotBytes(snapshot)}})) {
        pending.relay_epoch = epoch;
        pending.relay_until = until;
        return;
      }
    }
  }
  if (live)
    SendSettingsSyncReply(pending, now >= pending.deadline || pending.relay_until
                                      ? Code::expired : Code::unavailable);
  host_settings_sync_.reset();
  next_settings_offer_ = now + kSettingsOfferCooldown;
  remote_input_.SetPaused(false);
}

void GuiRuntime::HandleSettingsSyncRelay(const nlohmann::json& message) {
  const auto& op = message.at("op");
  const auto& id = message.at("id").get_ref<const std::string&>();
  const auto epoch = message.at("epoch").get<uint64_t>();
  const auto request = message.at("request").get<uint32_t>();
  const auto until = message.at("until").get<uint64_t>();
  if (!epoch || !request || !until) return;
  if (managed_host_frontend_ && op == "settings_sync_withdraw") {
    std::lock_guard lock(host_settings_sync_mutex_);
    if (auto& pending = host_settings_sync_;
        pending && pending->remote_id == id && pending->relay_epoch == epoch &&
        pending->offer.id == request && pending->relay_until == until)
      pending->withdrawn = true;
    return;
  }
  const auto snapshot = RelayBytes(message);
  if (snapshot.size() > kMaxSnapshotBytes) return;
  if (unattended_host_ && op == "settings_sync_result") {
    std::lock_guard lock(host_settings_sync_mutex_);
    if (!host_settings_sync_) return;
    const auto& pending = *host_settings_sync_;
    if (pending.remote_id != id || pending.relay_epoch != epoch ||
        pending.offer.id != request || pending.relay_until != until || GetTickCount64() >= until)
      return;
    const auto code = message.at("code").get<unsigned>();
    if (code > static_cast<unsigned>(Code::expired) ||
        (snapshot.empty() == (code == 0 && pending.offer.direction == Kind::pull)))
      return;
    if (SettingsSyncControllerLive(pending))
      SendSettingsSyncReply(pending, static_cast<Code>(code), snapshot);
    host_settings_sync_.reset();
    next_settings_offer_ = Clock::now() + kSettingsOfferCooldown;
    remote_input_.SetPaused(false);
    return;
  }
  if (!managed_host_frontend_ || op != "settings_sync_offer") return;
  const auto ticks = GetTickCount64();
  const bool push = message.at("push").get<bool>();
  if (until <= ticks || push == snapshot.empty()) return;
  const auto now = Clock::now();
  auto offer = Offer::Begin({push ? Kind::push : Kind::pull, request, Code::ok, {}});
  if (push && !SendSnapshot(request, snapshot, [&](const Frame& frame) { return offer->Append(frame); }))
    return;
  HostSettingsOffer relayed{id, ControllerEvents(id), std::move(*offer),
      now + std::chrono::milliseconds(until - ticks)};
  relayed.relay_epoch = epoch;
  relayed.relay_until = until;
  if (!relayed.source || !SettingsSyncControllerLive(relayed)) return;
  std::lock_guard lock(host_settings_sync_mutex_);
  if (host_settings_sync_) {
    SendSettingsSyncReply(relayed, Code::busy);
    return;
  }
  host_settings_sync_.emplace(std::move(relayed));
}
#endif

}  // namespace crossdesk

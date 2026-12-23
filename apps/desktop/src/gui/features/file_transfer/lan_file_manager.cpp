#include "features/file_transfer/file_transfer_manager.h"

#include <algorithm>
#include <chrono>

#include "features/file_transfer/shell_drag_controller.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"

namespace crossdesk {
using namespace std::chrono_literals;

void FileTransferManager::StopStreamsLocked(PeerEventHandler* handler, const std::string& remote) {
  for (const auto& [key, state] : routes_) {
    if (key.first != handler || (!remote.empty() && key.second != remote)) continue;
    for (const auto& [id, reader] : state.readers)
      if (auto stream = reader->stream.lock()) stream->Stop();
    for (const auto& [id, writer] : state.writers)
      if (auto link = writer.link.lock()) link->Stop();
  }
  for (auto& [id, sender] : senders_)
    if (sender.handler.get() == handler && (remote.empty() || sender.remote == remote))
      sender.link->Stop();
}

void FileTransferManager::NoteLanRoute(PeerEventHandler* handler, const std::string& remote,
                                       std::string_view local, std::string_view peer, bool encrypted) {
  if (remote.empty() || !handler || !handler->DataAllowed() || stopping_) return;
  const auto route = file_transfer::LanRoute::FromEndpoints(local, peer);
  std::lock_guard lock(sessions_mutex_);
  const auto closed = disconnected_.find(handler);
  if (stopping_ || (closed != disconnected_.end() &&
      (closed->second.count("") || closed->second.count(remote)))) return;
  const RouteKey key{handler, remote};
  auto& state = routes_[key];
  const auto previous = state.negotiation.route;
  state.negotiation.UpdateRoute(route, encrypted);
  if (previous == state.negotiation.route) return;
  if (previous && *previous) StopStreamsLocked(handler, remote);
  state.retry_after = {};
  route_ready_.notify_all();
}

std::shared_ptr<file_transfer::LanSend> FileTransferManager::OpenScopedSend(
    PeerEventHandler* handler, const std::string& remote, const file_transfer::SendState& file,
    file_transfer::LanTarget target) {
  if (stopping_ || !target.token || file.total < file_transfer::LanFileStream::kMinBytes) return {};
  const auto props = owner_.FindRemoteSession(remote);
  const auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  const auto ticket = props ? 0 : owner_.HostFileTransferTicket(remote);
  if (!events || events.get() != handler || (!props && !ticket) || !CanTransfer(handler, remote, ticket))
    return {};
  auto link = std::make_shared<file_transfer::LanSend>();
  StartLanSend({events, ticket}, remote, link, file, target);
  return link->Active() ? link : nullptr;
}

void FileTransferManager::StartLanSend(const BrowserPeer& peer, const std::string& remote,
    const std::shared_ptr<file_transfer::LanSend>& link, const file_transfer::SendState& file,
    file_transfer::LanTarget target) {
  if (file.total < file_transfer::LanFileStream::kMinBytes) return;
  const RouteKey key{peer.events.get(), remote};
  file_transfer::LanRoute route;
  {
    std::unique_lock lock(sessions_mutex_);
    // Give the first stats tick time to arrive. Known legacy and non-LAN
    // sessions skip the wait even if the other report is missing.
    if (file.total >= 16 * 1024 * 1024 && target.kind == file_transfer::LanTarget::File) {
      route_ready_.wait_for(lock, file_transfer::kLanReportWait, [&] {
        const auto it = routes_.find(key);
        return stopping_ || link->Stopped() ||
               (it != routes_.end() && !it->second.negotiation.Pending());
      });
    }
    const auto it = routes_.find(key);
    if (stopping_ || link->Stopped() || it == routes_.end() || !it->second.negotiation.Ready() ||
        file_transfer::Session::Clock::now() < it->second.retry_after) return;
    auto& writers = it->second.writers;
    std::erase_if(writers, [](const auto& entry) { return entry.second.link.expired(); });
    if (!writers.try_emplace(file.id, RouteState::Writer{link, peer.host_ticket}).second) return;
    route = *it->second.negotiation.route;
  }
  const auto props = peer.host_ticket ? nullptr : owner_.FindRemoteSession(remote);
  link->Start(route, file, [&](const auto& message) {
    return CanTransfer(peer.events.get(), remote, peer.host_ticket) &&
           SendBrowserFrame(*peer.events, props, remote, message, peer.host_ticket);
  }, target);
  // Avoid a connection timeout per item in a folder when TCP is blocked.
  if (!link->Active() && !link->Stopped()) {
    std::lock_guard lock(sessions_mutex_);
    const auto it = routes_.find(key);
    if (it != routes_.end() && it->second.negotiation.route == route)
      it->second.retry_after = file_transfer::Session::Clock::now() + 10s;
  }
  LOG_DEBUG("File transfer {} selected {}", file.id, link->Active() ? "LAN TLS" : "RTC");
}

bool FileTransferManager::HandleLanControl(const char* data, size_t size,
                                          PeerEventHandler* handler, const std::string& remote) {
  using Json = nlohmann::json;
  if (!data || size > 512 ||
      std::string_view(data, size).find(file_transfer::kLanFileType) == std::string_view::npos)
    return false;
  const auto j = Json::parse(data, data + size, nullptr, false);
  if (!j.is_object() || j.value("type", Json{}) != file_transfer::kLanFileType) return false;
  if (stopping_ || owner_.unattended_host_ || !j.value("id", Json{}).is_number_unsigned() ||
      j.at("id").get<uint64_t>() > UINT32_MAX) return true;
  const auto props = owner_.FindRemoteSession(remote);
  const auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  const auto ticket = props ? 0 : owner_.HostFileTransferTicket(remote);
  if (!events || events.get() != handler || (!props && !ticket) ||
      !CanTransfer(handler, remote, ticket)) return true;
  if (j.value("op", Json{}) == "offer") {
    if (auto offer = file_transfer::LanOffer::Parse(j))
      StartLanReader(*offer, {events, ticket}, remote, props);
  } else {
    std::lock_guard lock(sessions_mutex_);
    const auto state = routes_.find({handler, remote});
    if (state == routes_.end()) return true;
    const auto& writers = state->second.writers;
    const auto it = writers.find(j.at("id").get<uint32_t>());
    if (it != writers.end() && it->second.ticket == ticket) {
      if (auto link = it->second.link.lock()) link->Reply(j);
      wake_.notify_all();
    }
  }
  return true;
}

void FileTransferManager::StartLanReader(const file_transfer::LanOffer& offer,
    const BrowserPeer& peer, const std::string& remote, const std::shared_ptr<RemoteSession>& props) {
  const RouteKey key{peer.events.get(), remote};
  auto slot = std::make_shared<RouteState::Reader>();
  std::lock_guard workers(workers_mutex_);
  if (stopping_) return;
  std::erase_if(workers_, [](auto& w) { return w.wait_for(0s) == std::future_status::ready; });
  if (workers_.size() >= 24) return;
  // Reserve before starting the worker. No certificate generation, socket
  // operation, disk write or transfer callback runs on the RTC thread.
  {
    std::lock_guard lock(sessions_mutex_);
    auto it = routes_.find(key);
    if (it == routes_.end() || (!it->second.negotiation.Ready() &&
                                !it->second.negotiation.Pending())) return;
    auto& readers = it->second.readers;
    if (readers.size() >= 8 || !readers.try_emplace(offer.id, slot).second) return;
  }
  const auto release = [this, key, id = offer.id, slot] {
    std::lock_guard lock(sessions_mutex_);
    const auto it = routes_.find(key);
    if (it == routes_.end()) return;
    auto& readers = it->second.readers;
    const auto found = readers.find(id);
    if (found != readers.end() && found->second == slot) readers.erase(found);
  };
  try {
    workers_.push_back(std::async(std::launch::async, [this, peer, remote, props, key, offer, slot, release] {
      auto run = [&] {
        // The sender may get its first SRTP tick before us. Wait off the
        // RTC callback and never attach an old offer to a reconnected peer.
        const auto current = [&]() -> RouteState* {
          const auto it = routes_.find(key);
          if (it == routes_.end()) return nullptr;
          auto& readers = it->second.readers;
          const auto entry = readers.find(offer.id);
          return entry != readers.end() && entry->second == slot ? &it->second : nullptr;
        };
        file_transfer::LanRoute route;
        {
          std::unique_lock lock(sessions_mutex_);
          route_ready_.wait_for(lock, file_transfer::kLanReportWait, [&] {
            const auto* state = current();
            return stopping_ || !state || !state->negotiation.Pending();
          });
          const auto* state = current();
          if (stopping_ || !state || !state->negotiation.Ready()) return;
          route = *state->negotiation.route;
        }
        std::shared_ptr<file_transfer::LanFileStream> stream = file_transfer::LanFileStream::Create(route);
        if (!stream || stopping_) return;
        {
          std::lock_guard lock(sessions_mutex_);
          const auto* state = current();
          if (!state || !state->negotiation.Ready() || state->negotiation.route != route) return;
          slot->stream = stream;
        }
        file_transfer::Deliver deliver;
        if (offer.target.kind == file_transfer::LanTarget::Drag) {
          if (shell_drag_) deliver = shell_drag_->LanReceiver(peer.events.get(), remote,
              offer.target.token, offer.id, offer.total);
        } else if (offer.target.kind == file_transfer::LanTarget::Paste) {
          deliver = owner_.clipboard_.LanReceiver(peer.events.get(), remote, offer.target.token,
                                                  offer.id, offer.total);
        } else if (auto receiver = ReceiverFor(peer.events.get(), remote, peer.host_ticket)) {
          deliver = [receiver](const char* data, size_t size) { return receiver->OnData(data, size); };
        }
        if (!deliver) return;
        offer.Receive(*stream, [&](const auto& message) {
          return !stopping_ && CanTransfer(peer.events.get(), remote, peer.host_ticket) &&
              SendBrowserFrame(*peer.events, props, remote, message, peer.host_ticket);
        }, [&](const char* bytes, size_t size) {
          auto callback = peer.events->EnterCallback();
          return callback && !stopping_ && CanTransfer(peer.events.get(), remote, peer.host_ticket) &&
                 deliver(bytes, size);
        });
      };
      try { run(); } catch (const std::exception&) {}
      release();
    }));
  } catch (const std::system_error&) {
    release();
  }
}
}  // namespace crossdesk

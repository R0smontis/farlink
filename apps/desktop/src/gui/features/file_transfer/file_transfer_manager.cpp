#include "features/file_transfer/file_transfer_manager.h"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <thread>

#include "filesystem_utf8.h"
#include "gui/features/file_transfer/shell_drag_controller.h"
#include "platform/shell_file_drag.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"

#ifdef _WIN32
#include "platform/windows/input/windows_touchpad.h"
#include "interactive_desktop.h"
#endif
namespace crossdesk {
namespace {
constexpr auto kTransferRatePeriod = std::chrono::milliseconds(200);

uint32_t SmoothedRate(uint32_t previous, uint64_t current, uint64_t baseline,
                      std::chrono::steady_clock::duration elapsed) {
  if (current <= baseline) return 0;
  const auto instant = (current - baseline) * 8.0 / std::chrono::duration<double>(elapsed).count();
  return static_cast<uint32_t>((std::min)(previous ? previous * .6 + instant * .4 : instant,
      static_cast<double>((std::numeric_limits<uint32_t>::max)())));
}

bool TraceShellDrag() {
  static const bool enabled = std::getenv("FARLINK_SHELL_DRAG_DIAGNOSTICS") != nullptr;
  return enabled;
}
}  // namespace

uint64_t GuiRuntime::HostFileTransferTicket(const std::string& remote) {
  if (unattended_host_ || !config_center_ || !config_center_->HostFileTransferAllowed() ||
      devices_.IsHostScreenLocked()) return 0;
#ifdef _WIN32
  if (!IsCurrentSessionUserDesktopActive()) return 0;
#endif
  if (!TrustedControllerAllowed(remote)) return 0;
  if (remote.starts_with("lan/")) {
    const auto events = ControllerEvents(remote);
    if (!events || !events->DataAllowed()) return 0;
  }
  // The admission ticket already covers interactive file access. A second
  // prompt would leave browser and shell transfers waiting on a nonexistent
  // host dialog. Never reuse a ticket after a disconnect or local revocation.
  uint64_t ticket, transport;
  {
    std::shared_lock lock(connection_status_mutex_);
    ticket = incoming_sessions_.FileTransferTicket(remote);
    if (!ticket || !config_center_->HostFileTransferAllowed()) return 0;
    const auto& entry = *incoming_sessions_.Find(remote, ticket);
    if (!entry.watch_only) return ticket;
    transport = entry.transport;
  }
  // A watch-only viewer cannot request file access on the strength of its
  // connection alone. Only an independently verified device on that same
  // transport can use the host's trusted-device grant.
  std::lock_guard lock(controller_trust_mutex_);
  const auto it = controller_trust_.find(remote);
  if (it == controller_trust_.end() || it->second.pending || it->second.transport != transport)
    return 0;
  const auto source = it->second.VerifiedSource(trusted_devices_.get());
  const bool trusted = source == TrustedDevices::Source::Manual ||
      (source == TrustedDevices::Source::Account && AllowAccountTrust());
  return trusted ? ticket : 0;
}

bool GuiRuntime::HostFileTransferAuthorized(const std::string& remote) {
  return HostFileTransferTicket(remote) != 0;
}

int GuiRuntime::SetHostFileTransferAllowed(bool allowed) {
  if (!config_center_ || unattended_host_) return -1;
  std::vector<std::string> revoked;
  {
    std::unique_lock lock(connection_status_mutex_);
    if (config_center_->HostFileTransferAllowed() == allowed) return 0;
    if (config_center_->SetHostFileTransferAllowed(allowed) != 0) return -1;
    if (!allowed) {
      incoming_sessions_.RevokeFileTransfers();
      revoked.reserve(incoming_sessions_.rows().size());
      for (const auto& [remote, _] : incoming_sessions_.rows()) revoked.push_back(remote);
    }
  }
  if (!allowed) {
    for (const auto& remote : revoked) transfers_.RevokeHosted(remote);
    clipboard_.RevokeHostedFiles();
  }
  return 0;
}

FileTransferManager::FileTransferManager(GuiRuntime& owner)
    : owner_(owner), browser_(
        [this](const auto& remote, const auto& message) { return SendBrowser(remote, message); },
        [this](const auto& remote, const auto& path, uint32_t id) {
          const auto peer = BrowserConnection(remote, browser_.WorkerGeneration());
          if (!peer.events) return false;
          const auto props = peer.host_ticket ? nullptr : owner_.FindRemoteSession(remote);
          if (!peer.host_ticket && (!props || props->peer_events_ != peer.events)) return false;
          return ProcessSelectedFile(path, props, owner_.file_label_, remote, id, peer.host_ticket);
        },
        [this](const auto& remote, uint32_t id, const auto& directory) {
          const auto peer = BrowserConnection(remote, browser_.WorkerGeneration());
          const auto receiver = ReceiverFor(peer.events.get(), remote, peer.host_ticket);
          return receiver && receiver->ReserveDirectory(id, directory);
        },
        [this](const auto& remote, uint32_t id) {
          if (!BrowserConnection(remote, browser_.WorkerGeneration()).events) return false;
          for (const auto& info : BrowserTransfers(remote))
            if (!info.receiving && info.file_id == id) return CancelSend(id);
          return false;
        }, [this](const auto& remote, uint64_t generation) {
          return BrowserConnection(remote, generation).events != nullptr;
        }, [this](const auto& remote, uint32_t id, bool paused) {
          const auto peer = BrowserConnection(remote, browser_.WorkerGeneration());
          return peer.events && peer.host_ticket && PauseSend(remote, id, paused, true);
        }) {
  shell_drag_ = MakeShellDragController();
}
FileTransferManager::~FileTransferManager() { Shutdown(); }

std::shared_ptr<file_transfer::FilePacer> FileTransferManager::PacerFor(
    PeerEventHandler* handler, const std::string& remote) {
  if (!handler || remote.empty() || stopping_) return {};
  std::lock_guard lock(sessions_mutex_);
  const auto closed = disconnected_.find(handler);
  if (stopping_ || (closed != disconnected_.end() &&
      (closed->second.count("") || closed->second.count(remote)))) return {};
  return routes_[{handler, remote}].pacer;
}

void FileTransferManager::Shutdown() {
  std::vector<std::future<void>> workers;
  {
    std::lock_guard lock(workers_mutex_);
    stopping_ = true;
    workers.swap(workers_);
  }
  {
    std::lock_guard lock(sessions_mutex_);
    for (auto& [id, sender] : senders_) {
      sender.link->Stop();
      sender.session->Cancel();
    }
    for (auto& [key, state] : routes_) {
      for (auto& [id, writer] : state.writers)
        if (auto link = writer.link.lock()) link->Stop();
      for (auto& [id, reader] : state.readers)
        if (auto stream = reader->stream.lock()) stream->Stop();
    }
    routes_.clear();
    route_ready_.notify_all();
    for (auto& [handler, peers] : receivers_)
      for (auto& [id, receiver] : peers) receiver.session->Cancel();
    receivers_.clear();
  }
  wake_.notify_all();
  if (shell_drag_) shell_drag_->Stop();
  browser_.Stop();
  for (auto& worker : workers) worker.wait();
}

FileTransferManager::FileTransferState& FileTransferManager::global_state() { return global_state_; }
FileTransferManager::FileTransferState& FileTransferManager::received_state() { return received_state_; }
FileTransferManager::FileTransferState& FileTransferManager::state_for(const std::shared_ptr<RemoteSession>& props) {
  return props ? props->file_transfer_ : global_state_;
}

bool FileTransferManager::ProcessSelectedFile(const std::string& path,
    const std::shared_ptr<RemoteSession>& props, const std::string& file_label,
    const std::string& remote_id, uint32_t file_id, uint64_t host_ticket) {
  if (path.empty() || stopping_ || (props && (props->closing_ || props->watch_only_ ||
                                              props->view_only_locked_))) return false;
  if (props && host_ticket) return false;
  const auto generation = props ? 0 : browser_.Generation(remote_id);
  const auto ticket = props ? 0 : owner_.HostFileTransferTicket(remote_id);
  if (!props && (!ticket || (host_ticket && host_ticket != ticket))) return false;
  const auto file_path = PathFromUtf8(path);
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file_path, ec)) return false;
  const auto size = std::filesystem::file_size(file_path, ec);
  if (ec) return false;
  auto& state = state_for(props);
  // Allocate once at enqueue time so queued and active notifications keep the
  // same identity, including repeated sends of the same path.
  const auto id = file_id ? file_id : file_transfer::Session::NextFileId();
  {
    std::lock_guard lock(state.file_transfer_list_mutex_);
    FileTransferState::FileTransferInfo info;
    const auto name = file_path.filename().u8string();
    info.file_name.assign(name.begin(), name.end());
    info.remote_id = props ? props->remote_id_ : remote_id;
    info.file_path = file_path; info.file_size = size;
    info.file_id = id;
    info.status = FileTransferState::FileTransferStatus::Queued;
    state.file_transfer_list_.push_back(std::move(info));
  }
  {
    std::lock_guard lock(state.file_queue_mutex_);
    state.file_send_queue_.push({file_path, file_label, props ? props->remote_id_ : remote_id,
                                 id, generation, ticket});
  }
  ProcessQueue(props);
  return true;
}

void FileTransferManager::ProcessQueue(std::shared_ptr<RemoteSession> props) {
  std::lock_guard workers_lock(workers_mutex_);
  auto& state = state_for(props);
  constexpr unsigned kMaxOpenSends = 8;
  if (stopping_ || state.active_sends_ || state.held_sends_ >= kMaxOpenSends) return;
  FileTransferState::QueuedFile file;
  {
    std::scoped_lock lock(state.file_queue_mutex_, state.file_transfer_list_mutex_);
    auto& queue = state.file_send_queue_;
    if (queue.empty()) return;
    std::set<uint32_t> paused;
    for (const auto& info : state.file_transfer_list_)
      if (info.paused && info.status == FileTransferState::FileTransferStatus::Queued)
        paused.insert(info.file_id);
    auto remaining = queue.size();
    while (remaining && paused.count(queue.front().file_id)) {
      queue.push(std::move(queue.front()));
      queue.pop();
      --remaining;
    }
    if (!remaining) return;
    file = std::move(queue.front());
    queue.pop();
    ++state.active_sends_;
  }
  std::erase_if(workers_, [](auto& worker) {
    return worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
  });
  workers_.push_back(std::async(std::launch::async, [this, props, file] {
    auto& state = state_for(props);
    const auto id = file.file_id;
    MiniRtcPeerPtr* peer;
    std::shared_ptr<PeerEventHandler> events;
    {
      std::shared_lock lock(owner_.remote_sessions_mutex_);
      peer = props ? props->peer_ : owner_.peer_;
      events = props ? props->peer_events_ : owner_.peer_events_;
    }
    if (!props && file.remote_id.rfind("lan/", 0) == 0) {
      events = owner_.ControllerEvents(file.remote_id);
      peer = events ? events->DirectPeer() : nullptr;
    }
    auto allowed = [this, props, &file] {
      return props ? !props->closing_ && !props->watch_only_ && !props->view_only_locked_
                   : owner_.HostFileTransferTicket(file.remote_id) == file.host_ticket &&
                         browser_.Generation(file.remote_id) == file.host_generation;
    };
    auto link = std::make_shared<file_transfer::LanSend>();
    auto session = std::make_shared<file_transfer::Session>(
        [this, peer, events, file, props, link](const char*, const char* data, size_t size) {
          if (!peer || !events || (props ? props->closing_ || props->watch_only_ ||
                                             props->view_only_locked_
                                        : owner_.HostFileTransferTicket(file.remote_id) != file.host_ticket ||
                                              browser_.Generation(file.remote_id) != file.host_generation))
            return -1;
          auto callback = events->EnterCallback();
          if (!callback || !events->DataAllowed()) return -1;
          if (link->Write(data, size)) return 0;
          const auto wire_id = events->WireId(file.remote_id);
          return PeerSendReliableDataFrameToPeer(
              peer, data, size, file.file_label.c_str(),
              wire_id.data(), wire_id.size());
        }, file_transfer::Session::Progress{});
    auto sample_time = std::chrono::steady_clock::now();
    uint64_t sample_bytes = 0;
    uint32_t rate = 0;
    bool held = false;
    bool cancelled = false;
    {
      std::lock_guard lock(state.file_transfer_list_mutex_);
      for (auto& info : state.file_transfer_list_) {
        if (info.file_id == id) {
          cancelled = info.status == FileTransferState::FileTransferStatus::Cancelled;
          if (!cancelled) info.status = FileTransferState::FileTransferStatus::Sending;
          info.file_id = id; info.sent_bytes = 0;
          break;
        }
      }
    }
    const auto name = file.file_path.filename().u8string();
    bool started = false;
    const Sender sender{session, link, events, file.remote_id, file.host_ticket};
    {
      std::lock_guard lock(sessions_mutex_);
      const auto closed = disconnected_.find(events.get());
      const bool disconnected = closed != disconnected_.end() &&
          (closed->second.count("") || closed->second.count(file.remote_id));
      if (!cancelled && !stopping_ && peer && events && events->IsActive() &&
          !disconnected && !file.remote_id.empty() && allowed()) {
        session->SetPacer(routes_[{events.get(), file.remote_id}].pacer);
        started = session->Start(file.file_path, std::string(name.begin(), name.end()),
                                 file_transfer::Session::Clock::now(), id);
        if (started) senders_.emplace(id, sender);
      }
    }
    uint64_t previous = UINT64_MAX;
    auto progress = file_transfer::SendState{id, 0, 0,
        cancelled ? file_transfer::Status::Cancelled : file_transfer::Status::Failed};
    if (cancelled && peer && events && allowed()) {
      auto callback = events->EnterCallback();
      if (callback && events->DataAllowed()) {
        // A queued browser file already reserved a destination on the peer.
        // Release that reservation even though no data chunk was ever sent.
        const auto packet = EncodeFileCancel(id, 0);
        const auto wire_id = events->WireId(file.remote_id);
        PeerSendReliableDataFrameToPeer(peer, packet.data(), packet.size(),
            file.file_label.c_str(), wire_id.data(), wire_id.size());
      }
    }
    if (started) {
      if (file.file_label == kFileStream && name.size() <= file_transfer::LanFileStream::kMaxNameBytes)
        StartLanSend({events, file.host_ticket}, file.remote_id, link, session->Snapshot());
      sample_time = std::chrono::steady_clock::now();
      std::vector<char> packet;
      uint32_t pump_iter = 0;
      bool paused = false;
      do {
        if (paused || (pump_iter++ & 7u) == 0) {
          std::lock_guard lock(state.file_transfer_list_mutex_);
          for (const auto& info : state.file_transfer_list_) if (info.file_id == id) {
            cancelled = info.status == FileTransferState::FileTransferStatus::Cancelling;
            paused = info.paused;
            break;
          }
        }
        if (paused != held && !cancelled) {
          {
            std::lock_guard lock(workers_mutex_);
            if (paused) {
              --state.active_sends_;
              ++state.held_sends_;
            } else {
              --state.held_sends_;
              ++state.active_sends_;
            }
            held = paused;
          }
          rate = 0;
          sample_time = std::chrono::steady_clock::now();
          sample_bytes = progress.acknowledged;
          if (held) ProcessQueue(props);
        }
        if (cancelled) session->CancelSend();
        else if (stopping_ || !events->IsActive()) session->Cancel();
        // Every write checks the current ticket immediately before sending.
        // Recheck here only while idle (paused, awaiting ACKs or handoff).
        const bool pumped = link->Pump(*session, packet, paused);
        if (!pumped && session->Sending() && !allowed()) session->Cancel();
        progress = session->Snapshot();
        const auto now = std::chrono::steady_clock::now();
        const auto elapsed = now - sample_time;
        const bool rate_due = elapsed >= kTransferRatePeriod;
        if (rate_due) {
          rate = paused ? 0 : SmoothedRate(rate, progress.acknowledged, sample_bytes, elapsed);
          sample_bytes = progress.acknowledged;
          sample_time = now;
        }
        if (progress.acknowledged != previous || rate_due ||
            progress.status != file_transfer::Status::Sending) {
          UpdateProgress(state, progress, rate);
          previous = progress.acknowledged;
        }
        if (progress.status != file_transfer::Status::Sending) break;
        if (!pumped) {
          std::unique_lock lock(wake_mutex_);
          wake_.wait_for(lock, std::chrono::milliseconds(paused ? 100 : 1));
        }
      } while (true);
    }
    {
      std::lock_guard lock(sessions_mutex_);
      senders_.erase(id);
    }
    {
      std::lock_guard lock(state.file_transfer_list_mutex_);
      for (auto& info : state.file_transfer_list_) if (info.file_id == id) {
        const bool cancelled = progress.status == file_transfer::Status::Cancelled ||
            info.status == FileTransferState::FileTransferStatus::Cancelled ||
            info.status == FileTransferState::FileTransferStatus::Cancelling;
        info.paused = false;
        info.status = progress.status == file_transfer::Status::Completed
            ? FileTransferState::FileTransferStatus::Completed
            : cancelled ? FileTransferState::FileTransferStatus::Cancelled
                        : FileTransferState::FileTransferStatus::Failed;
        info.rate_bps = 0;
        if (info.status == FileTransferState::FileTransferStatus::Completed) info.sent_bytes = info.file_size;
        break;
      }
    }
    {
      std::lock_guard lock(workers_mutex_);
      if (held) --state.held_sends_;
      else --state.active_sends_;
    }
    ProcessQueue(props);
  }));
}

void FileTransferManager::UpdateProgress(FileTransferState& state,
    const file_transfer::SendState& progress,
    uint32_t rate) {
  std::lock_guard lock(state.file_transfer_list_mutex_);
  for (auto& info : state.file_transfer_list_) if (info.file_id == progress.id) {
    info.sent_bytes = progress.acknowledged; info.file_size = progress.total;
    info.rate_bps = info.paused ? 0 : rate;
    break;
  }
}

bool FileTransferManager::CancelSend(uint32_t file_id) {
  using Status = FileTransferState::FileTransferStatus;
  const auto cancel = [file_id](FileTransferState& state) {
    std::lock_guard lock(state.file_transfer_list_mutex_);
    for (auto& info : state.file_transfer_list_) {
      if (info.file_id != file_id || info.receiving) continue;
      if (info.status != Status::Queued && info.status != Status::Sending) return false;
      info.paused = false;
      info.status = info.status == Status::Queued ? Status::Cancelled : Status::Cancelling;
      info.rate_bps = 0;
      return true;
    }
    return false;
  };
  bool cancelled = cancel(global_state_);
  if (!cancelled) {
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    for (const auto& [_, props] : owner_.remote_sessions_) {
      if (props && cancel(props->file_transfer_)) { cancelled = true; break; }
    }
  }
  if (cancelled) {
    std::lock_guard lock(sessions_mutex_);
    const auto it = senders_.find(file_id);
    if (it != senders_.end()) it->second.link->Stop();
    route_ready_.notify_all();
    wake_.notify_all();
  }
  return cancelled;
}

void FileTransferManager::HandleAck(const char* data, size_t size,
    PeerEventHandler* handler, const std::string& remote) {
  const auto props = owner_.FindRemoteSession(remote);
  const auto ticket = props ? 0 : owner_.HostFileTransferTicket(remote);
  if ((!props && !ticket) || !CanTransfer(handler, remote, ticket)) return;
  if (shell_drag_ && shell_drag_->HandleAck(handler, remote, data, size)) return;
  FileTransferAck ack{};
  if (!DecodeFileTransferAck(data, size, &ack)) return;
  std::shared_ptr<file_transfer::Session> session;
  {
    std::lock_guard lock(sessions_mutex_);
    const auto it = senders_.find(ack.file_id);
    if (it == senders_.end() || it->second.handler.get() != handler ||
        it->second.remote != remote || it->second.host_ticket != ticket) return;
    session = it->second.session;
  }
  session->Ack(data, size);
  wake_.notify_all();
}

void FileTransferManager::UpdateReceiveProgress(
    const file_transfer::ReceiveState& progress,
    std::unordered_map<uint32_t, size_t>& notifications,
    const std::string& remote_id) {
  using Status = FileTransferState::FileTransferStatus;
  std::lock_guard lock(received_state_.file_transfer_list_mutex_);
  auto& files = received_state_.file_transfer_list_;
  auto found = notifications.find(progress.id);
  if (found == notifications.end()) {
    FileTransferState::FileTransferInfo info;
    // Wire IDs can collide between peers or with outgoing transfers. Give each
    // reception a local notification identity from the same allocator as sends.
    info.file_id = file_transfer::Session::NextFileId();
    info.remote_id = remote_id;
    info.receiving = true;
    info.wire_file_id = progress.id;
    receive_rate_samples_.emplace(info.file_id,
        ReceiveRateSample{std::chrono::steady_clock::now(), 0});
    found = notifications.emplace(progress.id, files.size()).first;
    files.push_back(std::move(info));
  }
  auto& info = files[found->second];
  info.file_name = progress.name;
  if (!progress.path.empty()) {
    info.file_path = PathFromUtf8(progress.path);
  }
  info.file_size = progress.total;
  info.sent_bytes = progress.received;
  switch (progress.status) {
    case file_transfer::ReceiveStatus::Receiving: info.status = Status::Receiving; break;
    case file_transfer::ReceiveStatus::Completed: info.status = Status::Completed; break;
    case file_transfer::ReceiveStatus::Failed: info.status = Status::Failed; break;
    case file_transfer::ReceiveStatus::Cancelled: info.status = Status::Cancelled; break;
  }
  if (info.status != Status::Receiving) {
    info.paused = false;
    info.rate_bps = 0;
    receive_rate_samples_.erase(info.file_id);
    notifications.erase(found);
  }
}

std::shared_ptr<FileReceiver> FileTransferManager::ReceiverFor(
    PeerEventHandler* handler, const std::string& remote, uint64_t host_ticket) {
  if (!CanTransfer(handler, remote, host_ticket)) return {};
  const auto props = owner_.FindRemoteSession(remote);
  MiniRtcPeerPtr* peer;
  std::shared_ptr<PeerEventHandler> events;
  {
    std::shared_lock lock(owner_.remote_sessions_mutex_);
    peer = props ? props->peer_ : owner_.peer_;
    events = props ? props->peer_events_ : owner_.peer_events_;
  }
  if (!props && remote.rfind("lan/", 0) == 0) {
    events = owner_.ControllerEvents(remote);
    peer = events ? events->DirectPeer() : nullptr;
  }
  if (!peer || !events || events.get() != handler || (props && props->closing_)) return {};
  std::shared_ptr<FileReceiver> receiver;
  std::filesystem::path default_directory;
  {
    std::lock_guard lock(sessions_mutex_);
    const auto closed = disconnected_.find(handler);
    if (stopping_ || (closed != disconnected_.end() &&
        (closed->second.count("") || closed->second.count(remote)))) return {};
    if (!props && (!host_ticket || owner_.HostFileTransferTicket(remote) != host_ticket)) return {};
    auto& entry = receivers_[handler][remote];
    if (entry.session && entry.host_ticket != host_ticket) {
      entry.session->Cancel();
      entry = {};
    }
    if (!entry.session) {
      entry.session = std::make_shared<FileReceiver>(); entry.handler = events;
      entry.host_ticket = host_ticket;
      entry.default_directory = entry.session->OutputDir();
      // The transfer engine serializes progress callbacks for this receiver.
      entry.session->SetOnReceiveProgress(
          [this, remote, notifications = std::unordered_map<uint32_t, size_t>{}]
          (const file_transfer::ReceiveState& progress) mutable {
            UpdateReceiveProgress(progress, notifications, remote);
          });
      entry.session->SetOnSendAck([this, peer, events, remote, host_ticket](const FileTransferAck& ack) {
        if (!CanTransfer(events.get(), remote, host_ticket)) return -1;
        auto callback = events->EnterCallback();
        if (!callback || !events->DataAllowed()) return -1;
        const auto bytes = EncodeFileTransferAck(ack);
        const auto wire_id = events->WireId(remote);
        return PeerSendReliableDataFrameToPeer(
            peer, bytes.data(), bytes.size(), kFileFeedbackStream,
            wire_id.data(), wire_id.size());
      });
    }
    receiver = entry.session;
    default_directory = entry.default_directory;
  }
  const auto configured = owner_.config_center_->GetFileTransferSavePath();
  receiver->SetOutputDir(configured.empty() ? default_directory : PathFromUtf8(configured));
  return receiver;
}

void FileTransferManager::Receive(const char* data, size_t size,
    PeerEventHandler* handler, const std::string& remote) {
  const auto props = owner_.FindRemoteSession(remote);
  const auto ticket = props ? 0 : owner_.HostFileTransferTicket(remote);
  if ((!props && !ticket) || !CanTransfer(handler, remote, ticket)) {
    if (!owner_.unattended_host_ && !props &&
        owner_.IsAuthorizedController(remote) && owner_.ControllerEvents(remote).get() == handler) {
      FileChunkView chunk;
      if (DecodeFileChunk(data, size, &chunk)) {
        const auto ack = EncodeFileTransferAck({kFileAckMagic, chunk.header.file_id,
                                                0, chunk.header.total_size, 2});
        owner_.SendControllerData(remote, ack.data(), ack.size(), owner_.file_feedback_label_.c_str());
      }
    }
    return;
  }
  if (shell_drag_ && shell_drag_->HandleFileData(handler, remote, data, size))
    return;
  if (auto receiver = ReceiverFor(handler, remote, ticket)) receiver->OnData(data, size);
}

void FileTransferManager::Connected(PeerEventHandler* handler, const std::string& remote) {
  std::lock_guard lock(sessions_mutex_);
  if (remote.empty()) disconnected_.erase(handler);
  else if (const auto it = disconnected_.find(handler); it != disconnected_.end()) {
    it->second.erase(remote);
    if (it->second.empty()) disconnected_.erase(it);
  }
}

void FileTransferManager::Cancel(PeerEventHandler* handler, const std::string& remote) {
  CancelPeer(handler, remote, false);
}

void FileTransferManager::RevokeHosted(const std::string& remote) {
  if (const auto events = owner_.ControllerEvents(remote))
    CancelPeer(events.get(), remote, true);
}

void FileTransferManager::SetControllerWatchOnly(const std::string& remote,
                                                 const FileBrowser::Json& enabled) {
  if (!enabled.is_boolean()) return;
  const bool watch_only = enabled.get<bool>();
  {
    std::unique_lock lock(owner_.connection_status_mutex_);
    if (!owner_.incoming_sessions_.SetWatchOnly(remote, watch_only)) return;
    if (watch_only) owner_.gamepad_host_.Release(remote);
#ifdef _WIN32
    if (watch_only) trackpad::Release(remote);
#endif
    owner_.incoming_controllers_changed_ = true;
  }
  if (watch_only && !owner_.HostFileTransferAuthorized(remote)) RevokeHosted(remote);
  // Clipboard offers belong to the UI thread. Reset them in Poll after
  // revoking access immediately on the transport thread.
  std::lock_guard lock(sessions_mutex_);
  pending_clipboard_resets_.insert(remote);
}

void FileTransferManager::CancelPeer(PeerEventHandler* handler, const std::string& remote,
                                    bool revoke_host) {
  {
    std::lock_guard lock(sessions_mutex_);
    // Close the fast path before waiting on a drag worker that may be writing.
    StopStreamsLocked(handler, remote);
    std::erase_if(routes_, [&](const auto& row) {
      return row.first.first == handler && (remote.empty() || row.first.second == remote);
    });
    if (!revoke_host) disconnected_[handler].insert(remote);
    route_ready_.notify_all();
  }
  if (revoke_host && shell_drag_) shell_drag_->RevokeHosted(handler, remote);
  else if (shell_drag_) shell_drag_->Disconnect(handler, remote);
  {
    std::lock_guard lock(browser_mutex_);
    for (auto it = browser_peers_.begin(); it != browser_peers_.end();) {
      if (it->second.events.get() == handler && (remote.empty() || it->first == remote)) {
        browser_.Disconnect(it->first);
        browser_opened_.erase(it->first);
        browser_supported_.erase(it->first);
        pause_supported_.erase(it->first);
        it = browser_peers_.erase(it);
      } else ++it;
    }
  }
  std::lock_guard lock(sessions_mutex_);
  for (auto& [id, sender] : senders_)
    if (sender.handler.get() == handler && (remote.empty() || sender.remote == remote)) sender.session->Cancel();
  const auto it = receivers_.find(handler);
  if (it != receivers_.end()) {
    for (auto entry = it->second.begin(); entry != it->second.end();) {
      if (remote.empty() || entry->first == remote) {
        entry->second.session->Cancel(); entry = it->second.erase(entry);
      } else ++entry;
    }
    if (it->second.empty()) receivers_.erase(it);
  }
  wake_.notify_all();
}

void FileTransferManager::Poll() {
  if (shell_drag_) shell_drag_->Poll();
  std::vector<std::shared_ptr<FileReceiver>> receivers;
  std::set<std::string> clipboard_resets;
  {
    std::lock_guard lock(sessions_mutex_);
    clipboard_resets.swap(pending_clipboard_resets_);
    for (const auto& [handler, peers] : receivers_)
      for (const auto& [remote, receiver] : peers) receivers.push_back(receiver.session);
  }
  for (const auto& remote : clipboard_resets) owner_.clipboard_.ResetHostedFileGrant(remote);
  for (const auto& receiver : receivers) receiver->Poll();
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard lock(received_state_.file_transfer_list_mutex_);
  for (auto& info : received_state_.file_transfer_list_) {
    const auto sample = receive_rate_samples_.find(info.file_id);
    if (sample == receive_rate_samples_.end()) continue;
    const auto elapsed = now - sample->second.updated;
    if (elapsed < kTransferRatePeriod) continue;
    info.rate_bps = info.paused ? 0 : SmoothedRate(
        info.rate_bps, info.sent_bytes, sample->second.bytes, elapsed);
    sample->second = {now, info.sent_bytes};
  }
}

void FileTransferManager::SetBrowserSupport(PeerEventHandler* handler,
    const std::string& remote, bool supported, bool pause_supported, std::optional<bool> lan_stream) {
  const auto props = owner_.FindRemoteSession(remote);
  const auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || events.get() != handler || !events->DataAllowed()) return;
  const auto ticket = props ? 0 : owner_.HostFileTransferTicket(remote);
  if (!props && !ticket) return;
  std::lock_guard lock(browser_mutex_);
  if (!props && !CanTransfer(handler, remote, ticket)) return;
  BindBrowserPeer(remote, {events, ticket});
  if (supported) browser_supported_.insert(remote);
  else browser_supported_.erase(remote);
  if (supported && pause_supported) pause_supported_.insert(remote);
  else pause_supported_.erase(remote);
  if (lan_stream.has_value()) {
    std::lock_guard sessions(sessions_mutex_);
    const auto closed = disconnected_.find(handler);
    if (stopping_ || (closed != disconnected_.end() &&
        (closed->second.count("") || closed->second.count(remote)))) return;
    auto& state = routes_[{handler, remote}];
    const bool enabled = supported && *lan_stream;
    if (!enabled && state.negotiation.Ready()) StopStreamsLocked(handler, remote);
    state.negotiation.supported = enabled;
    route_ready_.notify_all();
  }
}

void FileTransferManager::BindBrowserPeer(const std::string& remote, const BrowserPeer& peer) {
  auto& current = browser_peers_[remote];
  if (current.events && (current.events != peer.events || current.host_ticket != peer.host_ticket)) {
    browser_.Disconnect(remote);
    browser_opened_.erase(remote);
    browser_supported_.erase(remote);
    pause_supported_.erase(remote);
  }
  current = peer;
}

bool FileTransferManager::BrowserSupported(const std::string& remote) {
  std::lock_guard lock(browser_mutex_);
  return browser_supported_.count(remote) != 0;
}

bool FileTransferManager::OpenBrowser(const std::string& remote) {
  auto props = owner_.FindRemoteSession(remote);
  auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  const auto ticket = props ? 0 : owner_.HostFileTransferTicket(remote);
  if ((!props && !ticket) || !CanTransfer(events.get(), remote, ticket)) return false;
  std::lock_guard lock(browser_mutex_);
  if (!CanTransfer(events.get(), remote, ticket)) return false;
  BindBrowserPeer(remote, {events, ticket});
  // Opening the legacy file picker authorizes a send, not disk browsing.
  if (browser_supported_.count(remote)) browser_opened_.insert(remote);
  return true;
}

uint32_t FileTransferManager::RequestThumbnails(const std::string& remote,
    const std::vector<std::string>& paths, int size, bool local) {
  return browser_.Thumbnails(remote, paths, size, local);
}

bool FileTransferManager::PauseSupported(const std::string& remote) {
  std::lock_guard lock(browser_mutex_);
  return pause_supported_.count(remote) != 0;
}

bool FileTransferManager::PauseSend(const std::string& remote, uint32_t id, bool paused,
                                    bool hosted) {
  using Status = FileTransferState::FileTransferStatus;
  const auto props = hosted ? nullptr : owner_.FindRemoteSession(remote);
  if (!hosted && !props) return false;
  auto& state = state_for(props);
  {
    std::lock_guard lock(state.file_transfer_list_mutex_);
    auto& files = state.file_transfer_list_;
    const auto it = std::find_if(files.begin(), files.end(), [&](const auto& info) {
      return !info.receiving && info.remote_id == remote && info.file_id == id &&
             (info.status == Status::Queued || info.status == Status::Sending);
    });
    if (it == files.end()) return false;
    it->paused = paused;
    it->rate_bps = 0;
  }
  wake_.notify_all();
  if (!paused) ProcessQueue(props);
  return true;
}

bool FileTransferManager::PauseBrowserTransfer(const std::string& remote,
                                               uint32_t file_id, bool paused) {
  if (!PauseSupported(remote)) return false;
  using Status = FileTransferState::FileTransferStatus;
  for (const auto& info : BrowserTransfers(remote)) {
    if (info.file_id != file_id) continue;
    if (!info.receiving) return PauseSend(remote, file_id, paused, false);
    if (info.status != Status::Receiving) return false;
    // Only mark a download paused after the remote sender accepts the request.
    browser_.PauseTransfer(remote, info.wire_file_id, paused, [this, remote, file_id, paused] {
      std::lock_guard lock(received_state_.file_transfer_list_mutex_);
      for (auto& task : received_state_.file_transfer_list_) {
        if (task.file_id == file_id && task.remote_id == remote && task.status == Status::Receiving)
          task.paused = paused;
      }
    });
    return true;
  }
  return false;
}

bool FileTransferManager::CancelBrowserTransfer(const std::string& remote, uint32_t file_id) {
  for (const auto& info : BrowserTransfers(remote)) {
    if (info.file_id != file_id) continue;
    if (info.receiving) {
      if (info.status != FileTransferState::FileTransferStatus::Receiving ||
          !BrowserSupported(remote)) return false;
      browser_.CancelTransfer(remote, info.wire_file_id, file_id);
    } else {
      if (!CancelSend(file_id)) return false;
      ProcessQueue(owner_.FindRemoteSession(remote));
    }
    return true;
  }
  return false;
}

FileTransferManager::BrowserPeer FileTransferManager::BrowserConnection(
    const std::string& remote, uint64_t generation) {
  std::lock_guard lock(browser_mutex_);
  if (browser_.Generation(remote) != generation) return {};
  const auto it = browser_peers_.find(remote);
  if (it == browser_peers_.end() ||
      !CanTransfer(it->second.events.get(), remote, it->second.host_ticket)) return {};
  return it->second;
}

bool FileTransferManager::BrowserConnected(const std::string& remote) {
  return BrowserConnection(remote, browser_.Generation(remote)).events != nullptr;
}

bool FileTransferManager::SendBrowser(const std::string& remote, const FileBrowser::Json& message) {
  const auto peer = BrowserConnection(remote, browser_.WorkerGeneration());
  const auto props = peer.host_ticket ? nullptr : owner_.FindRemoteSession(remote);
  return peer.events && (peer.host_ticket || (props && props->peer_events_ == peer.events)) &&
      SendBrowserFrame(*peer.events, props, remote, message, peer.host_ticket);
}

bool FileTransferManager::SendBrowserFrame(PeerEventHandler& events,
    const std::shared_ptr<RemoteSession>& props, const std::string& remote,
    const FileBrowser::Json& message, uint64_t host_ticket) {
  auto callback = events.EnterCallback();
  if (!callback || !events.DataAllowed()) return false;
  MiniRtcPeerPtr* peer = events.IsDirect() ? events.DirectPeer() : props ? props->peer_ : owner_.peer_;
  const auto data = message.dump(-1, ' ', false, FileBrowser::Json::error_handler_t::replace);
  if (!peer || data.size() > 131072 ||
      (host_ticket && !CanTransfer(&events, remote, host_ticket))) return false;
  const auto wire_id = events.WireId(remote);
  return PeerSendReliableDataFrameToPeer(peer, data.data(), data.size(),
      owner_.control_data_label_.c_str(), wire_id.data(), wire_id.size()) == 0;
}

bool FileTransferManager::HandleBrowser(const char* data, size_t size,
    PeerEventHandler* handler, const std::string& remote) {
  if (shell_drag_ && shell_drag_->HandleControl(handler, remote, data, size))
    return true;
  if (!data || size > 131072 || std::string_view(data, size).find("file_browser") == std::string_view::npos)
    return false;
  auto message = FileBrowser::Json::parse(data, data + size, nullptr, false);
  if (!message.is_object() || message.value("type", FileBrowser::Json{}) != "file_browser") return false;
  const auto generation = browser_.Generation(remote);
  auto props = owner_.FindRemoteSession(remote);
  auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || events.get() != handler || !events->DataAllowed()) return true;
  const auto op = message.value("op", FileBrowser::Json{});
  const auto ticket = props ? 0 : owner_.HostFileTransferTicket(remote);
  if ((!props && !ticket) || !CanTransfer(handler, remote, ticket)) {
    if (!props && !owner_.unattended_host_ && owner_.IsAuthorizedController(remote) &&
        (op == "list" || op == "prepare" || op == "copy" || op == "cancel" ||
         op == "pause" || op == "resume") &&
        message.contains("id") && message["id"].is_number_unsigned()) {
      SendBrowserFrame(*events, props, remote, {{"op", "reply"}, {"id", message["id"]},
          {"type", "file_browser"}, {"version", 1}, {"ok", false},
          {"error", "host_file_transfer_disabled"}});
    }
    return true;
  }
  {
    std::lock_guard lock(browser_mutex_);
    if (generation != browser_.Generation(remote) || !CanTransfer(handler, remote, ticket)) return true;
    BindBrowserPeer(remote, {events, ticket});
    if (op == "presentation") {
      // Older browser builds synchronized window visibility. Ignore that
      // optional event: progress now belongs exclusively to the local sender.
      return true;
    }
    // Browsing a controller's disk still requires that controller to open the
    // file manager for this connection.
    if (!props || browser_opened_.count(remote) || op == "reply") {
      const bool windows_sender = props &&
          props->remote_platform_atomic_.load(std::memory_order_relaxed) == HostPlatform::Windows;
      browser_.Handle(remote, std::move(message), windows_sender);
      return true;
    }
  }
  if (message.contains("id") && CanTransfer(handler, remote, ticket)) SendBrowserFrame(*events, props, remote,
      {{"op", "reply"}, {"id", message["id"]}, {"type", "file_browser"},
       {"version", 1}, {"ok", false}, {"error", "browser_not_open"}});
  return true;
}

void FileTransferManager::SetShellDragSupport(PeerEventHandler* handler,
    const std::string& remote, bool supported) {
  auto props = owner_.FindRemoteSession(remote);
  auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || events.get() != handler || !events->DataAllowed()) return;
  if (shell_drag_) shell_drag_->SetSupport(handler, remote, supported);
}

bool FileTransferManager::ShellDragSupported(const std::string& remote) {
  return shell_drag_ && shell_drag_->Supported(remote);
}

bool FileTransferManager::DropLocalFiles(const std::string& remote,
    const std::vector<std::string>& paths, int display, float x, float y,
    bool move) {
  return shell_drag_ && shell_drag_->DropLocalFiles(remote, paths, display, x,
                                                    y, move);
}

uint32_t FileTransferManager::BeginShellDrag(const std::string& remote,
    int display, float x, float y, bool secondary) {
  return shell_drag_ ? shell_drag_->BeginExport(remote, display, x, y,
                                                secondary)
                     : 0;
}

bool FileTransferManager::FinishShellDrag(const std::string& remote,
    uint32_t gesture, const std::string& local_directory, bool move) {
  return shell_drag_ && shell_drag_->FinishExport(remote, gesture,
                                                  local_directory, move);
}

shell_drag::SourceHit FileTransferManager::ShellExportSource(const std::string& remote,
                                                            uint32_t gesture) {
  return shell_drag_ ? shell_drag_->ExportSource(remote, gesture) : shell_drag::SourceHit::NoFiles;
}

std::vector<shell_drag::Notice> FileTransferManager::TakeShellDragNotices() {
  std::lock_guard lock(shell_notice_mutex_);
  std::vector<shell_drag::Notice> notices;
  notices.swap(shell_notices_);
  return notices;
}

std::unique_ptr<shell_drag::Controller>
FileTransferManager::MakeShellDragController() {
#if defined(_WIN32) || defined(__APPLE__)
  shell_drag::Controller::Callbacks callbacks;
  callbacks.events = [this](const std::string& remote) -> PeerEventHandler* {
    auto props = owner_.FindRemoteSession(remote);
    auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
    return events.get();
  };
  callbacks.authorized =
      [this](PeerEventHandler* handler, const std::string& remote) {
        return ShellDragAuthorized(handler, remote);
      };
  callbacks.host_shell_allowed = [this] {
    return !owner_.unattended_host_ && owner_.UserSessionFeaturesAvailable();
  };
  callbacks.watch_only = [this](const std::string& remote) {
    auto props = owner_.FindRemoteSession(remote);
    return props && (!props->control_mouse_ || props->watch_only_.load() ||
                     props->view_only_locked_.load());
  };
  callbacks.staging_root = [this] { return ShellDragStagingRoot(); };
  callbacks.trash_root = [] { return std::filesystem::path{}; };
  callbacks.map_point =
      [this](const std::string& remote, int display, float x, float y,
             shell_drag::Point* point) {
        return point &&
               owner_.ShellDragScreenPoint(remote, display, x, y, *point);
      };
  callbacks.is_viewer_session = [this](const std::string& remote) {
    return owner_.FindRemoteSession(remote) != nullptr;
  };
  callbacks.send_control =
      [this](PeerEventHandler* handler, const std::string& remote,
             const std::string& wire) {
        return SendShellControl(handler, remote, wire);
      };
  callbacks.send_file =
      [this](PeerEventHandler* handler, const std::string& remote,
             const char* label, const char* data, size_t size) {
        return SendShellFileFrame(handler, remote, label, data, size);
      };
  callbacks.pacer = [this](PeerEventHandler* handler, const std::string& remote) {
    return PacerFor(handler, remote);
  };
  callbacks.open_lan = [this](PeerEventHandler* handler, const std::string& remote,
                              const file_transfer::SendState& file, uint32_t gesture) {
    return OpenScopedSend(handler, remote, file, {file_transfer::LanTarget::Drag, gesture});
  };
  callbacks.files_at = [](shell_drag::Point point) {
    auto files = shell_drag::FilesAt(point);
    if (TraceShellDrag()) LOG_INFO("Shell drag source hit: x={}, y={}, files={}", point.x, point.y, files.size());
    return files;
  };
  callbacks.directory_at = shell_drag::DirectoryAt;
  callbacks.user_folder = shell_drag::UserFolderPath;
  callbacks.notice = [this](const shell_drag::Notice& notice) {
    PushShellNotice(notice);
  };
  return std::make_unique<shell_drag::Controller>(std::move(callbacks), true);
#else
  // Linux/OHOS keep the existing file-browser workflow. Native shell drag is
  // only implemented on Windows and macOS, so no worker or state is created.
  return nullptr;
#endif
}

bool FileTransferManager::CanTransfer(PeerEventHandler* handler, const std::string& remote,
                                      uint64_t host_ticket) {
  if (!handler || owner_.unattended_host_) return false;
  const auto props = owner_.FindRemoteSession(remote);
  const auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || events.get() != handler || !events->DataAllowed()) return false;
  if (props) return !host_ticket && props->connection_status_ == MiniRtcConnectionConnected &&
      !props->closing_ && !props->watch_only_ && !props->view_only_locked_;
  const auto ticket = owner_.HostFileTransferTicket(remote);
  return ticket && (!host_ticket || ticket == host_ticket);
}

bool FileTransferManager::ShellDragAuthorized(PeerEventHandler* handler,
    const std::string& remote) {
  if (!CanTransfer(handler, remote)) return false;
  const auto props = owner_.FindRemoteSession(remote);
  return !props || props->control_mouse_;
}

bool FileTransferManager::SendShellControl(PeerEventHandler* handler,
    const std::string& remote, const std::string& message) {
  if (message.empty() || !ShellDragAuthorized(handler, remote)) return false;
  auto props = owner_.FindRemoteSession(remote);
  auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || events.get() != handler || !events->DataAllowed()) return false;
  auto callback = events->EnterCallback();
  if (!callback) return false;
  MiniRtcPeerPtr* peer = events->IsDirect() ? events->DirectPeer()
                         : props         ? props->peer_
                                         : owner_.peer_;
  if (!peer) return false;
  if (TraceShellDrag()) {
    const auto frame = nlohmann::json::parse(message, nullptr, false);
    if (frame.is_object()) LOG_INFO("Shell drag control: {} id={} ok={}",
        frame.value("op", ""), frame.value("id", 0u), frame.value("ok", true));
  }
  const auto wire_id = events->WireId(remote);
  return PeerSendReliableDataFrameToPeer(
             peer, message.data(), message.size(),
             owner_.control_data_label_.c_str(), wire_id.data(),
             wire_id.size()) == 0;
}

int FileTransferManager::SendShellFileFrame(PeerEventHandler* handler,
    const std::string& remote, const char* label, const char* data,
    size_t size) {
  if (!handler || !data || !size || owner_.unattended_host_) return -1;
  auto props = owner_.FindRemoteSession(remote);
  auto events = props ? props->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || events.get() != handler || !ShellDragAuthorized(handler, remote)) return -1;
  auto callback = events->EnterCallback();
  if (!callback || !events->DataAllowed()) return -1;
  MiniRtcPeerPtr* peer = events->IsDirect() ? events->DirectPeer()
                         : props         ? props->peer_
                                         : owner_.peer_;
  if (!peer) return -1;
  const auto wire_id = events->WireId(remote);
  return PeerSendReliableDataFrameToPeer(
      peer, data, size, label ? label : kFileStream, wire_id.data(),
      wire_id.size());
}

void FileTransferManager::PushShellNotice(const shell_drag::Notice& notice) {
  if (TraceShellDrag()) LOG_INFO("Shell drag notice: code={}, retained={}",
      static_cast<int>(notice.code), notice.source_retained);
  std::lock_guard lock(shell_notice_mutex_);
  if (shell_notices_.size() >= 64) shell_notices_.erase(shell_notices_.begin());
  shell_notices_.push_back(notice);
}

std::filesystem::path FileTransferManager::ShellDragStagingRoot() {
  const auto configured = owner_.config_center_->GetFileTransferSavePath();
  if (!configured.empty()) {
    const auto path = PathFromUtf8(configured);
    if (!path.empty()) return path / ".farlink-shell-drag";
  }
  std::error_code error;
  const auto temp = std::filesystem::temp_directory_path(error);
  if (error) return {};
  return temp / "farlink-shell-drag";
}

std::vector<FileTransferManager::FileTransferState::FileTransferInfo>
FileTransferManager::BrowserTransfers(const std::string& remote) {
  std::vector<FileTransferState::FileTransferInfo> result;
  const auto collect = [&](auto& state) {
    std::lock_guard lock(state.file_transfer_list_mutex_);
    for (const auto& info : state.file_transfer_list_)
      if (info.remote_id == remote) result.push_back(info);
  };
  collect(global_state_); collect(received_state_);
  if (auto props = owner_.FindRemoteSession(remote)) collect(props->file_transfer_);
  std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.file_id > b.file_id; });
  return result;
}

}  // namespace crossdesk

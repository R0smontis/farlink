#include "clipboard_controller.h"

#include <shared_mutex>

#include "clipboard.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"

namespace crossdesk {

struct ClipboardController::FileSession {
  std::weak_ptr<PeerEventHandler> events;
  std::weak_ptr<gui_detail::RemoteSession> viewer;
  bool controlling = false;
  uint64_t host_grant = 0;
  uint64_t host_ticket = 0;
  uint64_t media_binding = 0;
  std::unique_ptr<ClipboardFileTransfer> transfer;

  // Set only after the OS accepts this session's promise. A focus change is
  // harmless, but reconnecting or withdrawing consent expires the grant.
  std::atomic<uint32_t> published_offer_authorized_{0};
  std::atomic<uint64_t> published_generation{0};
  uint64_t pending_input_generation = 0;  // protected by pending_mutex_

  bool SharingAllowed() const {
    if (!controlling) return true;  // FileSessionActive checks the host ticket and grant.
    const auto owner = viewer.lock();
    return owner && owner->ClipboardFileSharingEnabled() && owner->media_binding_ == media_binding &&
           (!published_offer_authorized_.load() ||
            published_generation.load() == owner->clipboard_file_generation_.load());
  }
};

bool ClipboardController::FileSessionActive(const std::string& remote,
                                            const std::shared_ptr<FileSession>& session) {
  if (!session || !events_enabled_.load() || owner_.unattended_host_) return false;
  const auto events = session->events.lock();
  if (!events || !events->DataAllowed()) return false;
  if (session->controlling) {
    const auto viewer = session->viewer.lock();
    if (!viewer || viewer->closing_ || viewer->media_binding_ != session->media_binding ||
        owner_.FindRemoteSession(remote) != viewer || viewer->peer_events_ != events) return false;
  } else if (!session->host_ticket || !session->host_grant ||
             owner_.HostFileTransferTicket(remote) != session->host_ticket ||
             owner_.HostClipboardGrant(remote) != session->host_grant || owner_.ControllerEvents(remote) != events) {
    return false;
  }
  std::lock_guard lock(file_sessions_mutex_);
  const auto found = file_sessions_.find(remote);
  return found != file_sessions_.end() && found->second == session;
}

void ClipboardController::SetFileSupport(const std::string& remote, PeerEventHandler* source,
                                         bool supported) {
#ifndef __OHOS__
  if (!events_enabled_.load() || owner_.unattended_host_) return;
  const auto viewer = owner_.FindRemoteSession(remote);
  const auto events = viewer ? viewer->peer_events_ : owner_.ControllerEvents(remote);
  if (!events || events.get() != source || !events->DataAllowed()) return;
  const auto grant = viewer ? 0 : owner_.HostClipboardGrant(remote);
  const uint64_t binding = viewer ? viewer->media_binding_.load() : 0;
  uint64_t ticket = 0;
  if (!viewer) {
    std::shared_lock lock(owner_.connection_status_mutex_);
    ticket = owner_.incoming_sessions_.FileTransferTicket(remote);
  }
  const auto pacer = supported ? owner_.transfers_.PacerFor(source, remote) : nullptr;
  std::shared_ptr<FileSession> previous;
  {
    std::lock_guard lock(file_sessions_mutex_);
    if (!events_enabled_.load()) return;
    auto& slot = file_sessions_[remote];
    if (supported && slot && slot->events.lock() == events && slot->host_grant == grant &&
        slot->host_ticket == ticket && slot->media_binding == binding) return;
    previous = std::move(slot);
    if (!supported) file_sessions_.erase(remote);
    else {
      auto session = std::make_shared<FileSession>();
      session->events = events; session->viewer = viewer; session->controlling = bool(viewer);
      session->host_grant = grant;
      session->host_ticket = ticket;
      session->media_binding = binding;
      const std::weak_ptr<FileSession> weak = session;
      session->transfer = std::make_unique<ClipboardFileTransfer>(
          [this, remote, weak](const std::string& packet) {
            const auto session = weak.lock();
            if (!FileSessionActive(remote, session) || !session->SharingAllowed()) return false;
            const auto events = session->events.lock();
            if (!events) return false;
            auto callback = events->EnterCallback();
            if (!callback || !events->DataAllowed()) return false;
            if (!session->controlling)
              return owner_.SendControllerData(remote, packet.data(), packet.size(),
                                                kClipboardFilesStream) == 0;
            const auto viewer = session->viewer.lock();
            std::shared_lock lock(owner_.remote_sessions_mutex_);
            return viewer && !viewer->closing_ && viewer->peer_ &&
                MiniRtcSendReliableDataFrame(viewer->peer_, packet.data(), packet.size(),
                                            kClipboardFilesStream) == 0;
          }, [this, remote, weak]() -> std::optional<uint64_t> {
            const auto session = weak.lock();
            if (!FileSessionActive(remote, session) || !session->SharingAllowed()) return {};
            std::lock_guard lock(pending_mutex_);
            if (session->controlling) {
              const auto viewer = session->viewer.lock();
              if (!viewer || !viewer->clipboard_allowed_.load()) return {};
              session->pending_input_generation = viewer->input_generation_.load();
            }
            return clipboard_revision_.load();
          }, [this, remote, weak](std::shared_ptr<ClipboardFilePromise> offer,
                                  uint64_t revision, uint32_t token) {
            if (!FileSessionActive(remote, weak.lock())) { offer->Cancel(); return; }
            const std::weak_ptr<ClipboardFilePromise> pending_offer = offer;
            offer->SetRequest([this, remote, weak, pending_offer, token] {
              const auto session = weak.lock();
              if (FileSessionActive(remote, session) &&
                  session->published_offer_authorized_.load() == token &&
                  session->SharingAllowed() && session->transfer->Paste(token)) return;
              if (const auto offer = pending_offer.lock()) offer->Cancel();
            });
            std::optional<PendingFiles> previous;
            {
              std::lock_guard lock(pending_mutex_);
              previous.swap(pending_files_);
              if (events_enabled_.load())
                pending_files_ = PendingFiles{remote, weak, std::move(offer), revision, token};
            }
            if (previous) if (const auto old = previous->session.lock())
              old->transfer->CancelReceive(previous->token);
          }, [](uint32_t, const std::string&, uint64_t, uint64_t, file_transfer::Status status) {
            if (status == file_transfer::Status::Idle) LOG_INFO("Clipboard file offered");
            else if (status == file_transfer::Status::Completed) LOG_INFO("Clipboard file synced");
            else if (status == file_transfer::Status::Failed) LOG_WARN("Clipboard file sync failed");
          }, [this, weak](const ClipboardFileTransfer::ReceiveProgress& progress) {
            const auto session = weak.lock();
            std::lock_guard lock(file_progress_mutex_);
            if (!session || !file_progress_ || file_progress_session_.lock() != session ||
                file_progress_->transfer.token != progress.token) return;
            const auto now = std::chrono::steady_clock::now();
            if (file_progress_->transfer.offered) file_progress_->started = now;
            file_progress_->updated = now;
            file_progress_->transfer = progress;
            // File bytes may arrive between UI polls. Delay the toast until
            // the system pasteboard can actually hand out the local URLs.
            if (file_progress_->waiting_for_cache &&
                progress.status == file_transfer::ReceiveStatus::Completed)
              file_progress_->transfer.status = file_transfer::ReceiveStatus::Receiving;
          }, [this, remote, weak] {
            const auto session = weak.lock();
            return FileSessionActive(remote, session) && session->SharingAllowed();
          }, [this, remote, weak](const file_transfer::SendState& file, uint32_t token)
                  -> std::shared_ptr<file_transfer::LanSend> {
            const auto session = weak.lock();
            if (!FileSessionActive(remote, session) || !session->SharingAllowed()) return {};
            const auto events = session->events.lock();
            return owner_.transfers_.OpenScopedSend(events.get(), remote, file,
                                                    {file_transfer::LanTarget::Paste, token});
          }, pacer);
      slot = std::move(session);
    }
  }
  if (previous) previous->transfer->Stop();
#endif
}

void ClipboardController::ResetHostedFileGrant(const std::string& remote) {
  std::shared_ptr<FileSession> previous;
  {
    std::lock_guard lock(file_sessions_mutex_);
    const auto found = file_sessions_.find(remote);
    if (found == file_sessions_.end() || found->second->controlling) return;
    previous = found->second;
  }
  if (file_offer_ && file_offer_->session.lock() == previous) ClearFileOffer();
  if (const auto events = previous->events.lock())
    SetFileSupport(remote, events.get(), true);
}

void ClipboardController::RevokeHostedFiles() {
  std::vector<std::shared_ptr<FileSession>> revoked;
  {
    std::lock_guard lock(file_sessions_mutex_);
    for (auto it = file_sessions_.begin(); it != file_sessions_.end();) {
      if (it->second->controlling) {
        ++it;
      } else {
        revoked.push_back(std::move(it->second));
        it = file_sessions_.erase(it);
      }
    }
  }
  for (const auto& session : revoked) session->transfer->Stop();
  if (file_offer_) {
    const auto session = file_offer_->session.lock();
    if (!session || !session->controlling) ClearFileOffer();
  }
  std::lock_guard lock(pending_mutex_);
  if (!pending_files_) return;
  const auto session = pending_files_->session.lock();
  if (!session || !session->controlling) {
    pending_files_->offer->Cancel();
    pending_files_.reset();
  }
}

void ClipboardController::ReceiveFiles(const char* data, size_t size, const std::string& remote,
                                       PeerEventHandler* source) {
  std::shared_ptr<FileSession> session;
  {
    std::lock_guard lock(file_sessions_mutex_);
    const auto found = file_sessions_.find(remote);
    if (found != file_sessions_.end()) session = found->second;
  }
  if (!FileSessionActive(remote, session) || session->events.lock().get() != source)
    return;
  if (session->controlling) {
    const auto viewer = session->viewer.lock();
    if (!viewer || !session->SharingAllowed()) return;
    // A native paste usually begins in another app. Blur permits only data
    // and terminal control for that requested token, never an offer or a
    // request for local files (even if its numeric token happens to match).
    if (!viewer->clipboard_allowed_.load() &&
        !session->transfer->CanContinuePaste(data, size, session->published_offer_authorized_.load()))
      return;
  }
  session->transfer->Receive(data, size);
}

file_transfer::Deliver ClipboardController::LanReceiver(PeerEventHandler* source,
    const std::string& remote, uint32_t token, uint32_t id, uint64_t total) {
  std::shared_ptr<FileSession> session;
  {
    std::lock_guard lock(file_sessions_mutex_);
    const auto it = file_sessions_.find(remote);
    if (it == file_sessions_.end()) return {};
    session = it->second;
  }
  if (!FileSessionActive(remote, session) || session->events.lock().get() != source ||
      session->published_offer_authorized_ != token || !session->SharingAllowed() ||
      !session->transfer->CanReceiveLan(token, id, total)) return {};
  return [this, session, remote, token](const char* data, size_t size) {
    return FileSessionActive(remote, session) && session->published_offer_authorized_ == token &&
           session->SharingAllowed() && session->transfer->ReceiveLanChunk(token, data, size);
  };
}

void ClipboardController::SendLocalFiles(bool changed) {
  std::vector<std::pair<std::string, std::shared_ptr<FileSession>>> sessions;
  {
    std::lock_guard lock(file_sessions_mutex_);
    for (const auto& entry : file_sessions_) sessions.push_back(entry);
  }
  for (const auto& [remote, session] : sessions) {
    if (!FileSessionActive(remote, session)) {
      // Keep the protocol capability so later local consent can create a new worker.
      if (!session->controlling) {
        const auto events = session->events.lock();
        if (events && events->DataAllowed() && owner_.ControllerEvents(remote) == events) continue;
      }
      {
        std::lock_guard lock(file_sessions_mutex_);
        const auto found = file_sessions_.find(remote);
        if (found != file_sessions_.end() && found->second == session) file_sessions_.erase(found);
      }
      session->transfer->Stop();
      continue;
    }
    if (changed) session->transfer->Copy({});
    if (!local_files_ || last_files_.empty()) continue;
    if (session->controlling) {
      const auto viewer = session->viewer.lock();
      if (!viewer) continue;
      if (!session->SharingAllowed() || !viewer->last_focused_stream_) {
        if (deferred_file_session_.lock() == viewer) deferred_file_session_.reset();
        continue;
      }
      if (!viewer->clipboard_allowed_.load()) {
        if (changed && viewer->stream_window_open_ && viewer->last_focused_stream_ && viewer->control_mouse_)
          deferred_file_session_ = viewer;
        continue;
      }
      if (!changed && deferred_file_session_.lock() != viewer) continue;
      session->transfer->Copy(last_files_);
      deferred_file_session_.reset();
    } else if (changed) session->transfer->Copy(last_files_);
  }
}

bool ClipboardController::OwnsPublishedFiles() const {
#ifndef __OHOS__
  if (!file_offer_) return false;
  if (file_offer_->cached_change) return Clipboard::ChangeCount() == file_offer_->cached_change;
  if (file_offer_->pending_change) return Clipboard::ChangeCount() == file_offer_->pending_change;
  return Clipboard::OwnsFileOffer(file_offer_->offer);
#else
  return false;
#endif
}

void ClipboardController::ApplyPendingFiles() {
#ifndef __OHOS__
  if (file_offer_) {
    const auto published = file_offer_->session.lock();
    if (!file_offer_->offer->valid() || !FileSessionActive(file_offer_->remote, published) ||
        !published->SharingAllowed() || !published->transfer->Current(file_offer_->token) ||
        !OwnsPublishedFiles()) {
      ClearFileOffer();
    }
#if defined(__APPLE__) || defined(_WIN32)
    else if (!file_offer_->cached && file_offer_->offer->CanPrefetch() &&
             file_offer_->publish_attempts < 12) {
      // No wait on the UI thread. Expose real CF_HDROP / public.file-url
      // entries to chat clients which do not consume shell file promises.
      if (auto files = file_offer_->offer->ReadyFiles()) {
        auto& offer = *file_offer_;
        const auto expected = Clipboard::ChangeCount();
        if (expected && OwnsPublishedFiles() && offer.revision == clipboard_revision_ &&
            published->published_offer_authorized_ == offer.token &&
            published->transfer->Current(offer.token) && published->SharingAllowed()) {
          ++offer.publish_attempts;
          if (Clipboard::SetCachedFiles(files->paths, expected, offer.cached_change)) {
            offer.cached = std::move(files);
            offer.pending_change = 0;
            last_files_change_ = offer.cached_change;
            std::lock_guard lock(file_progress_mutex_);
            if (file_progress_ && file_progress_session_.lock() == published &&
                file_progress_->transfer.token == offer.token) {
              file_progress_->waiting_for_cache = false;
              file_progress_->transfer.status = file_transfer::ReceiveStatus::Completed;
              file_progress_->transfer.offered = false;
              file_progress_->updated = std::chrono::steady_clock::now();
            }
          } else if (offer.publish_attempts == 12) {
            offer.offer->Fail();
            ClearFileOffer();
          }
        }
      }
    }
#endif
  }
  std::optional<PendingFiles> pending;
  { std::lock_guard lock(pending_mutex_); pending.swap(pending_files_); }
  if (!pending) return;
  const auto session = pending->session.lock();
  const auto reject = [&] { if (session) session->transfer->CancelReceive(pending->token); };
  // Do not read or share a clipboard that predates consent. A newly copied
  // local value always wins over metadata already in flight.
  const auto current_change = Clipboard::ChangeCount();
  if (current_change && current_change != observed_change_) { reject(); return; }
  if (!current_change) HandleLocalUpdate();
  if (!FileSessionActive(pending->remote, session)) { reject(); return; }
  std::lock_guard commit_lock(pending_mutex_);
  const auto viewer = session->viewer.lock();
  const auto generation = viewer ? viewer->clipboard_file_generation_.load() : 0;
  if (session->controlling && (!viewer || !session->SharingAllowed() ||
      !viewer->last_focused_stream_ || !viewer->clipboard_allowed_.load() ||
      viewer->input_generation_ != session->pending_input_generation)) {
    reject(); return;
  }
  if (pending->revision != clipboard_revision_.load() ||
      !session->transfer->Current(pending->token)) { reject(); return; }
  ClearFileOffer();
  Clipboard::FileOfferError error = Clipboard::FileOfferError::PublishFailed;
  const bool prefetch = pending->offer->CanPrefetch();
  const auto previous_change = Clipboard::ChangeCount();
  bool published = Clipboard::SetFileOffer(pending->offer, &error);
#if defined(__APPLE__) || defined(_WIN32)
  // Fallback for unavailable shell/OLE providers. Keep watching the original
  // sequence until the complete batch can be committed as real local paths.
  if (!published && prefetch && previous_change && previous_change == Clipboard::ChangeCount() &&
      pending->offer->valid()) {
    pending->pending_change = previous_change;
    published = true;
  }
#else
  (void)previous_change;
#endif
  if (!published) {
    LOG_WARN("Failed to publish clipboard file offer");
    // Reject metadata without starting a download, but explain why this
    // receiver cannot paste instead of leaving its user with a silent failure.
    pending->offer->Cancel();
    {
      std::lock_guard lock(file_progress_mutex_);
      const auto now = std::chrono::steady_clock::now();
      FileReceiveProgress notice;
      notice.id = ++next_file_progress_id_;
      notice.transfer.token = pending->token;
      notice.transfer.status = file_transfer::ReceiveStatus::Failed;
      notice.started = notice.updated = now;
      notice.offer_error = error;
      file_progress_ = notice;
      file_progress_session_ = session;
    }
    session->transfer->CancelReceive(pending->token);
    return;
  }
  if (!session->transfer->Current(pending->token) ||
      (viewer && (viewer->clipboard_file_generation_ != generation ||
                  !viewer->ClipboardFileSharingEnabled()))) {
    Clipboard::ClearFileOffer();
    reject();
    return;
  }
  {
    std::lock_guard lock(file_progress_mutex_);
    FileReceiveProgress notice;
    notice.id = ++next_file_progress_id_;
    notice.started = notice.updated = std::chrono::steady_clock::now();
    notice.transfer.token = pending->token;
    notice.transfer.offered = true;
#if defined(__APPLE__) || defined(_WIN32)
    notice.waiting_for_cache = prefetch;
#endif
    const auto& entries = pending->offer->entries();
    notice.transfer.files = entries.size();
    notice.transfer.name = entries.front().name;
    for (const auto& entry : entries) notice.transfer.total += entry.size;
    file_progress_ = std::move(notice);
    file_progress_session_ = session;
  }
  session->published_generation = generation;
  session->published_offer_authorized_ = pending->token;
  pending->revision = ++clipboard_revision_;
  last_files_.clear();
  last_files_change_ = Clipboard::ChangeCount();
  last_text_.clear(); local_files_ = false;
  deferred_file_session_.reset(); deferred_local_session_.reset();
  file_offer_ = std::move(pending);
  // Request() queues work on the existing transfer thread. The OS may have
  // requested a paste as well; both requests share one token and one cache.
  if (prefetch && !file_offer_->offer->Request()) ClearFileOffer();
#endif
}

void ClipboardController::ClearFileOffer() {
#ifndef __OHOS__
  if (!file_offer_) return;
  const auto session = file_offer_->session.lock();
  if (session) {
    session->published_offer_authorized_ = 0;
    session->transfer->CancelReceive(file_offer_->token);
  }
  {
    std::lock_guard lock(file_progress_mutex_);
    if (file_progress_ && file_progress_->transfer.token == file_offer_->token &&
        file_progress_session_.lock() == session) {
      auto& progress = file_progress_->transfer;
      if (file_offer_->offer->failed()) progress.status = file_transfer::ReceiveStatus::Failed;
      else if (progress.status == file_transfer::ReceiveStatus::Receiving)
        progress.status = file_transfer::ReceiveStatus::Cancelled;
      progress.offered = false;
      file_progress_->updated = std::chrono::steady_clock::now();
    }
  }
#if defined(__APPLE__) || defined(_WIN32)
  if (file_offer_->cached_change) Clipboard::ClearCachedFiles(file_offer_->cached_change);
#endif
  file_offer_->offer->Cancel();
  Clipboard::ClearFileOffer();
  file_offer_.reset();
#endif
}

void ClipboardController::StopFiles() {
  // Revoke platform callbacks before owners and pending promises disappear.
  ClearFileOffer();
  std::unordered_map<std::string, std::shared_ptr<FileSession>> sessions;
  { std::lock_guard lock(file_sessions_mutex_); sessions.swap(file_sessions_); }
  for (const auto& [_, session] : sessions) session->transfer->Stop();
  { std::lock_guard lock(pending_mutex_); pending_files_.reset(); }
  { std::lock_guard lock(file_progress_mutex_); file_progress_.reset(); file_progress_session_.reset(); }
}

std::optional<ClipboardController::FileReceiveProgress> ClipboardController::FileReceiveSnapshot() {
  std::lock_guard lock(file_progress_mutex_);
  return file_progress_;
}

void ClipboardController::CancelFileReceive(uint64_t id) {
  std::shared_ptr<FileSession> session;
  uint32_t token = 0;
  {
    std::lock_guard lock(file_progress_mutex_);
    if (!file_progress_ || file_progress_->id != id ||
        file_progress_->transfer.status != file_transfer::ReceiveStatus::Receiving) return;
    session = file_progress_session_.lock(); token = file_progress_->transfer.token;
  }
  if (file_offer_ && file_offer_->token == token && file_offer_->session.lock() == session)
    file_offer_->offer->Cancel();
  if (session) session->transfer->CancelReceive(token);
}

void ClipboardController::DismissFileReceive(uint64_t id) {
  std::lock_guard lock(file_progress_mutex_);
  if (!file_progress_ || file_progress_->id != id) return;
  dismissed_file_progress_id_ = id;
  file_progress_.reset(); file_progress_session_.reset();
}

}  // namespace crossdesk

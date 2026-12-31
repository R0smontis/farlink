/*
 * Clipboard image (PNG) synchronization — controller side of the chunked
 * binary wire protocol in libs/wire/include/clipboard_image_wire.h.
 *
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "clipboard_controller.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_error.h>

#include <shared_mutex>
#include <utility>

#include "clipboard.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "runtime/remote_session.h"

namespace crossdesk {

bool ClipboardController::ImageSessionActive(
    const std::string& remote_id, const std::shared_ptr<ImageSession>& session) {
  if (!session || !events_enabled_.load(std::memory_order_acquire) ||
      owner_.unattended_host_)
    return false;
  const auto events = session->events.lock();
  if (!events || !events->DataAllowed()) return false;
  if (session->controlling) {
    const auto viewer = session->viewer.lock();
    if (!viewer || viewer->closing_ ||
        owner_.FindRemoteSession(remote_id) != viewer ||
        viewer->peer_events_ != events ||
        !viewer->clipboard_image_supported_.load(std::memory_order_acquire))
      return false;
  } else if (!owner_.HostClipboardGrant(remote_id) || !owner_.IsAuthorizedController(remote_id) ||
             owner_.ControllerEvents(remote_id) != events) {
    return false;
  }
  std::lock_guard lock(image_sessions_mutex_);
  const auto found = image_sessions_.find(remote_id);
  return found != image_sessions_.end() && found->second == session;
}

void ClipboardController::SetImageSupport(const std::string& remote_id,
                                          PeerEventHandler* source,
                                          bool supported, bool feedback) {
#ifndef __OHOS__
  if (!events_enabled_.load(std::memory_order_acquire) ||
      owner_.unattended_host_)
    return;
  const auto viewer = owner_.FindRemoteSession(remote_id);
  const auto events =
      viewer ? viewer->peer_events_ : owner_.ControllerEvents(remote_id);
  if (!events || events.get() != source || !events->DataAllowed()) return;
  std::lock_guard lock(image_sessions_mutex_);
  if (!events_enabled_.load(std::memory_order_relaxed)) return;
  auto& slot = image_sessions_[remote_id];
  if (supported && slot && slot->events.lock() == events && slot->feedback == feedback) return;
  if (!supported) {
    image_sessions_.erase(remote_id);
    return;
  }
  auto session = std::make_shared<ImageSession>();
  session->events = events;
  session->viewer = viewer;
  session->controlling = bool(viewer);
  session->feedback = feedback;
  slot = std::move(session);
#endif
}

void ClipboardController::ForgetImage(const std::string& remote_id) {
  std::lock_guard lock(image_sessions_mutex_);
  image_sessions_.erase(remote_id);
}

void ClipboardController::ReceiveImageFrame(const char* data, size_t size,
                                            const std::string& remote_id,
                                            PeerEventHandler* source) {
#ifndef __OHOS__
  if (!events_enabled_.load(std::memory_order_acquire) ||
      owner_.unattended_host_ || !data)
    return;
  std::shared_ptr<ImageSession> session;
  {
    std::lock_guard lock(image_sessions_mutex_);
    const auto found = image_sessions_.find(remote_id);
    if (found != image_sessions_.end()) session = found->second;
  }
  if (!ImageSessionActive(remote_id, session) ||
      session->events.lock().get() != source)
    return;
  // Privacy gate: a viewer (controlling) session with clipboard disallowed —
  // view-only launch or control toggled off — must not let a remote host
  // assemble an image payload inside this process. The session itself is
  // preserved in image_sessions_ so regaining clipboard access does not
  // require a fresh capability negotiation; only the inbound frames drop.
  uint64_t generation;
  if (session->controlling) {
    const auto viewer = session->viewer.lock();
    if (!viewer || !viewer->clipboard_allowed_.load()) return;
    generation = viewer->input_generation_.load();
  } else {
    generation = owner_.HostClipboardGrant(remote_id);
    if (!generation) return;
  }
  if (size < clipboard_image::kHeaderBytes) return;
  const auto now = std::chrono::steady_clock::now();
  if (clipboard_image::Read32(data + 8) == clipboard_image::kProgress) {
    std::shared_ptr<clipboard_image::ImageFlow> flow;
    {
      std::lock_guard lock(session->assembly_mutex);
      flow = session->outbound.lock();
    }
    if (flow && flow->Acknowledge({data, size}, generation, now)) image_ready_.notify_one();
    return;
  }
  std::string receipt;
  clipboard_image::Assembler::Result result;
  uint64_t revision = 0;
  {
    std::lock_guard lock(session->assembly_mutex);
    if (session->generation != generation) {
      session->assembler = {};
      session->generation = generation;
      session->assembling_id = 0;
    }
    const auto id = clipboard_image::Read32(data + 12);
    if (session->assembling_id != id) {
      session->assembling_id = id;
      session->local_revision = local_revision_.load();
    }
    revision = session->local_revision;
    result = session->assembler.Receive({data, size}, now, session->feedback ? &receipt : nullptr);
  }
  if (!receipt.empty())
    SendImageFrame({remote_id, session, generation, {}}, receipt);
  if (!result.transfer_id || result.png.empty()) return;

  // Only the newest clipboard value matters. A completed image supersedes any
  // earlier pending image; the SDL thread applies it exactly like text.
  {
    std::lock_guard<std::mutex> lock(pending_mutex_);
    if (!events_enabled_.load(std::memory_order_relaxed)) return;
    pending_remote_image_ = std::move(result.png);
    pending_image_remote_id_ = remote_id;
    pending_image_session_ = session->viewer;
    // Snapshot the input generation alongside the session so ApplyPendingImage
    // can reject stale payloads exactly like ApplyPendingWrite does for text.
    pending_image_generation_ = generation;
    pending_image_revision_ = revision;
    pending_image_attempts_ = 0;
  }
  SDL_Event event{};
  event.type = event_type_;
  if (event_type_ != 0 && !SDL_PushEvent(&event)) {
    LOG_WARN("Failed to wake SDL loop for remote clipboard image: {}",
             SDL_GetError());
  }
#endif
}

void ClipboardController::ApplyPendingImage() {
#ifndef __OHOS__
  std::optional<std::string> png;
  std::string source_id;
  std::weak_ptr<gui_detail::RemoteSession> source_session;
  uint64_t generation = 0, revision = 0;
  unsigned attempts = 0;
  {
    std::lock_guard<std::mutex> lock(pending_mutex_);
    png.swap(pending_remote_image_);
    source_id.swap(pending_image_remote_id_);
    source_session.swap(pending_image_session_);
    generation = pending_image_generation_;
    revision = pending_image_revision_;
    attempts = pending_image_attempts_;
    pending_image_generation_ = 0;
  }
  if (!png || png->empty()) return;
  if (!events_enabled_.load(std::memory_order_acquire)) return;

  // Re-validate on the applying thread, mirroring ApplyPendingWrite exactly:
  // a viewer (controlling) payload must still match its session, have
  // clipboard_allowed_ and an unchanged input generation; a host-side write
  // from a controller must still come from an authorized connected controller.
  // Focus loss or session teardown between packet arrival and this deferred
  // write must not let a stale image reach the OS clipboard.
  if (!source_id.empty()) {
    if (auto props = owner_.FindRemoteSession(source_id)) {
      if (props != source_session.lock() ||
          !props->clipboard_allowed_.load() ||
          props->input_generation_.load() != generation) {
        return;
      }
    } else if (owner_.HostClipboardGrant(source_id) != generation || !owner_.IsAuthorizedController(source_id)) {
      return;
    }
  }

  // Validate once more on the applying thread: the wire assembler already
  // checks the signature, but the OS write below is the last gate before the
  // payload reaches local applications.
  if (!clipboard_image::ValidPngSignature(png->data(), png->size())) {
    LOG_WARN("Dropping remote clipboard image with invalid PNG signature");
    return;
  }

  if (revision != local_revision_.load()) return;
  ClearFileOffer();
  if (!Clipboard::SetImagePng(*png)) {
#ifdef _WIN32
    // An unrelated application may have the Win32 clipboard open. Retry
    // from later ticks only, subject to the same permission and copy epoch.
    if (attempts < 6) {
      std::lock_guard<std::mutex> lock(pending_mutex_);
      if (!pending_remote_image_ && !pending_remote_text_ && !pending_files_) {
        pending_remote_image_ = std::move(png);
        pending_image_remote_id_ = std::move(source_id);
        pending_image_session_ = std::move(source_session);
        pending_image_generation_ = generation;
        pending_image_revision_ = revision;
        pending_image_attempts_ = attempts + 1;
      }
      return;
    }
#else
    (void)attempts;
#endif
    LOG_ERROR("Failed to write remote clipboard image ({} bytes)", png->size());
    return;
  }

  // Echo suppression: record the payload hash both locally (this controller's
  // dedupe) and globally (the platform clipboard monitor), paired with the
  // post-write change count, before any clipboard-changed event can fire.
  const uint64_t hash = clipboard_image::HashPng(*png);
  Clipboard::NoteRemoteImageApplied(hash);
  last_image_hash_ = hash;
  const uint64_t change = Clipboard::ChangeCount();
  last_image_change_ = change;
  has_last_image_change_ = (change != 0);
  ++clipboard_revision_;
  last_text_.clear();
  last_files_.clear();
  local_files_ = false;
  deferred_local_session_.reset();
  deferred_file_session_.reset();
  LOG_INFO("Applied remote clipboard image: {} bytes from [{}]", png->size(),
           source_id);
#endif
}

void ClipboardController::SendImageToPeers(Clipboard::ImageEncoder encode) {
  if (!encode) return;
  std::vector<std::pair<std::string, std::shared_ptr<ImageSession>>> sessions;
  {
    std::lock_guard lock(image_sessions_mutex_);
    for (const auto& entry : image_sessions_) sessions.push_back(entry);
  }
  ImageJob job{std::move(encode), {}, clipboard_revision_.load(), next_image_transfer_id_++};
  if (!next_image_transfer_id_) next_image_transfer_id_ = 1;
  for (const auto& [remote, session] : sessions) {
    if (!ImageSessionActive(remote, session)) continue;
    const auto events = session->events.lock();
    if (!events) continue;
    uint64_t generation;
    if (session->controlling) {
      const auto viewer = session->viewer.lock();
      if (!viewer || !viewer->clipboard_allowed_ || !viewer->connection_established_) continue;
      generation = viewer->input_generation_.load();
    } else {
      generation = owner_.HostClipboardGrant(remote);
      if (!generation) continue;
    }
    if (auto pacer = owner_.transfers_.PacerFor(events.get(), remote)) {
      job.targets.push_back({remote, session, generation, {}, std::move(pacer), {}});
    }
  }
  if (job.targets.empty()) return;
  std::lock_guard lock(image_send_mutex_);
  if (!events_enabled_) return;
  pending_image_send_ = std::move(job);
  if (!image_sender_.joinable()) image_sender_ = std::thread([this] { RunImageSender(); });
  image_ready_.notify_one();
}

bool ClipboardController::SendImageFrame(const ImageTarget& target, const std::string& frame) {
  const auto session = target.session.lock();
  if (!ImageSessionActive(target.remote, session)) return false;
  const auto events = session->events.lock();
  if (!events) return false;
  auto callback = events->EnterCallback();
  if (!callback || !events->DataAllowed()) return false;
  if (!session->controlling) {
    return owner_.HostClipboardGrant(target.remote) == target.generation &&
           owner_.SendControllerData(target.remote, frame.data(), frame.size(),
                                      owner_.clipboard_label_.c_str()) == 0;
  }
  const auto viewer = session->viewer.lock();
  std::shared_lock lock(owner_.remote_sessions_mutex_);
  return viewer && !viewer->closing_ && viewer->peer_ && viewer->connection_established_ &&
         viewer->clipboard_allowed_ && viewer->input_generation_ == target.generation &&
         MiniRtcSendReliableDataFrame(viewer->peer_, frame.data(), frame.size(),
                                      viewer->clipboard_label_.c_str()) == 0;
}

void ClipboardController::RunImageSender() {
  // One latest image, shared across the approved peers. A slow uplink never
  // blocks clipboard polling, other recipients or the UI input loop.
  using namespace std::chrono_literals;
  std::unique_lock lock(image_send_mutex_);
  while (events_enabled_) {
    image_ready_.wait(lock, [&] { return !events_enabled_ || pending_image_send_; });
    if (!events_enabled_) break;
    auto job = std::move(*pending_image_send_);
    pending_image_send_.reset();
    lock.unlock();
    using Step = clipboard_image::ImageFlow::Step;
    auto png = job.encode();
    job.encode = {};
    if (!png || png->empty() || png->size() > clipboard_image::kMaxImageBytes ||
        !events_enabled_ || job.revision != clipboard_revision_
#ifdef _WIN32
        || Clipboard::IsEchoOfRemoteImage(clipboard_image::HashPng(*png))
#endif
    ) {
      if (!png) LOG_WARN("Clipboard image conversion failed or exceeded the PNG size limit");
      lock.lock();
      continue;
    }
    std::erase_if(job.targets, [&](auto& target) {
      auto session = target.session.lock();
      if (!session) return true;
      target.flow = std::make_shared<clipboard_image::ImageFlow>(std::move(target.pacer),
          job.id, static_cast<uint32_t>(png->size()), target.generation, session->feedback);
      std::lock_guard guard(session->assembly_mutex);
      session->outbound = target.flow;
      return false;
    });
    while (!job.targets.empty() && events_enabled_ && job.revision == clipboard_revision_) {
      bool progress = false;
      for (auto it = job.targets.begin(); it != job.targets.end();) {
        if (!events_enabled_ || job.revision != clipboard_revision_) break;
        auto& target = *it;
        const auto now = std::chrono::steady_clock::now();
        if (now < target.retry_at) {
          ++it;
          continue;
        }
        if (target.pending.empty()) {
          const auto step = target.flow->Next(*png, target.pending, now);
          if (step == Step::Wait) {
            ++it;
            continue;
          }
          if (step == Step::Finished) {
            it = job.targets.erase(it);
            continue;
          }
        }
        // Next() reserves the sequence number and pacing budget. Retry
        // that exact chunk on temporary backpressure, never skip a chunk.
        // SendImageFrame rechecks the original grant on every attempt.
        if (SendImageFrame(target, target.pending)) {
          target.pending.clear();
          target.retries = 0;
          progress = true;
          ++it;
        } else if (++target.retries <= 6) {
          target.retry_at = now + 5ms * target.retries;
          ++it;
        } else {
          it = job.targets.erase(it);
        }
      }
      if (!progress && !job.targets.empty()) {
        lock.lock();
        if (events_enabled_ && !pending_image_send_) image_ready_.wait_for(lock, 2ms);
        lock.unlock();
      }
    }
    lock.lock();
  }
}

void ClipboardController::StopImageSender() {
  {
    std::lock_guard lock(image_send_mutex_);
    pending_image_send_.reset();
  }
  image_ready_.notify_all();
  if (image_sender_.joinable()) image_sender_.join();
}

}  // namespace crossdesk

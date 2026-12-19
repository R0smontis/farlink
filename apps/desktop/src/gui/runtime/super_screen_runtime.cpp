#include "runtime/gui_runtime.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <shared_mutex>
#include <utility>

#include <stream_names.h>

#ifdef _WIN32
#include "interactive_desktop.h"
#endif
#include "rd_log.h"

namespace crossdesk {
namespace {

std::string SuperScreenReply(SuperScreenCommand command, const char* error = nullptr) {
  RemoteAction reply{};
  reply.type = ControlType::super_screen_status;
  if (error) {
    command.accepted = false;
    command.error = error;
  }
  reply.super_screen = std::move(command);
  return reply.to_json();
}

}  // namespace

void SessionDeviceManager::ExpireSuperScreenRequests() {
  const auto now = std::chrono::steady_clock::now();
  if (now < next_super_screen_timeout_poll_) return;
  next_super_screen_timeout_poll_ = now + std::chrono::milliseconds(250);
  std::shared_lock sessions_lock(owner_.remote_sessions_mutex_);
  for (auto it = super_screen_deadlines_.begin(); it != super_screen_deadlines_.end();) {
    const auto found = owner_.remote_sessions_.find(it->first);
    if (found == owner_.remote_sessions_.end() || !found->second->super_screen_pending_)
      it = super_screen_deadlines_.erase(it);
    else
      ++it;
  }
  for (const auto& [id, session] : owner_.remote_sessions_) {
    if (!session->super_screen_pending_.load(std::memory_order_relaxed)) continue;
    std::lock_guard request_lock(session->super_screen_mutex_);
    if (!session->super_screen_pending_.load(std::memory_order_relaxed)) continue;
    auto& request = session->super_screen_state_;
    auto& timer = super_screen_deadlines_[id];
    const auto binding = session->media_binding_.load(std::memory_order_relaxed);
    if (timer.binding != binding || timer.request != request.request_id) {
      // The helper can spend up to two minutes installing a driver. Allow
      // time for authorization, both capture checks and topology restoration.
      timer = {binding, request.request_id, now + std::chrono::minutes(3)};
    }
    const bool disconnected = session->closing_ ||
        session->connection_status_ != MiniRtcConnectionConnected;
    if (!disconnected && now < timer.expires) continue;
    request.accepted = false;
    request.error = disconnected ? "super_screen_cancelled" : "super_screen_timeout";
    session->super_screen_pending_.store(false, std::memory_order_release);
    super_screen_deadlines_.erase(id);
  }
}

void GuiRuntime::HandleSuperScreenAction(const std::string& remote_id,
                                        PeerEventHandler* source,
                                        const std::string& source_id,
                                        const RemoteAction& action) {
  if (action.type == ControlType::super_screen_status) {
    auto session = FindRemoteSession(remote_id);
    if (!session || session->peer_events_.get() != source || session->closing_ ||
        source_id != session->control_data_label_ ||
        session->connection_status_ != MiniRtcConnectionConnected)
      return;
    std::lock_guard lock(session->super_screen_mutex_);
    auto& current = session->super_screen_state_;
    // A reply can complete only the outstanding request. In particular a late
    // success cannot revive an expired request. Zero is an adoption snapshot.
    if (action.super_screen.request_id != current.request_id ||
        (current.request_id && !session->super_screen_pending_)) return;
    // Core's Tick refreshes the version periodically. Snapshots read both
    // fields under this lock, so no callback into the engine is needed.
    current = action.super_screen;
    session->super_screen_pending_.store(false, std::memory_order_release);
    return;
  }
  if (action.type != ControlType::super_screen || !source ||
      (source_id != control_data_label_ && source_id != kWebControlStream) ||
      !IsAuthorizedController(remote_id) || (managed_host_frontend_ && !source->IsDirect()))
    return;
#ifdef _WIN32
  if (unattended_host_ && !IsCurrentSessionUserDesktopActive()) return;
#else
  if (unattended_host_) return;
#endif
  const auto events = ControllerEvents(remote_id);
  if (events.get() != source || !source->DataAllowed()) return;
  const auto controllers = ConnectedControllers();
  if (std::find(controllers.begin(), controllers.end(), remote_id) ==
      controllers.end()) return;
#ifdef _WIN32
  {
    std::lock_guard lock(super_screen_commands_mutex_);
    if (super_screen_commands_.size() < 8) {
      super_screen_commands_.push_back({remote_id, events, action.super_screen});
      return;
    }
  }
  const auto message = SuperScreenReply(action.super_screen, "super_screen_busy");
#else
  const auto message = SuperScreenReply(action.super_screen, "super_screen_driver_missing");
#endif
  // Transport sends can reenter session callbacks. Never hold the queue lock.
  if (message.empty() || SendControllerData(remote_id, message.data(), message.size(),
                                            control_data_label_.c_str()) != 0)
    LOG_WARN("Super Screen rejection delivery failed for controller");
}

void GuiRuntime::HandleSuperScreenChanges() {
  devices_.ExpireSuperScreenRequests();
#ifdef _WIN32
  const auto send_status = [this](const std::string& id, SuperScreenCommand command,
                                  const char* error = nullptr) {
    const auto message = SuperScreenReply(std::move(command), error);
    if (message.empty() || SendControllerData(id, message.data(), message.size(),
                                              control_data_label_.c_str()) != 0)
      LOG_WARN("Super Screen status delivery failed for controller");
  };
  std::deque<PendingSuperScreenCommand> commands;
  {
    std::lock_guard lock(super_screen_commands_mutex_);
    commands.swap(super_screen_commands_);
  }
  std::deque<PendingSuperScreenCommand> deferred;
  for (auto& request : commands) {
    const auto source = request.source.lock();
    if (stopping_ || !source || !source->IsActive() || !source->DataAllowed() ||
        source != ControllerEvents(request.remote_id) ||
        !IsAuthorizedController(request.remote_id) ||
        (managed_host_frontend_ && !source->IsDirect()) ||
        (unattended_host_ && !IsCurrentSessionUserDesktopActive()))
      continue;
    // Both features rewrite the desktop topology. Retire the session output
    // first and apply this request once Windows has removed it.
    if (request.command.enabled && !session_virtual_leases_.empty()) {
      if (RetireSessionVirtualForSuperScreen()) deferred.push_back(std::move(request));
      else send_status(request.remote_id, request.command, "super_screen_busy");
      continue;
    }
    if (!devices_.RequestSuperScreen(request.remote_id, request.command))
      send_status(request.remote_id, request.command, "super_screen_cancelled");
  }
  if (!deferred.empty()) {
    std::lock_guard lock(super_screen_commands_mutex_);
    super_screen_commands_.insert(super_screen_commands_.begin(),
        std::make_move_iterator(deferred.begin()), std::make_move_iterator(deferred.end()));
  }

  const auto owner_active = [this](const std::string& remote_id) {
    if (stopping_ || (unattended_host_ && !IsCurrentSessionUserDesktopActive()) ||
        !IsAuthorizedController(remote_id))
      return false;
    const auto events = ControllerEvents(remote_id);
    if (!events || !events->IsActive() || !events->DataAllowed() ||
        (managed_host_frontend_ && !events->IsDirect())) return false;
    const auto controllers = ConnectedControllers();
    return std::find(controllers.begin(), controllers.end(), remote_id) !=
           controllers.end();
  };
  devices_.UpdateSuperScreen(owner_active);
  for (auto& completion : devices_.TakeSuperScreenCompletions()) {
    if (!owner_active(completion.remote_id)) continue;
    send_status(completion.remote_id, std::move(completion.command));
  }
#endif
}

}  // namespace crossdesk

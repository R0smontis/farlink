#include "runtime/gui_runtime.h"

#include <algorithm>

#include <stream_names.h>

#ifdef _WIN32
#include "rd_log.h"
#endif

namespace crossdesk {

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
    if (current.request_id &&
        static_cast<int32_t>(action.super_screen.request_id - current.request_id) < 0)
      return;
    // Core's Tick refreshes the version periodically. Snapshots read both
    // fields under this lock, so no callback into the engine is needed.
    current = action.super_screen;
    session->super_screen_pending_.store(false, std::memory_order_relaxed);
    return;
  }
  if (action.type != ControlType::super_screen || !source ||
      (source_id != control_data_label_ && source_id != kWebControlStream) ||
      !IsAuthorizedController(remote_id) || unattended_host_ ||
      (managed_host_frontend_ && !source->IsDirect()))
    return;
  const auto events = ControllerEvents(remote_id);
  if (events.get() != source || !source->DataAllowed()) return;
  const auto controllers = ConnectedControllers();
  if (std::find(controllers.begin(), controllers.end(), remote_id) ==
      controllers.end()) return;
  std::lock_guard lock(super_screen_commands_mutex_);
  if (super_screen_commands_.size() >= 8) return;
  super_screen_commands_.push_back({remote_id, events, action.super_screen});
}

void GuiRuntime::HandleSuperScreenChanges() {
#ifdef _WIN32
  std::deque<PendingSuperScreenCommand> commands;
  {
    std::lock_guard lock(super_screen_commands_mutex_);
    commands.swap(super_screen_commands_);
  }
  for (const auto& request : commands) {
    const auto source = request.source.lock();
    if (stopping_ || !source || !source->IsActive() || !source->DataAllowed() ||
        source != ControllerEvents(request.remote_id) ||
        !IsAuthorizedController(request.remote_id) ||
        (managed_host_frontend_ && !source->IsDirect()) || unattended_host_)
      continue;
    devices_.RequestSuperScreen(request.remote_id, request.command);
  }

  const auto owner_active = [this](const std::string& remote_id) {
    if (stopping_ || unattended_host_ || !IsAuthorizedController(remote_id))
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
    RemoteAction status{};
    status.type = ControlType::super_screen_status;
    status.super_screen = std::move(completion.command);
    const auto message = status.to_json();
    if (message.empty() || SendControllerData(completion.remote_id,
            message.data(), message.size(), control_data_label_.c_str()) != 0)
      LOG_WARN("Super Screen status delivery failed for controller");
  }
#endif
}

}  // namespace crossdesk

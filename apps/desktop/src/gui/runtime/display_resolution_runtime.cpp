#include "runtime/gui_runtime.h"

#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <array>
#include <mutex>

#include "rd_log.h"

#ifdef _WIN32
#include "interactive_desktop.h"
#include "platform/windows/screen_capturer/display_resolution_win.h"
#elif defined(__APPLE__)
#include "platform/macos/screen_capturer/display_resolution_mac.h"
#include "screen_lock.h"
#elif defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/screen_capturer/display_resolution_linux.h"
#endif

namespace crossdesk {
namespace {
// Serialize transport and background queries with native mode changes:
// EnumDisplaySettings caches the current enumeration.
std::mutex native_display_resolution_mutex;

#ifdef _WIN32
// The driver helper may first need its service, or the user's consent.
constexpr auto kSessionVirtualCreateTimeout = std::chrono::seconds(30);
// Windows retires the output after the helper has closed its device.
constexpr auto kSessionVirtualReleaseTimeout = std::chrono::seconds(15);
#elif defined(__APPLE__)
constexpr auto kSessionVirtualCreateTimeout = std::chrono::seconds(8);
constexpr auto kSessionVirtualReleaseTimeout = std::chrono::seconds(3);
#endif
} // namespace

std::vector<DisplayResolutionInfo> GuiRuntime::QueryHostDisplayResolutions() {
#ifdef _WIN32
  std::lock_guard lock(native_display_resolution_mutex);
  return QueryWindowsDisplayResolutions(devices_.display_info_list());
#elif defined(__APPLE__)
  std::lock_guard lock(native_display_resolution_mutex);
  return QueryMacDisplayResolutions(devices_.display_info_list());
#elif defined(__linux__) && !defined(__OHOS__)
  std::lock_guard lock(native_display_resolution_mutex);
  return QueryLinuxDisplayResolutions(devices_.display_info_list());
#else
  return {};
#endif
}

void GuiRuntime::QueueDisplayResolutionChange(
    const std::string &id, PeerEventHandler *source,
    const DisplayResolutionChange &change) {
  const auto epoch = display_resolution_epoch_.load();
  const auto events = ControllerEvents(id);
  if (events.get() != source || !IsAuthorizedController(id))
    return;
  std::lock_guard lock(display_resolution_commands_mutex_);
  if (display_resolution_commands_.size() >= 32)
    return;
  display_resolution_commands_.push_back({id, events, change, epoch});
}

void GuiRuntime::QueueSessionVirtualDisplay(const std::string& id,
    PeerEventHandler* source, const SessionVirtualDisplayCommand& command) {
  const auto events = ControllerEvents(id);
  if (events.get() != source || !IsAuthorizedController(id)) return;
  std::lock_guard lock(display_resolution_commands_mutex_);
  const auto startup = initial_display_resolutions_.find(id);
  if (startup == initial_display_resolutions_.end() || startup->second.source.lock() != events ||
      !startup->second.state.connected || session_virtual_commands_.size() >= 8) return;
  session_virtual_commands_.push_back({id, events, startup->second.generation, command,
      DisplayResolutionState::Clock::now() + std::chrono::seconds(3)});
}

bool GuiRuntime::SessionVirtualControllerActive(const PendingSessionVirtualDisplay& request) {
  const auto source = request.source.lock();
  const bool host_blocked =
#ifdef _WIN32
      unattended_host_ && !IsCurrentSessionUserDesktopActive();
#else
      unattended_host_;
#endif
  if (stopping_ || host_blocked ||
      !source || !source->IsActive() || !source->DataAllowed() ||
      (managed_host_frontend_ && !source->IsDirect()) ||
      source != ControllerEvents(request.remote_id) || !IsAuthorizedController(request.remote_id) ||
      !ControllerWantsVideo(request.remote_id)) return false;
  {
    std::shared_lock lock(connection_status_mutex_);
    if (incoming_sessions_.WatchOnly(request.remote_id)) return false;
  }
  std::lock_guard lock(display_resolution_commands_mutex_);
  const auto startup = initial_display_resolutions_.find(request.remote_id);
  return startup != initial_display_resolutions_.end() && startup->second.generation == request.generation &&
         startup->second.source.lock() == source;
}

void GuiRuntime::SendSessionVirtualResult(const PendingSessionVirtualDisplay& request,
    bool accepted, const std::string& key) {
  if (!SessionVirtualControllerActive(request)) return;
  RemoteAction reply{};
  reply.type = ControlType::session_virtual_display_status;
  reply.virtual_display = request.command;
  reply.virtual_display.accepted = accepted;
  if (request.command.create && accepted) reply.virtual_display.display_key = key;
  const auto message = reply.to_json();
  SendControllerData(request.remote_id, message.data(), message.size(), control_data_label_.c_str());
}

#if defined(__APPLE__) || defined(_WIN32)
void GuiRuntime::BeginSessionVirtualRelease(SessionVirtualLease& lease) {
  lease.releasing = true;
  devices_.ReleaseSessionVirtualDisplay(lease.native_id);
  lease.next_probe = DisplayResolutionState::Clock::now();
  lease.deadline = lease.next_probe + kSessionVirtualReleaseTimeout;
  next_display_resolution_poll_ = 0;
}
#endif

bool GuiRuntime::SetSessionVirtualKeepOnDisconnect(const std::string& remote_id,
                                                   bool keep) {
#if defined(__APPLE__) || defined(_WIN32)
  const auto identity = VerifiedController(remote_id);
  if (keep && (!identity || identity->public_key.empty())) return false;
  std::lock_guard lock(display_resolution_commands_mutex_);
  const auto current = initial_display_resolutions_.find(remote_id);
  if (current == initial_display_resolutions_.end() || !current->second.state.connected)
    return false;
  session_virtual_keep_intent_[current->second.generation] =
      keep ? identity->public_key : std::string{};
  return true;
#else
  (void)remote_id;
  (void)keep;
  return false;
#endif
}

#ifdef _WIN32
bool GuiRuntime::RetireSessionVirtualForSuperScreen() {
  bool any_waiting = false;
  for (auto& lease : session_virtual_leases_) {
    if (!lease.releasing) {
      if (lease.pending) {
        SendSessionVirtualResult(*lease.pending, false);
        lease.pending.reset();
      }
      BeginSessionVirtualRelease(lease);
    }
    if (DisplayResolutionState::Clock::now() < lease.deadline) {
      any_waiting = true;
    }
  }
  return any_waiting;
}
#endif

void GuiRuntime::HandleSessionVirtualDisplay(bool shutdown) {
#if defined(__APPLE__) || defined(_WIN32)
  using namespace std::chrono_literals;
  using Clock = DisplayResolutionState::Clock;
  const auto same_owner = [](const auto& a, const auto& b) {
    return a.remote_id == b.remote_id && a.generation == b.generation;
  };
  // The transport acknowledges keep before removing a generation. Check
  // liveness first: a disconnect racing this tick either leaves the lease
  // active for one more tick, or its intent is already visible below.
  std::array<bool, kSessionVirtualDisplayLimit> active{};
  for (size_t i = 0; i < session_virtual_leases_.size(); ++i) {
    const auto& lease = session_virtual_leases_[i];
    active[i] = !shutdown && !lease.releasing && !lease.detached &&
                SessionVirtualControllerActive(lease.owner);
  }
  decltype(session_virtual_keep_intent_) keep_intents;
  {
    std::lock_guard lock(display_resolution_commands_mutex_);
    keep_intents.swap(session_virtual_keep_intent_);
  }
  // Privacy covers own the desktop exclusively; Super Screen (slots 0..1) can
  // coexist with additional extended session virtual displays (slots 2..5).
  const auto blocked = [&] {
    return privacy_.Requested() || privacy_.Engaged();
  };
  for (size_t i = 0; i < session_virtual_leases_.size(); ++i) {
    auto& lease = session_virtual_leases_[i];
    if (lease.releasing) continue;
    if (!lease.detached) {
      const auto intent = keep_intents.find(lease.owner.generation);
      if (intent != keep_intents.end()) lease.retain_for_key = intent->second;
    }
    if (shutdown) {
      lease.pending.reset();
      BeginSessionVirtualRelease(lease);
    } else if (!lease.detached && !active[i]) {
      if (!lease.retain_for_key.empty() && !lease.key.empty()) {
        lease.detached = true;
        lease.pending.reset();
      } else {
        if (lease.pending) SendSessionVirtualResult(*lease.pending, false);
        lease.pending.reset();
        BeginSessionVirtualRelease(lease);
      }
    }
  }
  // A LAN route gets a fresh transient ID on every join. Rebind only to the
  // same signed device on an admitted interactive connection, never a probe.
  if (!shutdown && std::any_of(session_virtual_leases_.begin(), session_virtual_leases_.end(),
                               [](const auto& l) { return l.detached && !l.releasing; })) {
    for (const auto& id : ConnectedControllers(Demand::video)) {
      const auto subscription = preview_subscriptions_.Get(id);
      if (!subscription || subscription->fps != 60) continue;
      {
        std::shared_lock lock(connection_status_mutex_);
        if (incoming_sessions_.WatchOnly(id)) continue;
      }
      PendingSessionVirtualDisplay current{};
      {
        std::lock_guard lock(display_resolution_commands_mutex_);
        const auto it = initial_display_resolutions_.find(id);
        if (it == initial_display_resolutions_.end() || !it->second.state.connected) continue;
        current = {id, it->second.source, it->second.generation, {0, true, true, {}}};
      }
      const auto verified = VerifiedController(id);
      if (!verified || !SessionVirtualControllerActive(current)) continue;
      for (auto& lease : session_virtual_leases_) {
        if (!lease.detached || lease.releasing || lease.retain_for_key != verified->public_key)
          continue;
        RemoteAction resumed{};
        resumed.type = ControlType::session_virtual_display_status;
        resumed.virtual_display = {0, true, true, lease.key};
        const auto message = resumed.to_json();
        if (SendControllerData(id, message.data(), message.size(), control_data_label_.c_str()) != 0)
          continue;
        lease.owner = current;
        lease.detached = false;
        lease.retain_for_key.clear();
      }
    }
  }
#endif
  std::vector<PendingSessionVirtualDisplay> commands;
  {
    std::lock_guard lock(display_resolution_commands_mutex_);
    if (shutdown) session_virtual_commands_.clear();
#if defined(__APPLE__) || defined(_WIN32)
    // HostInfo can reach a mobile viewer before UpdateInteractions starts
    // capture. Keep early creates in the bounded queue, never delay releases.
    // The normal path below still checks authorization and session generation.
    else if (!screen_capturer_is_started_ && !session_virtual_commands_.empty() && !blocked()) {
      const auto now = Clock::now();
      auto& queue = session_virtual_commands_;
      for (auto it = queue.begin(); it != queue.end();) {
        if (it->command.create && now < it->capture_deadline) {
          ++it;
        } else {
          commands.push_back(std::move(*it));
          it = queue.erase(it);
        }
      }
    }
#endif
    else commands.swap(session_virtual_commands_);
  }
  for (auto& request : commands) {
    if (!SessionVirtualControllerActive(request)) continue;
#if defined(__APPLE__) || defined(_WIN32)
    if (request.command.create && !blocked()) {
      if (session_virtual_leases_.size() < devices_.SessionVirtualLimit() &&
          session_virtual_leases_.size() < active.size()) {
        const auto id = devices_.CreateSessionVirtualDisplay(request.command.mode);
        if (id) {
          const auto now = Clock::now();
          session_virtual_leases_.push_back(SessionVirtualLease{
              id, request, {}, std::move(request),
              now + kSessionVirtualCreateTimeout, now, false, {}, false});
          last_session_virtual_release_.reset();
          continue;
        }
      }
    } else if (!request.command.create) {
      auto it = std::find_if(session_virtual_leases_.begin(), session_virtual_leases_.end(),
                             [&](const SessionVirtualLease& l) {
                               return !l.key.empty() &&
                                      l.key == request.command.display_key &&
                                      !l.pending &&
                                      !l.detached && same_owner(l.owner, request);
                             });
      if (it != session_virtual_leases_.end()) {
        it->owner = request;
        it->detached = false;
        it->retain_for_key.clear();
        it->pending = std::move(request);
        if (!it->releasing) BeginSessionVirtualRelease(*it);
        else it->deadline = Clock::now() + kSessionVirtualReleaseTimeout;
        continue;
      }
      if (last_session_virtual_release_ && same_owner(*last_session_virtual_release_, request) &&
          last_session_virtual_release_->command.display_key == request.command.display_key) {
        AnnounceHostCapabilities(request.remote_id);
        SendSessionVirtualResult(request, true);
        continue;
      }
    }
#endif
    SendSessionVirtualResult(request, false);
  }
#if defined(__APPLE__) || defined(_WIN32)
  const auto now = Clock::now();
  for (auto it = session_virtual_leases_.begin(); it != session_virtual_leases_.end();) {
    auto& lease = *it;
    if (!lease.releasing && !lease.pending) {
      ++it;
      continue;
    }
    if (!shutdown && now < lease.next_probe) {
      ++it;
      continue;
    }
    lease.next_probe = now + 200ms;
    if (lease.releasing) {
      if (devices_.SessionVirtualDisplayGone(lease.native_id)) {
        if (!lease.key.empty()) {
          display_resolution_restoration_.ForgetRemovedDisplay(lease.key);
          last_session_virtual_release_ = lease.owner;
          last_session_virtual_release_->command.display_key = std::move(lease.key);
        }
        if (lease.pending) {
          AnnounceHostCapabilities(lease.pending->remote_id);
          SendSessionVirtualResult(*lease.pending, true);
        }
        it = session_virtual_leases_.erase(it);
        continue;
      }
      if (now >= lease.deadline) {
        if (lease.pending) {
          SendSessionVirtualResult(*lease.pending, false);
          lease.pending.reset();
        }
        lease.next_probe = now + 2s;
        // The Mac may have temporarily made this the only active output.
        // Retry once another desktop is available, just as on Windows.
        devices_.ReleaseSessionVirtualDisplay(lease.native_id);
      }
      ++it;
      continue;
    }
    bool failed = now >= lease.deadline || blocked();
#ifdef _WIN32
    failed = failed || devices_.SessionVirtualDisplayFailed(lease.native_id);
#endif
    if (failed) {
      SendSessionVirtualResult(*lease.pending, false);
      lease.pending.reset();
      BeginSessionVirtualRelease(lease);
      ++it;
      continue;
    }
    std::string key;
    if (!devices_.BindSessionVirtualDisplay(lease.native_id, key)) {
      ++it;
      continue;
    }
    if (!SessionVirtualControllerActive(lease.owner)) {
      lease.pending.reset();
      BeginSessionVirtualRelease(lease);
      ++it;
      continue;
    }
    lease.key = std::move(key);
    AnnounceHostCapabilities(lease.pending->remote_id);
    SendSessionVirtualResult(*lease.pending, true, lease.key);
    lease.pending.reset();
    next_display_resolution_poll_ = 0;
    ++it;
  }
#endif
}

void GuiRuntime::BeginDisplayResolutionStartup(const std::string &id,
                                               PeerEventHandler *source) {
  const auto events = ControllerEvents(id);
  if (events.get() != source) return;
  std::lock_guard lock(display_resolution_commands_mutex_);
  auto &initial = initial_display_resolutions_[id];
  if (initial.source.lock() != events) initial = {};
  initial.source = events;
  if (!initial.state.connected)
    initial.generation = ++next_display_resolution_startup_;
  initial.state.Begin(SDL_GetTicks());
}

void GuiRuntime::ReceiveDisplayResolutionStartup(
    const std::string &id, PeerEventHandler *source,
    std::vector<DisplayResolutionPreference> preferences) {
  const auto events = ControllerEvents(id);
  if (events.get() != source) return;
  std::lock_guard lock(display_resolution_commands_mutex_);
  auto &initial = initial_display_resolutions_[id];
  if (initial.source.lock() != events) initial = {};
  initial.source = events;
  initial.state.Receive(std::move(preferences));
}

bool GuiRuntime::DisplayResolutionsReadyForCapture(const std::string &id) {
#ifdef _WIN32
  if (devices_.SuperScreenOwnsTopology()) return true;
#endif
  std::lock_guard lock(display_resolution_commands_mutex_);
  if (!id.empty()) {
    const auto found = initial_display_resolutions_.find(id);
    return found == initial_display_resolutions_.end() ||
           found->second.state.ReadyWithClock([] { return SDL_GetTicks(); });
  }
  const auto now = SDL_GetTicks();
  return std::all_of(initial_display_resolutions_.begin(),
      initial_display_resolutions_.end(), [&](const auto &entry) {
        return entry.second.state.Ready(now);
      });
}

bool GuiRuntime::ApplyHostDisplayResolution(const DisplayResolutionChange &change) {
#ifdef _WIN32
  if (devices_.SuperScreenOwnsTopology()) return false;
#endif
  const auto available = QueryHostDisplayResolutions();
  const auto selected = std::find_if(available.begin(), available.end(),
      [&](const auto& info) {
        return change.restore ? info.display_id == change.display_id && info.display_key == change.display_key
                              : SupportsDisplayResolution(info, change);
      });
  // Unsupported or stale requests must never create a restoration record.
  if (selected == available.end()) return false;
  if (!change.restore && DisplayChangeApplied(*selected, change)) return true;
  const auto displays = devices_.display_info_list();
  std::lock_guard lock(native_display_resolution_mutex);
#ifdef _WIN32
  if (!IsCurrentSessionUserDesktopActive()) return false;
  if (change.restore) return display_resolution_restoration_.RestoreOne(change.display_key);
  return display_resolution_restoration_.Apply(change.display_key,
      [&] { return CaptureWindowsDisplayResolution(displays, change); },
      [&] { return ApplyWindowsDisplayResolution(displays, change); });
#elif defined(__APPLE__)
  if (!CGPreflightScreenCaptureAccess() || QueryScreenLock() != ScreenLockState::unlocked) return false;
  if (change.restore) return display_resolution_restoration_.RestoreOne(change.display_key);
  return display_resolution_restoration_.Apply(change.display_key,
      [&] { return CaptureMacDisplayResolution(displays, change); },
      [&] { return ApplyMacDisplayResolution(displays, change); });
#elif defined(__linux__) && !defined(__OHOS__)
  if (change.restore) return display_resolution_restoration_.RestoreOne(change.display_key);
  return display_resolution_restoration_.Apply(change.display_key,
      [&] { return CaptureLinuxDisplayResolution(displays, change); },
      [&] { return ApplyLinuxDisplayResolution(displays, change); });
#else
  return false;
#endif
}

void GuiRuntime::RestoreHostDisplayResolutions(bool force) {
#ifdef _WIN32
  // Keep the restore epoch pending until Super Screen has restored CCD.
  if (devices_.SuperScreenOwnsTopology()) return;
#endif
  const auto epoch = display_resolution_epoch_.load();
  const bool disconnected = epoch != handled_display_resolution_epoch_;
  handled_display_resolution_epoch_ = epoch;
  if (display_resolution_restoration_.Empty())
    return;
  const auto now = SDL_GetTicks();
  // A disconnect boundary must survive a rapid reconnect. Otherwise retry
  // failed restoration only while idle, without disrupting an active session.
  if (!disconnected && !force &&
      (now < next_display_resolution_restore_ ||
       !ConnectedControllers(Demand::video).empty()))
    return;
  next_display_resolution_restore_ = now + 2000;
  std::lock_guard lock(native_display_resolution_mutex);
#ifdef _WIN32
  if (!IsCurrentSessionUserDesktopActive())
    return;
#endif
  if (display_resolution_restoration_.RestoreAll())
    LOG_INFO("Restored original display modes after remote control");
  else if (disconnected || force)
    LOG_WARN("Could not restore every display mode; will retry while idle");
  next_display_resolution_poll_ = 0;
}

void GuiRuntime::HandleDisplayResolutionChanges() {
  RestoreHostDisplayResolutions();
  HandleSessionVirtualDisplay();
  HandleSuperScreenChanges();
  std::vector<std::pair<std::string, InitialDisplayResolutions>> initial;
  {
    std::lock_guard lock(display_resolution_commands_mutex_);
    for (auto &[id, startup] : initial_display_resolutions_) {
      if (!startup.state.NeedsApply()) continue;
#ifdef _WIN32
      if (devices_.SuperScreenOwnsTopology()) {
        // Consume the startup preference once. Replaying it after restoration
        // would resize an unrelated physical display in the same session.
        startup.state.applied = true;
        startup.state.preferences.clear();
        continue;
      }
#endif
      initial.emplace_back(id, startup);
    }
  }
  for (const auto &entry : initial) {
    const auto &id = entry.first;
    const auto &startup = entry.second;
    const auto source = startup.source.lock();
    const auto active = [&] {
      if (stopping_ || !source || !source->IsActive() ||
          source != ControllerEvents(id) || !IsAuthorizedController(id))
        return false;
      std::lock_guard lock(display_resolution_commands_mutex_);
      const auto found = initial_display_resolutions_.find(id);
      return found != initial_display_resolutions_.end() &&
             found->second.generation == startup.generation &&
             found->second.source.lock() == source;
    };
    // Connected and metadata callbacks can interleave with this tick. Keep
    // early preferences pending until admission has actually been committed.
    if (!active() || !ControllerWantsVideo(id)) continue;
    for (const auto &preference : startup.state.preferences) {
      RestoreHostDisplayResolutions();
      if (!active()) break;
      const auto available = QueryHostDisplayResolutions();
      const auto display = std::find_if(available.begin(), available.end(),
          [&](const auto& info) {
            return ConfigCenter::MatchesDisplayPreferenceKey(info.display_key, preference.display_key);
          });
      if (display == available.end()) continue;
      // Resolve a fresh slot from the native identity: hotplug can reorder the
      // list, and another display must never inherit the remembered mode.
      const DisplayResolutionChange change{display->display_id,
          display->display_key, preference.resolution};
      if (!ApplyHostDisplayResolution(change))
        LOG_INFO("Remembered display resolution is unavailable; keeping current mode");
    }
    RestoreHostDisplayResolutions();
    {
      std::lock_guard lock(display_resolution_commands_mutex_);
      const auto found = initial_display_resolutions_.find(id);
      if (found != initial_display_resolutions_.end() &&
          found->second.source.lock() == source &&
          found->second.generation == startup.generation) {
        found->second.state.applied = true;
        found->second.state.preferences.clear();
      }
    }
    if (active() && !startup.state.preferences.empty())
      AnnounceHostCapabilities(id);
  }
  std::deque<PendingDisplayResolution> commands;
  {
    std::lock_guard lock(display_resolution_commands_mutex_);
    commands.swap(display_resolution_commands_);
  }
  for (const auto &command : commands) {
    RestoreHostDisplayResolutions();
    const auto source = command.source.lock();
    if (stopping_ || command.epoch != display_resolution_epoch_.load() ||
        !source || !source->IsActive() ||
        source != ControllerEvents(command.remote_id) ||
        !IsAuthorizedController(command.remote_id))
      continue;
    RemoteAction reply;
    reply.type = command.change.restore ? ControlType::restore_display_resolution_status :
        command.change.scale_percent ? ControlType::display_scale_status : ControlType::display_resolution_status;
    reply.resolution_change = command.change;
    reply.resolution_change.accepted = ApplyHostDisplayResolution(command.change);
    reply.display_resolutions = QueryHostDisplayResolutions();
    if (reply.resolution_change.accepted &&
        (command.change.scale_percent > 0 || command.change.refresh_hz > 0)) {
      const auto reflected = [&] {
        return std::any_of(reply.display_resolutions.begin(),
            reply.display_resolutions.end(), [&](const auto& d) {
              return DisplayChangeApplied(d, command.change);
            });
      };
      for (int attempt = 0; attempt < 4 && !reflected(); ++attempt) {
        SDL_Delay(40);
        reply.display_resolutions = QueryHostDisplayResolutions();
      }
    }
    if (managed_host_frontend_ && !source->IsDirect())
      OmitDisplaySourceCapabilities(reply.display_resolutions);
    const auto message = reply.to_json();
    SendControllerData(command.remote_id, message.data(), message.size(),
                       control_data_label_.c_str());
    next_display_resolution_poll_ = 0;
  }
  // The transport can disconnect while a synchronous native mode switch is
  // in progress. Restore that change on this tick as well.
  RestoreHostDisplayResolutions();
  const auto now = SDL_GetTicks();
#ifdef _WIN32
  // Flutter calls Tick on its window thread. Never run a periodic mode
  // enumeration there, or enqueue work behind a still-running probe.
  if (!display_poll_.valid()) {
    if (now < next_display_resolution_poll_) return;
    next_display_resolution_poll_ = now + 2000;
    if (ConnectedControllers(Demand::video).empty()) return;
    display_poll_epoch_ = display_resolution_epoch_.load();
    display_poll_ = std::async(std::launch::async, [displays = devices_.display_info_list()] {
      std::lock_guard lock(native_display_resolution_mutex);
      return QueryWindowsDisplayResolutions(displays);
    });
    return;
  }
  if (display_poll_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
  auto current = display_poll_.get();
  // A mode command, virtual-output change or disconnect invalidates a
  // poll even if the old and new displays occupy the same slot.
  if (!next_display_resolution_poll_ || display_poll_epoch_ != display_resolution_epoch_.load()) {
    next_display_resolution_poll_ = 0;
    return;
  }
  const auto controllers = ConnectedControllers(Demand::video);
  if (controllers.empty()) return;
#else
  if (now < next_display_resolution_poll_) return;
  next_display_resolution_poll_ = now + 2000;
  const auto controllers = ConnectedControllers(Demand::video);
  if (controllers.empty()) return;
  auto current = QueryHostDisplayResolutions();
#endif
#if defined(_WIN32) || defined(__APPLE__)
  // Display drivers may remove all outputs for a moment. Publishing that
  // intermediate state makes older invited clients disconnect permanently.
  // An explicitly released lease must still be announced immediately.
  const bool missing = std::any_of(session_virtual_leases_.begin(), session_virtual_leases_.end(),
      [&current](const auto& lease) {
        return !lease.releasing && !lease.key.empty() &&
               std::none_of(current.begin(), current.end(), [&](const auto& d) {
                 return d.display_key == lease.key;
               });
      });
  if (missing) {
    if (!incomplete_topology_since_) incomplete_topology_since_ = now;
    if (now - incomplete_topology_since_ < 6000) {
      next_display_resolution_poll_ = now + 300;
      return;
    }
  } else {
    incomplete_topology_since_ = 0;
  }
#endif
  if (current == last_display_resolutions_)
    return;
  last_display_resolutions_ = std::move(current);
  // Re-advertise after local changes/hotplug as well as remote requests. The
  // optional host-info extension is harmless to pre-feature controllers. The
  // wake station address is attached per direct LAN controller only.
  // Gamepad capabilities carry the individual admission ticket.
  for (const auto &id : controllers) {
    if (!IsAuthorizedController(id)) continue;
    const bool direct_controller = id.rfind("lan/", 0) == 0;
    const auto message = BuildHostInformation(false, {}, direct_controller,
                                              &last_display_resolutions_, false, id);
    if (message.empty()) continue;
    SendControllerData(id, message.data(), message.size(),
                       control_data_label_.c_str());
  }
}

} // namespace crossdesk

#include "signaling_binding.h"  // Winsock must precede Windows headers.
#include "farlink_core.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <set>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>
#include <thread>

#include <nlohmann/json.hpp>

#include "common/filesystem_utf8.h"
#include "config_center.h"
#include "core_video_bridge.h"
#include "display_sources_snapshot.h"
#include "features/settings/bitrate_cap_preset.h"
#include "features/settings/video_quality_preset.h"
#include "network/lan/wake_on_lan.h"
#include "path_manager.h"
#include "platform.h"
#include "platform/machine_identity.h"
#include "platform/video_renderer.h"
#include "privacy_report_snapshot.h"
#ifdef __APPLE__
#include "platform/macos/virtual_display/mac_headless_display_options.h"
#endif
#include "rd_log.h"
#include "runtime/gui_runtime.h"

namespace crossdesk {
namespace {

char* DuplicateString(const std::string& s) {
  auto* out = static_cast<char*>(std::malloc(s.size() + 1));
  if (!out) return nullptr;
  std::memcpy(out, s.data(), s.size());
  out[s.size()] = '\0';
  return out;
}

const char* PlatformName(HostPlatform p) {
  switch (p) {
    case HostPlatform::Windows: return "windows";
    case HostPlatform::MacOS: return "macos";
    case HostPlatform::Linux: return "linux";
    case HostPlatform::Android: return "android";
    case HostPlatform::IOS: return "ios";
    default: return "unknown";
  }
}

const char* LocalPlatformLabel() {
#if defined(_WIN32)
  return "windows";
#elif defined(__APPLE__)
  return "macos";
#elif defined(__linux__)
  return "linux";
#else
  return "unknown";
#endif
}

const char* ConnectionStatusName(MiniRtcConnectionStatus status) {
  switch (status) {
    case MiniRtcConnectionStatus::MiniRtcConnectionConnected: return "connected";
    case MiniRtcConnectionStatus::MiniRtcConnectionConnecting: return "connecting";
    case MiniRtcConnectionStatus::MiniRtcConnectionGathering: return "connecting";
    case MiniRtcConnectionStatus::MiniRtcConnectionDisconnected: return "disconnected";
    case MiniRtcConnectionStatus::MiniRtcConnectionFailed: return "failed";
    case MiniRtcConnectionStatus::MiniRtcConnectionClosed:
    default: return "closed";
  }
}

const char* SignalStatusName(MiniRtcSignalStatus status) {
  switch (status) {
    case MiniRtcSignalStatus::MiniRtcSignalConnected: return "connected";
    case MiniRtcSignalStatus::MiniRtcSignalConnecting: return "connecting";
    case MiniRtcSignalStatus::MiniRtcSignalReconnecting: return "reconnecting";
    case MiniRtcSignalStatus::MiniRtcSignalFailed: return "failed";
    case MiniRtcSignalStatus::MiniRtcSignalClosed:
    default: return "closed";
  }
}

const char* TraversalModeName(MiniRtcTraversalMode mode) {
  switch (mode) {
    case MiniRtcTraversalMode::MiniRtcTraversalP2P: return "direct";
    case MiniRtcTraversalMode::MiniRtcTraversalRelay: return "relay";
    default: return "unknown";
  }
}

}  // namespace

class FarlinkCoreEngine : public GuiRuntime {
 public:
  explicit FarlinkCoreEngine(std::string version)
      : app_version_(std::move(version)) {}

  ~FarlinkCoreEngine() {
    Shutdown();
  }

  int Start() {
    if (started_) return 0;
    path_manager_ = std::make_unique<PathManager>(platform::kMachineAppName);
    if (!path_manager_) return -1;

    exec_log_path_ = path_manager_->GetLogPath().string();
    dll_log_path_ = exec_log_path_;
    InitLogger(exec_log_path_);

    const auto cache_dir = path_manager_->GetCachePath();
    if (!path_manager_->CreateDirectories(cache_dir)) return -1;
    cache_path_ = cache_dir.string();
    config_center_ = std::make_unique<ConfigCenter>(cache_path_ + "/config.ini");
    incoming_assistance_allowed_.store(config_center_->IsFlutterRemoteAssistAllowed());

    InitializeTrustedDevices(path_manager_->GetConfigPath() / "trusted-devices");
    InitializePairedContacts(path_manager_->GetConfigPath() / "paired-contacts");
    LoadAccountSession();

    std::strncpy(signal_server_ip_self_,
                 config_center_->GetSignalServerHost().c_str(),
                 sizeof(signal_server_ip_self_) - 1);
    const int signal_port = config_center_->GetSignalServerPort();
    if (signal_port > 0 && signal_port <= 65535) {
      std::snprintf(signal_server_port_self_, sizeof(signal_server_port_self_),
                    "%d", signal_port);
    }

    settings_.Load();
    if (thumbnail_) {
      thumbnail_->SetSavePreviews(config_center_->IsSaveRemotePreviews());
    }
    SyncPrivacyScreenSettings();

    // Audio & events only: Flutter owns windowing/video surfaces.
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    if (!SDL_Init(SDL_INIT_AUDIO | SDL_INIT_EVENTS)) {
      LOG_WARN("SDL audio/events init failed in farlink_core: {}", SDL_GetError());
    } else {
      sdl_inited_ = true;
    }

    devices_.Initialize();
    CreateConnectionPeer();
    modules_inited_ = true;
    InitializeLan();
#ifdef __APPLE__
    RefreshMacPermissionStatus(true);
#endif
    started_ = true;
    BumpVersion();
    LOG_INFO("FarlinkCore started (version={})", app_version_);
    return 0;
  }

  void Shutdown() {
    if (!started_) return;
    started_ = false;
    BeginShutdown();
    while (!ShutdownDrained()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    remote_input_.Stop();
    privacy_.Disable();
    clipboard_.Shutdown();
    keyboard_.ReleaseAllRemotePressedKeys("core_exit");
    devices_.DestroyDevices();
    privacy_.Shutdown();
    devices_.DestroyFactories();
    devices_.DestroyAudioOutput();
    if (sdl_inited_) {
      SDL_Quit();
      sdl_inited_ = false;
    }
  }

  void Tick(bool lan_visible) {
    if (!started_) return;
    TickLan(lan_visible);
    HandleRejectedCredentials();
    TickControllerTrust();
    if (HandleAccountEvents()) {
      BumpVersion();
    }
    HandleRecentConnections();
    HandleConnectionStatusChange();
    HandlePendingRejoins();
    HandlePendingPresenceProbe();
    HandlePresenceProbeTimeout();
    HandleDisplayResolutionChanges();
    HandlePrivacy();
    HandleCursorModes();
    devices_.UpdateInteractions();
    PollPortForward();
    transfers_.Poll();
    TickPairedContacts();
    if (!controlled_remote_id_.empty()) keyboard_.SendHeartbeat(false);
    HandleSessionCleanup();
    std::erase_if(file_transfer_grants_, [](const auto& entry) {
      const auto session = entry.second.session.lock();
      return !session || session->closing_;
    });
    if (!dismissed_sessions_.empty()) {
      std::unique_lock lock(remote_sessions_mutex_);
      std::erase_if(dismissed_sessions_, [&](const auto& id) {
        const auto it = remote_sessions_.find(id);
        if (it == remote_sessions_.end()) return true;
        if (!it->second->closing_ || session_cleanup_tasks_.contains(id)) return false;
        remote_sessions_.erase(it);
        return true;
      });
    }
    if (signal_rebuild_pending_ && !connection_peer_cleanup_.valid()) {
      signal_rebuild_pending_ = false;
      CreateConnectionPeer();
    }
#ifdef __APPLE__
    RefreshMacPermissionStatus(false);
#endif
    AttachVideoBridgesToSessions();
    ConfirmDisplaySources();
    SyncVideoSubscriptions();
    // Refresh version periodically (10 Hz) while sessions/presence are active
    const auto now = std::chrono::steady_clock::now();
    if (now - last_bump_ >= std::chrono::milliseconds(200)) {
      last_bump_ = now;
      BumpVersion();
    }
  }

  uint64_t StateVersion() const {
    return state_version_.load(std::memory_order_acquire);
  }

  void SetVideoCallback(FarlinkVideoFrameCallback cb, void* user_data) {
    std::lock_guard lock(*video_cb_mutex_);
    *video_cb_fn_ = cb;
    *video_cb_user_data_ = user_data;
  }

  int ConnectDevice(const std::string& remote_id, const std::string& password,
                    bool remember_password, bool view_only) {
    if (remote_id.empty() || !signal_connected_.load()) return -1;
    dismissed_sessions_.erase(remote_id);
    const char* credential = password.c_str();
    if (password.empty()) {
      const auto saved = std::find_if(recent_connections_.begin(), recent_connections_.end(),
          [&](const auto& entry) {
            const auto& recent = entry.second;
            return recent.remote_id == remote_id && recent.lan.device_id.empty() && recent.remember_password;
          });
      if (saved != recent_connections_.end()) credential = saved->second.password.c_str();
    }
    if (!*credential) return -1;
    const int rc = ConnectTo(remote_id, credential, remember_password, true);
    if (rc == 0) cloud_watch_requests_[remote_id] = view_only;
    if (auto session = FindRemoteSession(remote_id)) {
      if (!session->closing_) ApplyWatchRequest(*session, view_only);
      AttachVideoBridge(*session);
    }
    BumpVersion();
    return rc;
  }

  std::string ConnectLanEndpoint(const std::string& address, unsigned port,
                                 const std::string& password, bool remember_password,
                                 const std::string& saved_device_id, bool view_only) {
    if (address.empty() || port == 0 || port > 65535 || !LanAvailable() ||
        (lan_connecting_ && !lan_connecting_->closing)) return {};
    lan_view_only_pending_ = view_only;
    ConnectLan(address, port, password, remember_password, saved_device_id);
    BumpVersion();
    if (!lan_error_.empty() || !lan_connecting_) return {};
    return lan_connecting_->key;
  }

  void DisconnectDevice(const std::string& remote_id) {
    cloud_watch_requests_.erase(remote_id);
    CancelPendingConnection(remote_id);
    if (controlled_remote_id_ == remote_id) controlled_remote_id_.clear();
    if (auto session = FindRemoteSession(remote_id)) {
      CloseRemoteSession(std::move(session));
      dismissed_sessions_.insert(remote_id);
    }
    BumpVersion();
  }

  int ReconnectSignal() {
    const int rc = ForceSignalReconnect();
    BumpVersion();
    return rc;
  }

  int RenameDevice(const std::string& remote_id, const std::string& alias) {
    if (!config_center_ || remote_id.empty()) return -1;
    const int rc = config_center_->SetRecentConnectionAlias(remote_id, alias);
    reload_recent_connections_ = true;
    BumpVersion();
    return rc;
  }

  int DeleteDevice(const std::string& remote_id) {
    if (!thumbnail_ || remote_id.empty()) return -1;
    const int rc = thumbnail_->DeleteThumbnail(remote_id);
    NotePairedContactRemoved(remote_id);
    reload_recent_connections_ = true;
    BumpVersion();
    return rc;
  }

  int WakeDevice(const std::string& wake_mac) {
    const auto parsed = lan::ParseMacAddress(wake_mac);
    if (!parsed) return -1;
    std::string err;
    return lan::SendMagicPacket(*parsed, {}, 9, &err) ? 0 : -2;
  }

  void AccountLogin(const std::string& u, const std::string& p,
                    const std::string& totp) {
    StartAccountLogin(u, p, totp);
    BumpVersion();
  }

  void AccountRegister(const std::string& invite, const std::string& u,
                       const std::string& p) {
    StartAccountRegister(invite, u, p);
    BumpVersion();
  }

  void AccountSync() {
    StartAccountSync();
    BumpVersion();
  }

  void AccountLogout() {
    StartAccountLogout();
    BumpVersion();
  }

  void AccountRevokeDevice(const std::string& device_id) {
    StartAccountRevokeDevice(device_id);
    BumpVersion();
  }

  int RemoveTrusted(const std::string& public_key) {
    const bool ok = RemoveTrustedDevice(public_key);
    BumpVersion();
    return ok ? 0 : -1;
  }

  int SetTrustedOnly(bool enabled) {
    if (!config_center_) return -1;
    const int rc = config_center_->SetTrustedDevicesOnly(enabled);
    BumpVersion();
    return rc;
  }

  int SessionSetQuality(const std::string& remote_id, int quality_preset,
                        int target_fps, int bitrate_cap_bps, int true_color) {
    auto session = FindRemoteSession(remote_id);
    if (!session) return -1;
    if ((quality_preset >= kVideoQualityPresetCount) ||
        (target_fps > 0 && !IsValidVideoFrameRate(target_fps))) return -2;
    // Chroma is negotiated when the peer is created, not a live encoder setting.
    if (true_color >= 0 && session->true_color_444_ != (true_color != 0)) return -2;
    const auto& key = session->device_preference_key_;
    if (quality_preset >= 0) {
      session->video_quality_preset_.store(quality_preset,
                                           std::memory_order_relaxed);
      if (!key.empty()) config_center_->SetVideoQualityPreset(key, quality_preset);
    }
    if (target_fps > 0) {
      std::lock_guard lock(session->video_settings_mutex_);
      session->requested_video_frame_rate_ = target_fps;
      session->video_settings_.frame_rate = target_fps;
      if (!key.empty()) config_center_->SetDeviceVideoFrameRatePreference(key, target_fps);
    }
    if (bitrate_cap_bps >= 0) {
      session->video_bitrate_cap_bps_.store(bitrate_cap_bps,
                                            std::memory_order_relaxed);
      session->custom_bitrate_enabled_.store(bitrate_cap_bps > 0,
                                             std::memory_order_relaxed);
      if (bitrate_cap_bps > 0) {
        session->custom_bitrate_mbps_.store(
            std::max(1, bitrate_cap_bps / 1000000), std::memory_order_relaxed);
      }
      if (!key.empty()) {
        config_center_->SetVideoBitrateCapBps(key, bitrate_cap_bps);
        config_center_->SetCustomBitrateEnabled(key, false);
      }
    }
    session->preview_needs_sync_.store(true, std::memory_order_relaxed);
    BumpVersion();
    return 0;
  }

  int SessionSelectDisplay(const std::string& remote_id, int display_index) {
    auto session = FindRemoteSession(remote_id);
    if (!InteractiveSessionReady(session) || display_index < 0) return -1;
    std::string key;
    {
      std::scoped_lock lock(session->remote_version_mutex_, session->display_resolution_mutex_);
      if (display_index >= static_cast<int>(session->display_info_list_.size())) return -2;
      const auto& displays = session->display_resolution_.displays;
      const auto source = std::find_if(displays.begin(), displays.end(),
          [&](const auto& d) { return d.display_id == display_index && d.source_selectable; });
      if (source != displays.end()) key = source->display_key;
      else if (std::any_of(displays.begin(), displays.end(), [](const auto& d) { return d.source_selectable; }))
        return -2; // Do not issue an unbound switch for a hole in a modern topology.
    }
    if (!key.empty()) return RequestDisplaySource(*session, display_index, key) ? -1 : 0;
    RemoteAction action{};
    action.type = ControlType::display_id;
    action.d = display_index;
    if (SendSessionAction(*session, action) != 0) return -1;
    if (confirming_display_sources_.erase(remote_id)) {
      std::lock_guard lock(session->display_resolution_mutex_);
      session->display_resolution_.selecting.reset();
      session->display_resolution_.source_error = "";
    }
    RememberSelectedDisplay(*session, display_index);
    return 0;
  }

  const char* RequestDisplaySource(RemoteSession& s, int slot, const std::string& key) {
    RemoteAction action{};
    action.type = ControlType::select_display_source;
    auto& request = action.resolution_change;
    request.display_id = slot;
    request.display_key = key;
    {
      std::lock_guard lock(s.display_resolution_mutex_);
      request.request_id = s.display_resolution_.BeginSource(slot, key, DisplayResolutionState::Clock::now());
      if (!request.request_id) return "display_unavailable";
    }
    // Install the pending identity before the send: a local peer can reply immediately.
    if (SendSessionAction(s, action) != 0) {
      std::lock_guard lock(s.display_resolution_mutex_);
      auto& state = s.display_resolution_;
      if (state.selecting && state.selecting->id == request.request_id) {
        state.selecting.reset();
        state.source_error = "send_failed";
      }
      BumpVersion();
      return "send_failed";
    }
    confirming_display_sources_.insert(s.remote_id_);
    BumpVersion();
    return nullptr;
  }

  void RememberSelectedDisplay(RemoteSession& target, int display_index) {
    const bool display_changed = target.selected_display_ != display_index;
    target.selected_display_ = display_index;
    // The same normalized point can map to a different desktop location.
    // Let the next binary scroll use its existing reliable pointer sync.
    if (display_changed)
      target.last_pointer_synced_.store(false, std::memory_order_relaxed);
    target.preview_needs_sync_ = true;
    if (!target.device_preference_key_.empty())
      config_center_->SetSelectedDisplay(target.device_preference_key_, display_index);
    BumpVersion();
  }

  int SessionSetWatchOnly(const std::string& remote_id, bool watch_only) {
    auto session = FindRemoteSession(remote_id);
    if (!session) return -1;
    if (session->view_only_locked_.load(std::memory_order_relaxed)) return -2;
    session->watch_only_.store(watch_only, std::memory_order_relaxed);
    session->enable_mouse_control_ = !watch_only;
    session->control_mouse_ = !watch_only;
    if (!session->device_preference_key_.empty())
      config_center_->SetWatchModeEnabled(session->device_preference_key_, watch_only);
    BumpVersion();
    return 0;
  }

  int SessionSetCursorMode(const std::string& remote_id, int cursor_mode) {
    auto session = FindRemoteSession(remote_id);
    if (!session || cursor_mode < 0 || cursor_mode > 2 ||
        !session->supports_cursor_modes_ || session->watch_only_ || session->view_only_locked_) return -1;
    RemoteAction action{};
    action.type = ControlType::cursor_mode_request;
    action.cursor_mode = static_cast<CursorMode>(cursor_mode);
    if (SendSessionAction(*session, action) != 0) return -1;
    if (!session->device_preference_key_.empty())
      config_center_->SetDeviceCursorMode(session->device_preference_key_, cursor_mode);
    BumpVersion();
    return 0;
  }

  int SessionSetGameMouse(const std::string& remote_id, bool enabled) {
    auto session = FindRemoteSession(remote_id);
    if (!session) return -1;
    if (enabled && !session->supports_relative_mouse_.load()) return -2;
    game_mode_active_ = enabled;
    game_mode_target_ = enabled ? remote_id : std::string{};
    BumpVersion();
    return 0;
  }

  int SessionSetAudioMuted(const std::string& remote_id, bool muted) {
    auto session = FindRemoteSession(remote_id);
    if (!session) return -1;
    if (muted) {
      MuteRemoteAudio(session);
    } else {
      UnmuteRemoteAudio(session);
    }
    session->audio_capture_button_pressed_ = !muted;
    if (!session->device_preference_key_.empty())
      config_center_->SetRemoteAudioEnabled(session->device_preference_key_, !muted);
    BumpVersion();
    return 0;
  }

  int SessionSetVolume(const std::string& remote_id, int percent) {
    auto session = FindRemoteSession(remote_id);
    if (!session || percent < 0 || percent > 100) return -1;
    {
      std::lock_guard lock(audio_delivery_mutex_);
      devices_.SetAudioVolume(remote_id, static_cast<float>(percent) / 100.0f);
    }
    if (!session->device_preference_key_.empty())
      config_center_->SetAudioVolumePercent(session->device_preference_key_, percent);
    BumpVersion();
    return 0;
  }

  int SessionSetHostMute(const std::string& remote_id, bool muted) {
    auto session = FindRemoteSession(remote_id);
    if (!session || !session->host_mute_supported_.load() || session->watch_only_.load() ||
        session->view_only_locked_.load()) return -1;
    RemoteAction action{};
    action.type = ControlType::host_mute;
    action.a = muted;
    if (SendSessionAction(*session, action) != 0) return -1;
    session->host_mute_requested_.store(muted, std::memory_order_relaxed);
    BumpVersion();
    return 0;
  }

  int SessionSetPrivacy(const std::string& remote_id, bool enabled) {
    auto session = FindRemoteSession(remote_id);
    if (!session || session->watch_only_ || session->view_only_locked_) return -1;
    {
      std::lock_guard lock(session->privacy_status_mutex_);
      if (!session->privacy_desktop_available_ || !session->privacy_status_.supported) return -1;
    }
    RemoteAction action{};
    action.type = ControlType::privacy_command;
    action.pc.flag = enabled ? PrivacyCommandFlag::enable : PrivacyCommandFlag::disable;
    action.pc.block_local_input = true;
    if (SendSessionAction(*session, action) != 0) return -1;
    BumpVersion();
    return 0;
  }

  std::string SessionTool(const std::string& remote_id, const std::string& request) {
    using Json = nlohmann::json;
    const auto reply = [](bool ok, const std::string& error = {}) {
      return Json{{"ok", ok}, {"error", error}}.dump();
    };
    if (request.size() > 4096) return reply(false, "invalid_request");
    const auto command = Json::parse(request, nullptr, false);
    if (!command.is_object() || !command.contains("op") || !command["op"].is_string())
      return reply(false, "invalid_request");
    const auto& op = command["op"].get_ref<const std::string&>();
    const auto integer = [&](const char* key, int max) {
      const auto value = command.find(key);
      if (value == command.end() || !value->is_number_integer() || *value < 1 || *value > max)
        return 0;
      return value->get<int>();
    };
    auto session = FindRemoteSession(remote_id);
    if (op == "display_sources") {
      if (!session || session->closing_ || session->connection_status_ != MiniRtcConnectionConnected)
        return reply(false, "session_not_connected");
      Json result{{"ok", true}};
      AppendSessionDisplays(result, *session);
      return result.dump();
    }
    if (!InteractiveSessionReady(session)) return reply(false, "session_not_allowed");
    if (op == "select_display_source") {
      const auto id = command.find("display_id"), key = command.find("display_key");
      if (id == command.end() || !id->is_number_integer() || *id < 0 ||
          *id >= kMaxResolutionDisplays || key == command.end() || !key->is_string())
        return reply(false, "invalid_display_source");
      const auto slot = id->get<int>();
      const auto& identity = key->get_ref<const std::string&>();
      if (const auto* error = RequestDisplaySource(*session, slot, identity)) return reply(false, error);
      return Json{{"ok", true}, {"requested_display", slot}}.dump();
    }
    if (op == "ports") {
      const auto snapshot = PortForwardSnapshot(remote_id);
      Json rules = Json::array();
      for (const auto& rule : snapshot.engine.rules)
        rules.push_back({{"local_port", rule.local_port}, {"remote_port", rule.remote_port}});
      return Json{{"ok", true}, {"admitted", PortForwardClientActive(remote_id)},
          {"rules", std::move(rules)}, {"active_connections", snapshot.engine.open_streams},
          {"error", snapshot.engine.last_error}}.dump();
    }
    if (op == "add_port" || op == "remove_port") {
      const auto local = integer("local_port", 65535);
      if (!local) return reply(false, "invalid_port");
      if (op == "remove_port")
        return RemovePortForwardRule(remote_id, local, true)
            ? reply(true) : reply(false, "port_rule_not_found");
      const auto remote = integer("remote_port", 65535);
      if (!remote) return reply(false, "invalid_port");
      std::string error;
      return reply(AddPortForwardRule(remote_id, local, remote, true, &error), error);
    }
    if (op == "lock_windows") {
      if (session->remote_platform_atomic_.load() != HostPlatform::Windows)
        return reply(false, "unsupported");
      RemoteAction action{};
      action.type = ControlType::service_command;
      action.c.flag = ServiceCommandFlag::lock_workstation;
      return SendSessionAction(*session, action) == 0 ? reply(true) : reply(false, "send_failed");
    }
    if (op != "display_modes" && op != "set_display_mode")
      return reply(false, "unsupported");
    RemoteAction action{};
    action.type = ControlType::display_resolution;
    {
      std::lock_guard lock(session->display_resolution_mutex_);
      auto& resolution = session->display_resolution_;
      resolution.Expire(SDL_GetTicks());
      const auto display = std::find_if(resolution.displays.begin(), resolution.displays.end(),
          [&](const auto& current) { return current.display_id == session->selected_display_; });
      if (display == resolution.displays.end()) return reply(false, "display_unavailable");
      if (op == "display_modes") {
        Json modes = Json::array();
        for (const auto& mode : display->modes) modes.push_back({mode.width, mode.height});
        return Json{{"ok", true}, {"modes", std::move(modes)},
            {"current", {display->current.width, display->current.height}},
            {"pending", resolution.pending}, {"failed", resolution.failed}}.dump();
      }
      const DisplayResolution target{integer("width", 32768), integer("height", 32768)};
      const DisplayResolutionChange change{display->display_id, display->display_key, target};
      if (resolution.pending) return reply(false, "display_busy");
      if (!SupportsDisplayResolution(*display, change)) return reply(false, "invalid_display_mode");
      if (display->current == target) return reply(true);
      if (!resolution.Begin(change, SDL_GetTicks())) return reply(false, "invalid_display_mode");
      action.resolution_change = resolution.requested;
    }
    if (SendSessionAction(*session, action) == 0) return reply(true);
    std::lock_guard lock(session->display_resolution_mutex_);
    auto& state = session->display_resolution_;
    if (state.requested.request_id == action.resolution_change.request_id) {
      state.pending = false;
      state.failed = true;
    }
    return reply(false, "send_failed");
  }

  std::string FileTransferCommand(const std::string& remote_id,
                                  const std::string& command_json) {
    using Json = nlohmann::json;
    const auto failure = [](const char* error) {
      return Json{{"ok", false}, {"error", error}}.dump();
    };
    if (command_json.size() > 65536) return failure("invalid_request");
    const auto command = Json::parse(command_json, nullptr, false);
    if (!command.is_object() || !command.contains("op") ||
        !command["op"].is_string()) return failure("invalid_request");
    const auto op = command["op"].get<std::string>();
    const auto session = FindRemoteSession(remote_id);
    if (op == "poll") {
      const bool authorized = FileTransferGranted(remote_id, session);
      Json result{{"ok", true}, {"connected", InteractiveSessionReady(session)},
                  {"authorized", authorized},
                  {"browser_supported", transfers_.BrowserSupported(remote_id)},
                  {"generation", transfers_.browser().Generation(remote_id)},
                  {"tasks", Json::array()}, {"events", Json::array()}};
      for (const auto& info : transfers_.BrowserTransfers(remote_id)) {
        using Status = FileTransferState::FileTransferStatus;
        const char* status = "failed";
        switch (info.status) {
          case Status::Queued: status = "queued"; break;
          case Status::Sending: status = "sending"; break;
          case Status::Receiving: status = "receiving"; break;
          case Status::Completed: status = "completed"; break;
          case Status::Failed: status = "failed"; break;
          case Status::Cancelling: status = "cancelling"; break;
          case Status::Cancelled: status = "cancelled"; break;
        }
        result["tasks"].push_back({{"id", info.file_id}, {"name", info.file_name},
            {"size", info.file_size}, {"transferred", info.sent_bytes},
            {"rate_bps", info.rate_bps}, {"receiving", info.receiving},
            {"status", status}});
      }
      if (authorized) {
        for (auto& event : transfers_.browser().TakeEvents(remote_id))
          result["events"].push_back({{"id", event.id}, {"result", std::move(event.result)}});
      }
      return result.dump(-1, ' ', false, Json::error_handler_t::replace);
    }
    if (!InteractiveSessionReady(session)) return failure("session_not_allowed");
    if (op == "open") {
      if (!transfers_.OpenBrowser(remote_id)) return failure("session_not_allowed");
      std::shared_lock lock(remote_sessions_mutex_);
      file_transfer_grants_[remote_id] = {session, session->peer_events_,
          transfers_.browser().Generation(remote_id)};
      return Json{{"ok", true}}.dump();
    }
    if (!FileTransferGranted(remote_id, session)) return failure("consent_required");
    const auto text = [&](const char* key) {
      const auto found = command.find(key);
      return found != command.end() && found->is_string() &&
          found->get_ref<const std::string&>().size() <= 4096 &&
          found->get_ref<const std::string&>().find('\0') == std::string::npos;
    };
    if (op == "list") {
      if (!text("path") || !command.contains("local") ||
          !command["local"].is_boolean()) return failure("invalid_request");
      const bool local = command["local"].get<bool>();
      if (!local && !transfers_.BrowserSupported(remote_id)) return failure("browser_unsupported");
      const auto id = transfers_.browser().List(remote_id, command["path"].get<std::string>(), local);
      return Json{{"ok", true}, {"id", id}}.dump();
    }
    if (op == "cancel_list" || op == "cancel") {
      const auto id = command.find("id");
      if (id == command.end() || !id->is_number_unsigned() ||
          id->get<uint64_t>() == 0 || id->get<uint64_t>() > UINT32_MAX)
        return failure("invalid_request");
      const auto file_id = id->get<uint32_t>();
      if (op == "cancel_list") {
        transfers_.browser().CancelList(remote_id, file_id);
      } else {
        const auto tasks = transfers_.BrowserTransfers(remote_id);
        const auto task = std::find_if(tasks.begin(), tasks.end(),
            [file_id](const auto& info) { return info.file_id == file_id; });
        if (task == tasks.end()) return failure("already_finished");
        using Status = FileTransferState::FileTransferStatus;
        if (task->status != Status::Queued && task->status != Status::Sending &&
            task->status != Status::Receiving) return failure("already_finished");
        if (task->receiving && !transfers_.BrowserSupported(remote_id))
          return failure("receive_cancel_unsupported");
        transfers_.CancelBrowserTransfer(remote_id, file_id);
      }
      return Json{{"ok", true}}.dump();
    }
    if (op == "send") {
      if (!text("path")) return failure("invalid_request");
      return transfers_.ProcessSelectedFile(command["path"].get<std::string>(),
          session, session->file_label_, remote_id)
          ? Json{{"ok", true}}.dump() : failure("file_unreadable");
    }
    if (op == "copy") {
      if (!transfers_.BrowserSupported(remote_id)) return failure("browser_unsupported");
      if (!text("destination") || command["destination"].get_ref<const std::string&>().empty() ||
          !command.contains("paths") || !command["paths"].is_array() ||
          command["paths"].empty() || command["paths"].size() > 256 ||
          !command.contains("download") || !command["download"].is_boolean())
        return failure("invalid_request");
      std::vector<std::string> paths;
      paths.reserve(command["paths"].size());
      for (const auto& path : command["paths"]) {
        if (!path.is_string()) return failure("invalid_request");
        const auto& value = path.get_ref<const std::string&>();
        if (value.empty() || value.size() > 4096 || value.find('\0') != std::string::npos)
          return failure("invalid_request");
        paths.push_back(value);
      }
      transfers_.browser().Copy(remote_id, paths,
          command["destination"].get<std::string>(), command["download"].get<bool>());
      return Json{{"ok", true}}.dump();
    }
    return failure("unsupported");
  }

  void SendMouse(const std::string& remote_id, int action_flag,
                 float norm_x, float norm_y, float dx, float dy,
                 float wheel_y) {
    controlled_remote_id_ = remote_id;
    RemoteAction action{};
    action.type = ControlType::mouse;
    action.m.flag = static_cast<MouseFlag>(action_flag);
    action.m.x = norm_x;
    action.m.y = norm_y;
    action.m.s = static_cast<int>(wheel_y);
    if (action.m.flag == MouseFlag::move_relative) {
      action.m.x = dx;
      action.m.y = dy;
    }
    SendRemoteInput(action, wheel_y);
  }

  void SendKey(const std::string& remote_id, int key_code, bool is_down) {
    controlled_remote_id_ = remote_id;
    keyboard_.SendKeyCommand(key_code, is_down);
  }

  void OpenPermissionSettings(int kind) {
#ifdef __APPLE__
    if (kind == 0) {
      OpenScreenRecordingPreferences();
    } else if (kind == 1) {
      OpenAccessibilityPreferences();
    }
#else
    (void)kind;
#endif
  }

  // Called synchronously from the desktop UI, just like Tick/UpdateSettingsJson.
  // Never switch an existing upstream: callback-visible account/host credentials
  // are not all endpoint-scoped. LAN transport and existing settings stay intact.
  bool CanBindFreshSignalingProfile() {
    if (!started_ || stopping_ || !account_session_store_ ||
        !config_center_->GetDefaultServerHost().empty() ||
        !config_center_->GetSignalServerCaCertPath().empty() ||
        signal_connected_ || signal_rebuild_pending_ || connection_peer_cleanup_.valid() ||
        !pending_reconnects_.empty() || !cloud_watch_requests_.empty() ||
        !session_cleanup_tasks_.empty() || !controller_cleanup_tasks_.empty() ||
        !thumbnail_ || reload_recent_connections_ || !recent_connection_ids_.empty() ||
        client_id_[0] || connection_login_identity_[0] || settings_.HasSignalingCredentials() ||
        HasActiveSession() || IsAccountBusy()) return false;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      if (!remote_sessions_.empty() || !lan_controllers_.empty()) return false;
    }
    {
      std::lock_guard lock(controller_trust_mutex_);
      if (!controller_trust_.empty()) return false;
    }
    {
      std::lock_guard lock(pending_presence_probe_mutex_);
      if (pending_presence_probe_ || pending_presence_result_ready_) return false;
    }
    {
      std::lock_guard lock(password_change_mutex_);
      if (password_change_pending_ || password_change_result_ready_ || password_change_recovery_ ||
          credential_recovery_in_progress_ || credential_recovery_attempt_pending_ ||
          credential_recovery_action_ != CredentialRecoveryAction::Idle) return false;
    }
    {
      std::lock_guard lock(account_state_mutex_);
      if (account_session_ || account_totp_required_ || !pending_account_events_.empty()) return false;
    }
    // Even an unreadable/older session file must not be silently carried across.
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(account_session_store_->Path(), ec);
    return status.type() == std::filesystem::file_type::not_found &&
           (!ec || ec == std::errc::no_such_file_or_directory);
  }

  int BindSignalingServer(const nlohmann::json& binding) {
    if (!binding.is_object() || binding.size() != 2 ||
        !binding.contains("host") || !binding["host"].is_string() ||
        !binding.contains("port") || !binding["port"].is_number_unsigned()) return -2;
    const auto value = binding["port"].get<uint64_t>();
    if (value < 1 || value > 65535) return -2;
    const int port = static_cast<int>(value);
    const auto& host = binding["host"].get_ref<const std::string&>();
    if (!signaling_binding::ValidEndpoint(host, port)) return -2;
    const auto decision = signaling_binding::Classify(config_center_->GetSignalServerHost(),
        config_center_->GetSignalServerPort(), config_center_->IsSelfHosted(), host, port);
    if (decision == signaling_binding::Decision::AlreadyBound) return 0; // Don't reconnect.
    if (decision != signaling_binding::Decision::FirstUse || !CanBindFreshSignalingProfile())
      return -3;
    if (config_center_->BindInitialServerEndpoint(host, port) != 0) return -1;
    enable_self_hosted_ = true;
    CloseConnectionPeer();  // The factory-default peer has no upstream.
    signal_rebuild_pending_ = true;
    BumpVersion();
    return 0;
  }

  int UpdateSettingsJson(const std::string& patch_str) {
    if (!config_center_) return -1;
    auto j = nlohmann::json::parse(patch_str, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return -2;

    if (const auto field = j.find("bind_signaling_server"); field != j.end())
      return j.size() == 1 ? BindSignalingServer(*field) : -2;

    if (const auto field = j.find("headless_virtual_display"); field != j.end()) {
      if (j.size() != 1 || !field->is_boolean()) return -2;
#ifdef __APPLE__
      const auto& policy = MacHeadlessDisplayOptions::Process();
      const bool enable = field->get<bool>();
      if (policy.forced.has_value() || (enable && (!policy.valid_mode || !MacVirtualDisplay::IsRuntimeSupported())) ||
          config_center_->SetHeadlessVirtualDisplay(enable) != 0) return -1;
      BumpVersion();
      return 0;
#else
      return -1;
#endif
    }

    if (const auto field = j.find("share_lan_wake_mac"); field != j.end()) {
      if (j.size() != 1 || !field->is_boolean()) return -2;
      if (!CanSetLanWakeMacSharing() ||
          config_center_->SetShareLanWakeMac(field->get<bool>()) != 0) return -1;
      BumpVersion();
      return 0;
    }

    if (const auto field = j.find("allow_remote_assist"); field != j.end()) {
      if (!field->is_boolean()) return -2;
      const bool allowed = field->get<bool>();
      if (config_center_->SetFlutterRemoteAssistAllowed(allowed) != 0) return -1;
      incoming_assistance_allowed_.store(allowed);
      if (lan_) lan_->SetIncomingEnabled(allowed);
      if (!allowed) TickControllerTrust();
    }

    if (const auto it = j.find("self_hosted"); it != j.end()) {
      if (!it->is_boolean()) return -2;
      const bool enabled = it->get<bool>();
      if (enabled) {
        const auto host = j.find("server_host");
        const auto port = j.find("server_port");
        if (host == j.end() || !host->is_string() || port == j.end() || !port->is_number_integer()) return -2;
        if (config_center_->SetServerEndpoint(host->get<std::string>(), port->get<int>()) != 0) return -1;
      }
      if (config_center_->SetSelfHosted(enabled) != 0) return -1;
      enable_self_hosted_ = enabled;
      CloseConnectionPeer();
      signal_rebuild_pending_ = true;
    }
    if (j.contains("save_remote_previews") &&
        j["save_remote_previews"].is_boolean()) {
      const bool v = j["save_remote_previews"].get<bool>();
      if (config_center_->SetSaveRemotePreviews(v) != 0) return -1;
      if (thumbnail_) thumbnail_->SetSavePreviews(v);
    }
    if (j.contains("privacy_on_connect") &&
        j["privacy_on_connect"].is_boolean()) {
      if (config_center_->SetPrivacyScreen(j["privacy_on_connect"].get<bool>()) != 0) return -1;
      SyncPrivacyScreenSettings();
    }
    if (j.contains("trusted_devices_only") &&
        j["trusted_devices_only"].is_boolean()) {
      if (config_center_->SetTrustedDevicesOnly(j["trusted_devices_only"].get<bool>()) != 0) return -1;
    }
    if (const auto path = j.find("file_transfer_save_path"); path != j.end()) {
      if (!path->is_string()) return -2;
      const auto& value = path->get_ref<const std::string&>();
      std::error_code ec;
      if (!value.empty() && !std::filesystem::is_directory(PathFromUtf8(value), ec))
        return -2;
      if (config_center_->SetFileTransferSavePath(value) != 0) return -1;
    }
    BumpVersion();
    return 0;
  }

  std::string BuildSnapshotJson() {
    nlohmann::json root;
    root["abi_version"] = FARLINK_CORE_ABI_VERSION;
    root["can_bind_signaling_server"] = true;
    root["state_version"] = StateVersion();

    // Local device info
    std::string active_id = client_id_;
    std::string active_pw;
    const std::string id_with_pw = settings_.ActiveIdentity();
    if (const auto at = id_with_pw.find('@'); at != std::string::npos) {
      if (active_id.empty()) active_id = id_with_pw.substr(0, at);
      active_pw = id_with_pw.substr(at + 1);
    }

    nlohmann::json local;
    local["device_id"] = active_id;
    local["password"] = active_pw;
    local["platform"] = LocalPlatformLabel();
    local["version"] = app_version_;
    local["allow_remote_assist"] = incoming_assistance_allowed_.load();
    local["signal_connected"] = signal_connected_.load(std::memory_order_relaxed);
    local["signal_status"] = SignalStatusName(signal_status_);
    local["signal_status_text"] = signal_status_str_;
    local["self_hosted"] = enable_self_hosted_;
    local["server_host"] =
        config_center_ ? config_center_->GetSignalServerHost() : "";
    local["server_port"] =
        config_center_ ? config_center_->GetSignalServerPort() : 0;
    local["trusted_devices_only"] =
        config_center_ ? config_center_->IsTrustedDevicesOnly() : false;
    local["save_remote_previews"] = config_center_ && config_center_->IsSaveRemotePreviews();
#ifdef __APPLE__
    {
      static const bool supported = MacVirtualDisplay::IsRuntimeSupported();
      const auto& policy = MacHeadlessDisplayOptions::Process();
      const bool saved = config_center_ && config_center_->HeadlessVirtualDisplay();
      local["headless_virtual_display"] = {
          {"saved", saved}, {"effective", supported && policy.Enabled(saved)},
          {"supported", supported}, {"environment_override", policy.forced.has_value()},
          {"valid_mode", policy.valid_mode}, {"teardown_reliable", MacVirtualDisplay::TeardownReliable()}};
    }
#endif
    local["privacy_on_connect"] = config_center_ && config_center_->IsEnablePrivacyScreen();
    local["file_transfer_save_path"] = config_center_ ? config_center_->GetFileTransferSavePath() : "";
    if (CanSetLanWakeMacSharing()) {
      local["share_lan_wake_mac"] = config_center_->ShareLanWakeMac();
    }
    local["lan_available"] = LanAvailable();
    local["lan_listening"] = LanAvailable() ? lan_->listening() : false;
    local["lan_address"] =
        LanAvailable() ? lan_->identity().settings().value("address", "") : "";
    local["lan_port"] =
        LanAvailable() ? lan_->identity().settings().value("port", 52888) : 52888;
    local["lan_password"] = LanAvailable() ? lan_->access_password() : "";
    if (started_ && !managed_host_frontend_ && !unattended_host_) {
      local["capture_sleep_protection"] =
          CaptureSleepProtectionCode(devices_.SystemSleepProtection());
    }
    local["fingerprint"] = trusted_devices_ ? trusted_devices_->Fingerprint() : "";
    root["local"] = std::move(local);

    // Permissions
    nlohmann::json perms;
    perms["platform"] = LocalPlatformLabel();
#ifdef __APPLE__
    perms["screen_recording"] = mac_screen_recording_permission_granted_;
    perms["accessibility"] = mac_accessibility_permission_granted_;
    perms["requires_permission_guide"] =
        !mac_screen_recording_permission_granted_ ||
        !mac_accessibility_permission_granted_;
#else
    perms["screen_recording"] = true;
    perms["accessibility"] = true;
    perms["requires_permission_guide"] = false;
#endif
    root["permissions"] = std::move(perms);

    // Account state
    nlohmann::json acct;
    acct["signed_in"] = IsAccountSignedIn();
    acct["busy"] = IsAccountBusy();
    acct["username"] = AccountUsername();
    acct["error"] = AccountError();
    acct["totp_required"] = AccountTotpRequired();
    nlohmann::json acct_devices = nlohmann::json::array();
    for (const auto& d : AccountSyncedDevices()) {
      acct_devices.push_back({
          {"device_id", d.device_id},
          {"name", d.DisplayName()},
          {"platform", d.platform},
          {"public_key", d.public_key},
          {"online", d.online},
          {"last_seen", d.last_seen},
      });
    }
    acct["devices"] = std::move(acct_devices);
    nlohmann::json acct_groups = nlohmann::json::array();
    for (const auto& g : AccountSyncedGroups()) {
      acct_groups.push_back({{"id", g.id}, {"name", g.name}});
    }
    acct["groups"] = std::move(acct_groups);
    root["account"] = std::move(acct);

    // Trusted devices
    nlohmann::json trusted_arr = nlohmann::json::array();
    if (trusted_devices_) {
      for (const auto& td : trusted_devices_->List()) {
        trusted_arr.push_back({
            {"public_key", td.public_key},
            {"fingerprint", TrustedDevices::Fingerprint(td.public_key)},
            {"name", td.name},
            {"device_id", td.device_id},
            {"source",
             td.source == TrustedDevices::Source::Account ? "account"
                                                          : "manual"},
        });
      }
    }
    root["trusted_devices"] = std::move(trusted_arr);

    // Unified device list from recent connections + online presence
    nlohmann::json devices_arr = nlohmann::json::array();
    for (const auto& [key, rec] : recent_connections_) {
      const std::string display_name =
          settings_.RecentConnectionDisplayName(rec);
      const bool is_lan = !rec.lan.address.empty();
      bool connected = false;
      {
        std::shared_lock lock(remote_sessions_mutex_);
        auto it = remote_sessions_.find(rec.remote_id);
        if (it != remote_sessions_.end() && it->second) {
          connected =
              it->second->connection_status_.load() ==
              MiniRtcConnectionStatus::MiniRtcConnectionConnected;
        }
      }
      const auto presence = device_presence_cache_.GetOnline(rec.remote_id);
      devices_arr.push_back({
          {"id", rec.remote_id},
          {"display_name", display_name},
          {"host_name", rec.remote_host_name},
          {"lan", is_lan},
          {"endpoint",
           is_lan ? (rec.lan.address + ":" + std::to_string(rec.lan.port)) : ""},
          {"lan_address", rec.lan.address},
          {"lan_port", rec.lan.port},
          {"lan_device_id", rec.lan.device_id},
          {"online", presence.has_value() ? *presence : false},
          {"presence_known", presence.has_value()},
          {"connected", connected},
          {"platform", PlatformName(rec.platform)},
          {"wake_mac", rec.wake_mac_address},
          {"has_saved_password", rec.remember_password && !rec.password.empty()},
          {"auto_paired", rec.auto_paired},
          {"thumbnail_path", rec.image_path.string()},
      });
    }
    root["devices"] = std::move(devices_arr);

    // Active / connecting / failed sessions
    nlohmann::json sessions_arr = nlohmann::json::array();
    {
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [id, s] : remote_sessions_) {
        if (!s || dismissed_sessions_.contains(id) || (s->closing_ && cloud_watch_requests_.contains(id))) continue;
        nlohmann::json sj;
        sj["remote_id"] = id;
        AppendSessionDisplays(sj, *s);
        if (s->lan_session_) {
          sj["lan_address"] = s->lan_endpoint_address_;
          sj["lan_port"] = s->lan_endpoint_port_;
          sj["lan_device_id"] = s->lan_device_id_;
          sj["lan_error"] = s->lan_session_->error;
        }
        sj["traversal"] = TraversalModeName(s->traversal_mode_.load());
        if (s->net_traffic_stats_.HasRecentReport()) {
          const auto stats = s->net_traffic_stats_.Load();
          sj["rtt_ms"] = stats.rtt_ms;
          sj["video_bitrate_bps"] = stats.video_inbound_stats.bitrate;
          sj["video_loss"] = stats.video_inbound_stats.loss_rate;
          sj["encrypted"] = stats.srtp_active;
        }
        sj["watch_only"] = s->watch_only_.load();
        sj["view_only_locked"] = s->view_only_locked_.load();
        sj["mouse_control"] = s->enable_mouse_control_;
        sj["game_mouse_available"] = s->supports_relative_mouse_.load();
        sj["game_mouse_active"] = game_mode_active_ && game_mode_target_ == id;
        sj["audio_muted"] = !s->audio_capture_button_pressed_;
        sj["volume_percent"] = s->device_preference_key_.empty() ? 100 :
            config_center_->GetAudioVolumePercent(s->device_preference_key_);
        sj["host_mute"] = s->host_mute_requested_.load();
        sj["host_mute_supported"] = s->host_mute_supported_.load();
        sj["true_color"] = s->true_color_444_;
        sj["quality_preset"] = s->video_quality_preset_.load();
        sj["bitrate_cap_bps"] = s->video_bitrate_cap_bps_.load();
        sj["custom_bitrate_enabled"] = s->custom_bitrate_enabled_.load();
        sj["custom_bitrate_mbps"] = s->custom_bitrate_mbps_.load();
        sj["selected_display"] = s->selected_display_;
        {
          std::lock_guard vlock(s->video_settings_mutex_);
          sj["target_fps"] = s->requested_video_frame_rate_;
        }
        MiniRtcConnectionStatus connection_status;
        core_snapshot::PrivacyReportSnapshot privacy_report;
        {
          std::lock_guard plock(s->privacy_status_mutex_);
          connection_status = s->connection_status_.load();
          if (connection_status == MiniRtcConnectionConnected &&
              !s->closing_.load() && s->privacy_status_received_) {
            privacy_report = core_snapshot::ProjectPrivacyReport(
                true, s->privacy_status_.state, s->privacy_status_tick_,
                SDL_GetTicks());
          }
          sj["privacy_active"] =
              s->privacy_status_.state == PrivacyState::on ||
              s->privacy_status_.overlay_active;
          sj["privacy_available"] =
              s->privacy_desktop_available_ && s->privacy_status_.supported;
        }
        sj["status"] = ConnectionStatusName(connection_status);
        core_snapshot::AppendPrivacyReport(sj, privacy_report);
        sj["credential_rejected"] = s->credential_rejected_.load() ||
            s->password_prompt_reset_pending_.load();
        sj["platform"] = PlatformName(s->remote_platform_atomic_.load());
        sessions_arr.push_back(std::move(sj));
      }
    }
    root["sessions"] = std::move(sessions_arr);
    root["lan_error"] = lan_error_;

    return root.dump();
  }

 private:
  void AppendSessionDisplays(nlohmann::json& out, RemoteSession& s) {
    std::scoped_lock lock(s.remote_version_mutex_, s.display_resolution_mutex_);
    const auto decoded = s.received_video_stats_.Get();
    out["display_name"] = s.remote_host_name_.empty() ? s.remote_id_ : s.remote_host_name_;
    out["display_count"] = std::max<size_t>(1, s.display_info_list_.size());
    out["width"] = decoded.width;
    out["height"] = decoded.height;
    out["fps"] = decoded.fps.value_or(0);
    core_snapshot::AppendDisplaySources(out, s.remote_host_info_received_ && !s.closing_ &&
        s.connection_status_ == MiniRtcConnectionConnected, s.display_info_list_, s.display_resolution_, decoded);
  }

  void ConfirmDisplaySources() {
    std::erase_if(confirming_display_sources_, [&](const std::string& id) {
      const auto s = FindRemoteSession(id);
      if (!s) return true;
      std::optional<int> confirmed;
      {
        std::lock_guard lock(s->display_resolution_mutex_);
        auto& state = s->display_resolution_;
        if (!state.selecting) return true;
        if (s->closing_ || s->connection_status_ != MiniRtcConnectionConnected) {
          state.selecting.reset();
          return true;
        }
        const auto decoded = s->received_video_stats_.Get();
        confirmed = state.ObserveSource(decoded.display_index, decoded.decoded_at,
                                        DisplayResolutionState::Clock::now());
        if (state.selecting) return false;
      }
      if (confirmed) RememberSelectedDisplay(*s, *confirmed);
      else BumpVersion();
      return true;
    });
  }

  bool CanSetLanWakeMacSharing() const {
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
    return started_ && config_center_;
#else
    return false;
#endif
  }

  bool InteractiveSessionReady(const std::shared_ptr<RemoteSession>& session) {
    if (!started_ || unattended_host_ || !session) return false;
    std::shared_lock lock(remote_sessions_mutex_);
    return !session->closing_ && session->connection_established_ &&
        session->connection_status_ == MiniRtcConnectionConnected &&
        !session->watch_only_ && !session->view_only_locked_ &&
        session->peer_ && session->peer_events_ && session->peer_events_->IsActive() &&
        session->peer_events_->DataAllowed();
  }

  bool FileTransferGranted(const std::string& remote_id,
                           const std::shared_ptr<RemoteSession>& session) {
    if (!InteractiveSessionReady(session)) return false;
    const auto grant = file_transfer_grants_.find(remote_id);
    if (grant == file_transfer_grants_.end() || grant->second.session.lock() != session ||
        grant->second.generation != transfers_.browser().Generation(remote_id)) return false;
    std::shared_lock lock(remote_sessions_mutex_);
    return grant->second.peer.lock() == session->peer_events_;
  }

  void BumpVersion() {
    state_version_.fetch_add(1, std::memory_order_release);
  }

  void AttachVideoBridge(RemoteSession& session) {
    if (!session.GetVideoRenderer()) {
      auto bridge = std::make_shared<core_detail::CoreVideoBridge>(
          session.remote_id_, video_cb_mutex_, video_cb_fn_,
          video_cb_user_data_);
      session.SetVideoRenderer(std::move(bridge));
    }
  }

  static void ApplyWatchRequest(RemoteSession& session, bool watch_only) {
    if (!watch_only) return;
    session.watch_only_.store(true);
    session.view_only_locked_.store(true);
    session.control_mouse_ = false;
    session.enable_mouse_control_ = false;
  }

  int SendSessionAction(const RemoteSession& session, const RemoteAction& action) {
    const auto message = action.to_json();
    std::shared_lock lock(remote_sessions_mutex_);
    if (!session.peer_ || session.closing_) return -1;
    return MiniRtcSendReliableDataFrame(session.peer_, message.data(), message.size(),
                                        session.control_data_label_.c_str());
  }

  void SyncVideoSubscriptions() {
    const auto now = std::chrono::steady_clock::now();
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, s] : remote_sessions_) {
      if (!s->peer_ || s->closing_ || !s->preview_subscription_supported_ ||
          s->connection_status_ != MiniRtcConnectionConnected) continue;
      const bool dirty = s->preview_needs_sync_.exchange(false);
      const bool acknowledged = s->preview_ack_.load() == s->preview_request_ && s->preview_accepted_;
      if (!dirty && (acknowledged || now - s->preview_request_at_ < std::chrono::seconds(5))) continue;
      const auto preset = ClampVideoQualityPreset(s->video_quality_preset_.load());
      const bool adaptive = s->adaptive_resolution_.load();
      int fps;
      {
        std::lock_guard settings_lock(s->video_settings_mutex_);
        fps = NegotiatedVideoFrameRate(s->requested_video_frame_rate_, s->high_fps_supported_);
      }
      auto demand = PreviewSubscription::Interactive(VideoQualityPresetWireQuality(preset), fps,
          EffectiveDegradationPreference(fps, std::optional<bool>(adaptive)),
          s->audio_capture_button_pressed_);
      demand.adaptive_resolution = adaptive;
      if (s->preview_bandwidth_supported_)
        demand.max_bitrate_bps = BitrateCapPreset::WireCapBpsForPeer(s->video_bitrate_cap_bps_.load(), s->high_bitrate_supported_);
      if (s->preview_resolution_supported_) {
        int width = 0, height = 0;
        {
          std::lock_guard version_lock(s->remote_version_mutex_);
          const auto index = s->selected_display_;
          if (index >= 0 && index < static_cast<int>(s->display_info_list_.size())) {
            width = s->display_info_list_[index].width;
            height = s->display_info_list_[index].height;
          }
        }
        demand.version = 2;
        const auto [w, h] = VideoQualityPresetBound(preset, width, height);
        demand.width = w;
        demand.height = h;
      }
      demand.request_id = ++s->preview_request_;
      if (!demand.request_id) demand.request_id = ++s->preview_request_;
      const auto message = demand.ToJson().dump();
      s->preview_request_at_ = now;
      if (MiniRtcSendReliableDataFrame(s->peer_, message.data(), message.size(),
                                     s->control_data_label_.c_str()) == 0)
        s->preview_requested_ = std::move(demand);
    }
  }

  void AttachVideoBridgesToSessions() {
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [id, session] : remote_sessions_) {
      if (session) AttachVideoBridge(*session);
      if (session && !session->closing_) {
        if (const auto requested = cloud_watch_requests_.find(id); requested != cloud_watch_requests_.end()) {
          ApplyWatchRequest(*session, requested->second);
          cloud_watch_requests_.erase(requested);
        }
      }
    }
  }

  std::string app_version_;
  bool started_ = false;
  bool sdl_inited_ = false;
  bool signal_rebuild_pending_ = false;
  std::unordered_map<std::string, bool> cloud_watch_requests_;
  std::set<std::string> dismissed_sessions_;
  std::set<std::string> confirming_display_sources_;
  struct FileTransferGrant {
    std::weak_ptr<RemoteSession> session;
    std::weak_ptr<PeerEventHandler> peer;
    uint64_t generation;
  };
  std::unordered_map<std::string, FileTransferGrant> file_transfer_grants_;
  std::atomic<uint64_t> state_version_{1};
  std::chrono::steady_clock::time_point last_bump_{};

  std::shared_ptr<std::mutex> video_cb_mutex_ = std::make_shared<std::mutex>();
  std::shared_ptr<FarlinkVideoFrameCallback> video_cb_fn_ =
      std::make_shared<FarlinkVideoFrameCallback>(nullptr);
  std::shared_ptr<void*> video_cb_user_data_ = std::make_shared<void*>(nullptr);
};

}  // namespace crossdesk

struct FarlinkCore {
  std::unique_ptr<crossdesk::FarlinkCoreEngine> engine;
};

extern "C" {

uint32_t farlink_core_abi_version(void) { return FARLINK_CORE_ABI_VERSION; }

FarlinkCore* farlink_core_create(const char* app_version) {
  auto* handle = new FarlinkCore();
  handle->engine = std::make_unique<crossdesk::FarlinkCoreEngine>(
      app_version && app_version[0] ? app_version : "1.8.0-beta.8");
  return handle;
}

int32_t farlink_core_start(FarlinkCore* core) {
  return (core && core->engine) ? core->engine->Start() : -1;
}

void farlink_core_tick(FarlinkCore* core, int32_t lan_visible) {
  if (core && core->engine) core->engine->Tick(lan_visible != 0);
}

void farlink_core_destroy(FarlinkCore* core) {
  delete core;
}

uint64_t farlink_core_state_version(FarlinkCore* core) {
  return (core && core->engine) ? core->engine->StateVersion() : 0;
}

char* farlink_core_snapshot_json(FarlinkCore* core) {
  if (!core || !core->engine) return nullptr;
  return crossdesk::DuplicateString(core->engine->BuildSnapshotJson());
}

void farlink_core_free_string(char* str) {
  std::free(str);
}

int32_t farlink_core_connect(FarlinkCore* core, const char* remote_id,
                             const char* password, int32_t remember_password,
                             int32_t view_only) {
  if (!core || !core->engine || !remote_id) return -1;
  return core->engine->ConnectDevice(remote_id, password ? password : "",
                                     remember_password != 0, view_only != 0);
}

char* farlink_core_connect_lan(FarlinkCore* core, const char* address,
                                uint32_t port, const char* password,
                                int32_t remember_password,
                                const char* saved_device_id,
                                int32_t view_only) {
  if (!core || !core->engine || !address) return nullptr;
  const auto id = core->engine->ConnectLanEndpoint(
      address, port, password ? password : "", remember_password != 0,
      saved_device_id ? saved_device_id : "", view_only != 0);
  return id.empty() ? nullptr : crossdesk::DuplicateString(id);
}

void farlink_core_disconnect(FarlinkCore* core, const char* remote_id) {
  if (core && core->engine && remote_id) {
    core->engine->DisconnectDevice(remote_id);
  }
}

void farlink_core_cancel_connect(FarlinkCore* core, const char* remote_id) {
  // The attempt may have acquired a peer before the cancellation arrived.
  farlink_core_disconnect(core, remote_id);
}

int32_t farlink_core_reconnect_signal(FarlinkCore* core) {
  return (core && core->engine) ? core->engine->ReconnectSignal() : -1;
}

int32_t farlink_core_rename_device(FarlinkCore* core, const char* remote_id,
                                   const char* alias) {
  if (!core || !core->engine || !remote_id) return -1;
  return core->engine->RenameDevice(remote_id, alias ? alias : "");
}

int32_t farlink_core_delete_device(FarlinkCore* core, const char* remote_id) {
  if (!core || !core->engine || !remote_id) return -1;
  return core->engine->DeleteDevice(remote_id);
}

int32_t farlink_core_wake_device(FarlinkCore* core, const char* wake_mac) {
  if (!core || !core->engine || !wake_mac) return -1;
  return core->engine->WakeDevice(wake_mac);
}

void farlink_core_account_login(FarlinkCore* core, const char* username,
                                const char* password, const char* totp_code) {
  if (core && core->engine) {
    core->engine->AccountLogin(username ? username : "",
                               password ? password : "",
                               totp_code ? totp_code : "");
  }
}

void farlink_core_account_register(FarlinkCore* core, const char* invite_code,
                                   const char* username, const char* password) {
  if (core && core->engine) {
    core->engine->AccountRegister(invite_code ? invite_code : "",
                                  username ? username : "",
                                  password ? password : "");
  }
}

void farlink_core_account_sync(FarlinkCore* core) {
  if (core && core->engine) core->engine->AccountSync();
}

void farlink_core_account_logout(FarlinkCore* core) {
  if (core && core->engine) core->engine->AccountLogout();
}

void farlink_core_account_revoke_device(FarlinkCore* core,
                                        const char* device_id) {
  if (core && core->engine && device_id) {
    core->engine->AccountRevokeDevice(device_id);
  }
}

int32_t farlink_core_remove_trusted_device(FarlinkCore* core,
                                           const char* public_key) {
  if (!core || !core->engine || !public_key) return -1;
  return core->engine->RemoveTrusted(public_key);
}

int32_t farlink_core_set_trusted_only(FarlinkCore* core, int32_t enabled) {
  if (!core || !core->engine) return -1;
  return core->engine->SetTrustedOnly(enabled != 0);
}

int32_t farlink_core_session_set_quality(FarlinkCore* core,
                                         const char* remote_id,
                                         int32_t quality_preset,
                                         int32_t target_fps,
                                         int32_t bitrate_cap_bps,
                                         int32_t true_color) {
  if (!core || !core->engine || !remote_id) return -1;
  return core->engine->SessionSetQuality(remote_id, quality_preset, target_fps,
                                         bitrate_cap_bps, true_color);
}

int32_t farlink_core_session_select_display(FarlinkCore* core,
                                            const char* remote_id,
                                            int32_t display_index) {
  if (!core || !core->engine || !remote_id) return -1;
  return core->engine->SessionSelectDisplay(remote_id, display_index);
}

int32_t farlink_core_session_set_watch_only(FarlinkCore* core,
                                            const char* remote_id,
                                            int32_t watch_only) {
  if (!core || !core->engine || !remote_id) return -1;
  return core->engine->SessionSetWatchOnly(remote_id, watch_only != 0);
}

int32_t farlink_core_session_set_cursor_mode(FarlinkCore* core,
                                             const char* remote_id,
                                             int32_t cursor_mode) {
  if (!core || !core->engine || !remote_id) return -1;
  return core->engine->SessionSetCursorMode(remote_id, cursor_mode);
}

int32_t farlink_core_session_set_game_mouse(FarlinkCore* core,
                                            const char* remote_id,
                                            int32_t enabled) {
  if (!core || !core->engine || !remote_id) return -1;
  return core->engine->SessionSetGameMouse(remote_id, enabled != 0);
}

int32_t farlink_core_session_set_audio_muted(FarlinkCore* core,
                                             const char* remote_id,
                                             int32_t muted) {
  if (!core || !core->engine || !remote_id) return -1;
  return core->engine->SessionSetAudioMuted(remote_id, muted != 0);
}

int32_t farlink_core_session_set_volume(FarlinkCore* core, const char* remote_id,
                                        int32_t percent) {
  if (!core || !core->engine || !remote_id) return -1;
  return core->engine->SessionSetVolume(remote_id, percent);
}

int32_t farlink_core_session_set_host_mute(FarlinkCore* core,
                                           const char* remote_id,
                                           int32_t muted) {
  if (!core || !core->engine || !remote_id) return -1;
  return core->engine->SessionSetHostMute(remote_id, muted != 0);
}

int32_t farlink_core_session_set_privacy(FarlinkCore* core,
                                         const char* remote_id,
                                         int32_t enabled) {
  if (!core || !core->engine || !remote_id) return -1;
  return core->engine->SessionSetPrivacy(remote_id, enabled != 0);
}

char* farlink_core_files_command_json(FarlinkCore* core, const char* remote_id,
                                      const char* command_json) {
  if (!core || !core->engine || !remote_id || !command_json) return nullptr;
  return crossdesk::DuplicateString(core->engine->FileTransferCommand(remote_id, command_json));
}

char* farlink_core_session_tool_json(FarlinkCore* core, const char* remote_id,
                                    const char* command_json) {
  if (!core || !core->engine || !remote_id || !command_json) return nullptr;
  return crossdesk::DuplicateString(core->engine->SessionTool(remote_id, command_json));
}

void farlink_core_set_video_callback(FarlinkCore* core,
                                     FarlinkVideoFrameCallback cb,
                                     void* user_data) {
  if (core && core->engine) core->engine->SetVideoCallback(cb, user_data);
}

void farlink_core_send_mouse(FarlinkCore* core, const char* remote_id,
                             int32_t action_flag, float norm_x, float norm_y,
                             float dx, float dy, float wheel_y) {
  if (core && core->engine && remote_id) {
    core->engine->SendMouse(remote_id, action_flag, norm_x, norm_y, dx, dy,
                            wheel_y);
  }
}

void farlink_core_send_key(FarlinkCore* core, const char* remote_id,
                           int32_t key_code, int32_t is_down) {
  if (core && core->engine && remote_id) {
    core->engine->SendKey(remote_id, key_code, is_down != 0);
  }
}

void farlink_core_open_permission_settings(FarlinkCore* core, int32_t kind) {
  if (core && core->engine) core->engine->OpenPermissionSettings(kind);
}

int32_t farlink_core_update_settings_json(FarlinkCore* core,
                                          const char* patch_json) {
  if (!core || !core->engine || !patch_json) return -1;
  return core->engine->UpdateSettingsJson(patch_json);
}

}  // extern "C"

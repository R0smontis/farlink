#include "signaling_binding.h"  // Winsock must precede Windows headers.
#include "farlink_core.h"

#include <SDL3/SDL.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <set>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <vector>
#include <thread>
#include <unordered_map>

#include <nlohmann/json.hpp>
#include <trackpad_contacts.h>

#include "app_access_lock.h"
#include "common/access_password.h"
#include "common/filesystem_utf8.h"
#include "config_center.h"
#include "core_video_bridge.h"
#include "update_session_recovery.h"
#include "features/input/keyboard_platform_support.h"
#include "features/input/gamepad_sender.h"
#include "display_sources_snapshot.h"
#include "features/file_transfer/shell_drag_controller.h"
#include "features/settings/bitrate_cap_preset.h"
#include "features/settings/video_quality_preset.h"
#include "network/lan/wake_on_lan.h"
#include "path_manager.h"
#include "platform.h"
#include "platform/machine_identity.h"
#include "platform/video_renderer.h"
#ifdef _WIN32
#include "platform/windows/service/input_service_security.h"
#include "platform/windows/service/interactive_desktop.h"
#include "platform/windows/service/service_host.h"
#include "platform/windows/service/shared_identity.h"
#include "platform/windows/service/unattended_config.h"
#include <psapi.h>
#ifdef _MSC_VER
#pragma comment(lib, "psapi.lib")
#endif
#endif
#include "privacy_report_snapshot.h"
#ifdef __APPLE__
#include "platform/macos/virtual_display/mac_headless_display_options.h"
#endif
#if defined(__APPLE__) || defined(_WIN32)
#include "display_invite.h"
#endif
#include "rd_log.h"
#include "local_preferences_patch.h"
#include "host_file_drop.h"
#include "runtime/account_runtime.h"
#include "runtime/cursor_state_provider.h"
#include "runtime/cursor_motion.h"
#include "runtime/gui_runtime.h"
#include "runtime/relay_quality.h"

namespace crossdesk {
namespace {

char* DuplicateString(const std::string& s) {
  auto* out = static_cast<char*>(std::malloc(s.size() + 1));
  if (!out) return nullptr;
  std::memcpy(out, s.data(), s.size());
  out[s.size()] = '\0';
  return out;
}

bool ContainsCodecName(std::string_view name, std::string_view token) {
  const auto lower = [](unsigned char c) {
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
  };
  return std::search(name.begin(), name.end(), token.begin(), token.end(),
      [&](unsigned char a, unsigned char b) { return lower(a) == lower(b); }) != name.end();
}

const char* CodecLabel(std::string_view name) {
  if (ContainsCodecName(name, "H.265") || ContainsCodecName(name, "H265") ||
      ContainsCodecName(name, "HEVC")) return "H.265";
  if (ContainsCodecName(name, "H.264") || ContainsCodecName(name, "H264") ||
      ContainsCodecName(name, "AVC")) return "H.264";
  if (ContainsCodecName(name, "AV1")) return "AV1";
  if (ContainsCodecName(name, "VP9")) return "VP9";
  if (ContainsCodecName(name, "VP8")) return "VP8";
  return "";
}

bool HardwareCodec(std::string_view name) {
  for (const auto token : {"software", ", SW", "x265", "x264", "FFmpeg (", "OpenH264", "libvpx"})
    if (ContainsCodecName(name, token)) return false;
  for (const auto token : {"FFmpeg hardware", "VideoToolbox", "NVENC", "NVDEC", "MediaCodec",
                           "D3D11VA", "DXVA2", "CUDA", "VAAPI", "VA-API", "QSV", "AMF", "OHCodec"})
    if (ContainsCodecName(name, token)) return true;
  return ContainsCodecName(name, "Media Foundation") && ContainsCodecName(name, ", HW");
}

std::string_view EndpointIp(std::string_view endpoint) {
  if (!endpoint.empty() && endpoint.front() == '[') {
    const auto end = endpoint.find(']');
    if (end != std::string_view::npos) return endpoint.substr(1, end - 1);
  }
  const auto colon = endpoint.find(':');
  if (colon != std::string_view::npos && endpoint.find(':', colon + 1) == std::string_view::npos &&
      endpoint.substr(0, colon).find('.') != std::string_view::npos)
    return endpoint.substr(0, colon);
  return endpoint;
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

const char* CursorShapeName(RemoteCursorShape shape) {
  using Shape = RemoteCursorShape;
  switch (shape) {
    case Shape::none: return "none";
    case Shape::help: return "help";
    case Shape::alias:
    case Shape::copy:
    case Shape::pointer: return "pointer";
    case Shape::progress: return "progress";
    case Shape::wait: return "wait";
    case Shape::crosshair: return "crosshair";
    case Shape::text: return "text";
    case Shape::move: return "move";
    case Shape::no_drop:
    case Shape::not_allowed: return "not_allowed";
    case Shape::grab: return "grab";
    case Shape::grabbing: return "grabbing";
    case Shape::col_resize:
    case Shape::e_resize:
    case Shape::w_resize:
    case Shape::ew_resize: return "ew_resize";
    case Shape::row_resize:
    case Shape::n_resize:
    case Shape::s_resize:
    case Shape::ns_resize: return "ns_resize";
    case Shape::ne_resize:
    case Shape::sw_resize:
    case Shape::nesw_resize: return "nesw_resize";
    case Shape::nw_resize:
    case Shape::se_resize:
    case Shape::nwse_resize: return "nwse_resize";
    default: return "default";
  }
}

const char* CursorRenderModeName(CursorRenderMode mode) {
  switch (mode) {
    case CursorRenderMode::separate: return "separate";
    case CursorRenderMode::embedded: return "embedded";
    case CursorRenderMode::hidden: return "hidden";
    default: return "unknown";
  }
}

CursorState InitialCursor(bool embedded = false) {
  CursorState state{};
  state.visible = !embedded;
  state.shape = embedded ? RemoteCursorShape::none : RemoteCursorShape::default_cursor;
  state.render_mode = embedded ? CursorRenderMode::embedded : CursorRenderMode::unknown;
  return state;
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
    case MiniRtcSignalStatus::MiniRtcSignalTlsCertError: return "tls_cert_error";
    case MiniRtcSignalStatus::MiniRtcSignalClosed:
    default: return "closed";
  }
}

const char* TraversalModeName(MiniRtcTraversalMode mode) {
  switch (mode) {
    case MiniRtcTraversalMode::MiniRtcTraversalLan: return "lan";
    case MiniRtcTraversalMode::MiniRtcTraversalP2P: return "direct";
    case MiniRtcTraversalMode::MiniRtcTraversalRelay: return "relay";
    default: return "unknown";
  }
}

const char* ConnectionPhase(const gui_detail::RemoteSession& session,
                            MiniRtcConnectionStatus status, bool relay, bool has_frame) {
  if (status == MiniRtcConnectionConnected) return has_frame ? "connected" : "waiting_frame";
  if (status == MiniRtcConnectionGathering) return "gathering";
  if (status == MiniRtcConnectionClosed) return "closed";
  if (status == MiniRtcConnectionDisconnected) return "disconnected";
  if (status != MiniRtcConnectionConnecting) return "failed";
  if (const auto& direct = session.lan_session_) {
    switch (direct->phase) {
      case lan::Session::AwaitAuth:
      case lan::Session::AwaitTrustProof:
      case lan::Session::Authenticating: return "authenticating";
      case lan::Session::AwaitAuthResult:
        return direct->auth_started ? "authenticating" : "lan_connecting";
      case lan::Session::Preparing: return "preparing_media";
      case lan::Session::AwaitAnswer: return "requesting";
      case lan::Session::Negotiating: return "ice_checking";
      default: return "lan_connecting";
    }
  }
  using Phase = gui_detail::RemoteSession::NegotiationPhase;
  switch (session.negotiation_phase_.load()) {
    case Phase::authenticating: return "authenticating";
    case Phase::logged_in: return session.join_submitted_ ? "requesting" : "signaling";
    case Phase::ice_checking: return relay ? "turn_connecting" : "ice_checking";
    case Phase::failed: return "failed";
    default: return "signaling";
  }
}

void ClearSessionCredentialRejection(gui_detail::RemoteSession& session) {
  session.credential_rejected_.store(false, std::memory_order_release);
  session.password_prompt_reset_pending_.store(false, std::memory_order_release);
  std::lock_guard lock(session.remote_version_mutex_);
  session.trust_reject_reason_.clear();
}

std::optional<std::string> GenerateRandomHostPassword(std::string_view current) {
  constexpr std::string_view alphabet =
      "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
  constexpr auto unbiased_limit = 256 - 256 % alphabet.size();
  std::string password;
  do {
    password.clear();
    while (password.size() < access_password::kGeneratedLength) {
      unsigned char value = 0;
      if (RAND_bytes(&value, sizeof(value)) != 1) {
        return std::nullopt;
      }
      if (value < unbiased_limit) {
        password.push_back(alphabet[value % alphabet.size()]);
      }
    }
  } while (password == current ||
           password.find_first_not_of("0123456789") == std::string::npos);
  return password;
}

std::string CreateHostPasswordRequestId(uint64_t sequence) {
  const auto timestamp =
      std::chrono::system_clock::now().time_since_epoch().count();
  std::random_device random;
  return std::to_string(timestamp) + "-" + std::to_string(random()) + "-" +
         std::to_string(sequence);
}

nlohmann::json ParseSessionToolCommand(const std::string& request) {
  if (request.size() > 65536) return {};
  auto command = nlohmann::json::parse(request, nullptr, false);
  if (!command.is_object() || !command.contains("op") || !command["op"].is_string()) return {};
  // Annotation points and JSON escapes in a text commit can exceed 4 KiB.
  const auto& op = command["op"];
  if (request.size() > 4096 && op != "send_annotation" && op != "session_text" &&
      !((op == "agent_automation" || op == "agent_files") && request.size() <= 16384)) return {};
  return command;
}

bool ValidSessionText(std::string_view text) {
  // The JSON parser already verified UTF-8. Reject C0 (including NUL), DEL
  // and C1 (U+0080..U+009F) without rejecting continuation bytes in other text.
  constexpr size_t kMaxBytes = 4000;
  static_assert(kMaxBytes <= kMaxTextInputBytes);
  if (text.empty() || text.size() > kMaxBytes) return false;
  unsigned char previous = 0;
  for (unsigned char byte : text) {
    if (byte < 0x20 || byte == 0x7f || (previous == 0xc2 && byte <= 0x9f)) return false;
    previous = byte;
  }
  return true;
}

// The caller holds remote_sessions_mutex_ from the exact ID lookup through
// the send. Never resolve a saved-device alias or route through group input.
std::string AgentSessionTool(const nlohmann::json& command, auto& session) {
  using Json = nlohmann::json;
  const auto fail = [](const char* error) { return Json{{"ok", false}, {"error", error}}.dump(); };
  const auto binding = command.find("media_binding");
  if (binding == command.end() || !binding->is_number_unsigned() || *binding == 0)
    return fail("invalid_request");
  const auto expected = binding->get<uint64_t>();
  if (expected != session.media_binding_.load()) return fail("session_replaced");

  const bool send_text = command["op"] == "session_text";
  std::string message;
  if (send_text) {
    const auto text = command.find("text");
    if (text == command.end() || !text->is_string() ||
        !ValidSessionText(text->get_ref<const std::string&>())) return fail("invalid_request");
    RemoteAction action{};
    action.type = ControlType::text_input;
    action.text = text->get_ref<const std::string&>();
    const auto editor = command.find("editor");
    if (editor != command.end()) {
      if (!editor->is_number_unsigned() || *editor == 0 || *editor > INT32_MAX ||
          session.remote_platform_atomic_.load() != HostPlatform::Android ||
          session.android_editor_.load() != editor->get<int>()) return fail("editor_changed");
      message = Json{{"type", static_cast<int>(action.type)}, {"text", action.text},
                     {"editor", *editor}}.dump();
    } else {
      message = action.to_json();
    }
    if (message.empty()) return fail("invalid_request");
  } else if (command["op"] != "check_agent_access" && command["op"] != "agent_automation" &&
             command["op"] != "agent_result" && command["op"] != "agent_files") {
    return fail("invalid_request");
  }

  if (session.closing_ || session.remote_close_pending_ || session.media_reconnect_queued_ ||
      session.host_disconnected_ || session.host_restarting_ || !session.connection_established_ ||
      session.connection_status_ != MiniRtcConnectionConnected || !session.peer_ ||
      !session.peer_events_ || !session.peer_events_->IsActive())
    return fail("session_not_connected");
  if (!session.peer_events_->DataAllowed() || session.credential_rejected_ ||
      session.password_prompt_reset_pending_ || session.media_paused_for_file_only_ ||
      !session.stream_window_open_) return fail("session_not_allowed");
  {
    // ICE can connect before the host admits the controller.
    std::lock_guard lock(session.remote_version_mutex_);
    if (!session.remote_host_info_received_ || !session.trust_reject_reason_.empty())
      return fail("session_not_allowed");
  }
  {
    std::lock_guard lock(session.privacy_status_mutex_);
    if (!session.privacy_desktop_available_) return fail("session_not_allowed");
  }
  const auto& stats = session.net_traffic_stats_;
  if (!stats.HasRecentReport() || !stats.SrtpActive() || !stats.AudioDataSrtpActive())
    return fail("encryption_required");
  // A short renegotiation can leave the previous connection's frame cached.
  const auto frame = session.received_video_stats_.Get();
  const auto connected = session.session_observability_
      ? session.session_observability_->connected_since_epoch_ns.load() : -1;
  if (frame.width <= 0 || frame.height <= 0 || connected < 0 ||
      frame.decoded_at.time_since_epoch() < std::chrono::nanoseconds(connected) ||
      std::chrono::steady_clock::now() - frame.decoded_at >= std::chrono::seconds(3))
    return fail("video_unavailable");

  // control_mouse_ gates both key and mouse events in SendRemoteInput.
  const bool control = !session.watch_only_ && !session.view_only_locked_ && session.control_mouse_;
  const bool keyboard = control && !session.keyboard_label_.empty();
  const bool mouse = control && session.enable_mouse_control_ && !session.mouse_label_.empty();
  // A transport callback can retire the binding without replacing the map entry.
  if (expected != session.media_binding_.load()) return fail("session_replaced");
  if (command["op"] == "agent_automation" || command["op"] == "agent_result") {
    if (!keyboard || session.control_data_label_.empty()) return fail("session_not_allowed");
    if (command["op"] == "agent_result") {
      const auto id = command.find("request_id");
      if (id == command.end() || !id->is_number_unsigned() || *id <= UINT32_MAX)
        return fail("invalid_request");
      std::lock_guard lock(session.automation_results_mutex_);
      if (*id != session.agent_automation_id_ || expected != session.agent_automation_binding_)
        return fail("session_replaced");
      if (session.agent_automation_result_.empty()) return R"({"ok":true,"pending":true})";
      session.agent_automation_id_ = 0;
      return std::exchange(session.agent_automation_result_, std::string{});
    }
    auto args = command.value("arguments", Json{});
    if (!args.is_object()) return fail("invalid_request");
    const auto action = args.value("operation", Json{});
    if (action == "list_installed_apps") {
      args["include_icons"] = false;
    } else if (action != "tree" && action != "windows" && action != "activate" &&
               action != "focus" && action != "press" && action != "set_value" && action != "launch") {
      return fail("unsupported");
    }
    static std::atomic<uint64_t> next_id{UINT32_MAX};
    const auto id = ++next_id;
    const auto wire = Json{{"type", "automation"}, {"method", "desktop"}, {"version", 1},
        {"id", id}, {"arguments", std::move(args)}}.dump();
    {
      std::lock_guard lock(session.automation_results_mutex_);
      session.agent_automation_id_ = id;
      session.agent_automation_binding_ = expected;
      session.agent_automation_result_.clear();
    }
    if (MiniRtcSendReliableDataFrame(session.peer_, wire.data(), wire.size(),
                                     session.control_data_label_.c_str()) != 0)
      return fail("send_failed");
    return Json{{"ok", true}, {"request_id", id}}.dump();
  }
  if (command["op"] == "agent_files" && !keyboard) return fail("session_not_allowed");
  if (!send_text)
    return Json{{"ok", true}, {"control", control}, {"keyboard", keyboard}, {"mouse", mouse}}.dump();
  if (!keyboard) return fail("session_not_allowed");
  // The host accepts text_input only on its reliable keyboard stream.
  if (MiniRtcSendReliableDataFrame(session.peer_, message.data(), message.size(),
                                   session.keyboard_label_.c_str()) != 0) return fail("send_failed");
  return Json{{"ok", true}}.dump();
}

// Tick and snapshot are synchronous FFI calls on Flutter's UI isolate.
// Sample only counters, never titles, addresses, or captured content. No
// watchdog thread or locks are needed. The duration is reported on return.
#ifdef _WIN32
class UiWorkTiming {
 public:
  explicit UiWorkTiming(const char* name) : call_(name) {}
  void Stage(const char* next) {
    const auto now = GetTickCount64();
    const auto elapsed = now - mark_;
    if (elapsed > longest_) {
      longest_ = elapsed;
      slowest_ = stage_;
    }
    mark_ = now;
    stage_ = next;
  }
  void ActiveSession() { active_session_ = true; }
  ~UiWorkTiming() {
    Stage("done");
    const auto elapsed = mark_ - start_;
    // Tick and snapshot can be called from separate hosts. Limit both
    // sampling and slow-call reports on the calling thread.
    static thread_local ULONGLONG next_sample = 0, next_slow = 0;
    const bool slow = elapsed >= 250 && mark_ >= next_slow;
    if (!slow && (!active_session_ || mark_ < next_sample)) return;
    if (slow) next_slow = mark_ + 5000;
    next_sample = mark_ + 60000;
    const auto process = GetCurrentProcess();
    DWORD handles = 0;
    GetProcessHandleCount(process, &handles);
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof(memory);
    GetProcessMemoryInfo(process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
    LOG_INFO("Windows UI sample call={} elapsed_ms={} longest_stage={} stage_ms={} "
             "private_mb={} working_set_mb={} handles={} gdi={} user={}",
             call_, elapsed, slowest_, longest_, memory.PrivateUsage >> 20,
             memory.WorkingSetSize >> 20, handles,
             GetGuiResources(process, GR_GDIOBJECTS), GetGuiResources(process, GR_USEROBJECTS));
  }
 private:
  const char* call_;
  const char* stage_ = "start";
  const char* slowest_ = "none";
  ULONGLONG start_ = GetTickCount64(), mark_ = start_, longest_ = 0;
  bool active_session_ = false;
};
#else
struct UiWorkTiming {
  explicit UiWorkTiming(const char*) {}
  void Stage(const char*) {}
  void ActiveSession() {}
};
#endif

}  // namespace

class FarlinkCoreEngine : public GuiRuntime {
  using AppLock = core_detail::AppAccessLock;

 public:
  explicit FarlinkCoreEngine(std::string version)
      : app_version_(std::move(version)) {}

  ~FarlinkCoreEngine() {
    Shutdown();
  }

#ifdef _WIN32
  // Flutter runs its own signaling peer while the GUI holds the machine lease.
  // AttachGui marks GUI presence and waits for the unattended peer to release it.
  FarlinkCoreStartResult AttachSharedGui(bool import_existing) {
    if (!input_service::ProtectedInstallDirectory(false)) {
      LOG_ERROR("Shared GUI identity requires the protected installation");
      return FARLINK_CORE_START_PROFILE_UNAVAILABLE;
    }
    const auto cache = path_manager_->GetCachePath();
    const auto trusted = path_manager_->GetConfigPath() / "trusted-devices";
    std::string error;
    if (!import_existing && (settings_.Save() != 0 || !SharedHostIdentity::Prepare(
            cache, trusted, config_center_->ExportSharedHostConfig(), error))) {
      LOG_ERROR("Cannot prepare the shared host identity: {}", error);
      return FARLINK_CORE_START_PROFILE_UNAVAILABLE;
    }
    bool retryable = false;
    auto identity = SharedHostIdentity::AttachGui(
        cache, trusted, import_existing, error, /*claim_signaling=*/true, &retryable);
    if (!identity) {
      LOG_ERROR("Cannot acquire the shared GUI identity: {}", error);
      return retryable ? FARLINK_CORE_START_PROFILE_BUSY : FARLINK_CORE_START_PROFILE_UNAVAILABLE;
    }
    if (import_existing && config_center_->ApplySharedHostConfig(identity->HostConfig()) != 0) {
      LOG_ERROR("Cannot apply the shared GUI host configuration");
      return FARLINK_CORE_START_PROFILE_UNAVAILABLE;
    }
    shared_identity_ = std::move(identity);
    if (!StartCrossDeskService()) LOG_WARN("Could not start the Windows service");
    return FARLINK_CORE_START_OK;
  }

  void TickSharedGui(AppLock::Clock::time_point now) {
    if (!shared_gui_eligible_ || connection_peer_cleanup_.valid()) return;
    if (!shared_gui_change_pending_) {
      if (now < next_shared_gui_poll_) return;
      next_shared_gui_poll_ = now + std::chrono::seconds(2);
      bool enabled = false;
      if (!QueryUnattendedEnabled(enabled) || enabled == static_cast<bool>(shared_identity_) ||
          HasActiveSession() || IsAccountBusy() || signal_rebuild_pending_) return;
      // A new installation must first obtain its device ID from signaling.
      if (enabled && !settings_.HasSignalingCredentials()) return;
      // Let the normal tick drain signaling before exchanging the lease, so
      // an in-flight credential update cannot race with the profile handoff.
      shared_gui_change_pending_ = true;
      CloseConnectionPeer();
      return;
    }
    shared_gui_change_pending_ = false;
    bool enabled = false;
    if (QueryUnattendedEnabled(enabled)) {
      if (enabled && !shared_identity_) {
        if (AttachSharedGui(false) != FARLINK_CORE_START_OK) shared_gui_eligible_ = false;
      } else if (!enabled) {
        shared_identity_.reset();
      }
    }
    signal_rebuild_pending_ = true;
  }
#endif

  int Start() {
    if (started_) return 0;
    per_session_clipboard_ = true;
    path_manager_ = std::make_unique<PathManager>(platform::kMachineAppName);
    if (!path_manager_) return -1;

    exec_log_path_ = path_manager_->GetLogPath().string();
    dll_log_path_ = exec_log_path_;
    InitLogger(exec_log_path_);

    auto cache_dir = path_manager_->GetCachePath();
    auto trusted_dir = path_manager_->GetConfigPath() / "trusted-devices";
#ifdef _WIN32
    wchar_t host_mode[2]{};
    unattended_host_ = GetEnvironmentVariableW(L"FARLINK_UNATTENDED_HOST", host_mode, 2) == 1 &&
        host_mode[0] == L'1';
    if (unattended_host_) {
      std::string error;
      shared_identity_ = SharedHostIdentity::AcquireHost(error);
      if (!shared_identity_) {
        LOG_ERROR("Cannot acquire the unattended host identity: {}", error);
        return -1;
      }
      cache_dir = shared_identity_->CachePath();
      trusted_dir = shared_identity_->TrustedDevicesPath();
    }
#endif
    if (!path_manager_->CreateDirectories(cache_dir)) return -1;
    cache_path_ = cache_dir.string();
    local_preferences_.SetCacheDirectory(cache_dir);
    config_center_ = std::make_unique<ConfigCenter>(cache_path_ + "/config.ini");
    if (!config_center_->ProfileReady()) return FARLINK_CORE_START_PROFILE_UNAVAILABLE;
#ifdef _WIN32
    devices_.SetSuperScreenRecoveryPath(cache_dir / "super_screen_topology_backup.json");
    if (unattended_host_ && config_center_->ApplySharedHostConfig(shared_identity_->HostConfig()) != 0) {
      LOG_ERROR("Invalid unattended host configuration");
      return -1;
    }
    // Import an existing machine profile before opening the user's cache and
    // trust store. The first attachment must instead seed them from disk first.
    shared_gui_eligible_ = !unattended_host_ && !IsLocalSystemProcess() && IsAdministratorProcess() &&
        input_service::IsSiblingClient(GetCurrentProcessId(), platform::InstalledFarlinkDirectory());
    const bool attach_gui = shared_gui_eligible_ && IsUnattendedEnabled();
    const bool import_existing = attach_gui && SharedHostIdentity::Configured();
    if (import_existing) {
      const auto result = AttachSharedGui(true);
      if (result != FARLINK_CORE_START_OK) return result;
    }
#endif

    if (!unattended_host_)
      app_lock_.Load(path_manager_->GetConfigPath(), AppLock::Clock::now());
    InitializeTrustedDevices(trusted_dir);
    if (!unattended_host_)
      InitializePairedContacts(path_manager_->GetConfigPath() / "paired-contacts");

    std::strncpy(signal_server_ip_self_,
                 config_center_->GetSignalServerHost().c_str(),
                 sizeof(signal_server_ip_self_) - 1);
    const int signal_port = config_center_->GetSignalServerPort();
    if (signal_port > 0 && signal_port <= 65535) {
      std::snprintf(signal_server_port_self_, sizeof(signal_server_port_self_),
                    "%d", signal_port);
    }

    try {
      if (settings_.Load() != 0 && unattended_host_) {
        LOG_ERROR("Cannot load the unattended host cache");
        return FARLINK_CORE_START_PROFILE_UNAVAILABLE;
      }
    } catch (const std::exception&) {
      // In particular, do not let an unreadable cache throw across the C
      // boundary, start a new identity, or expose a signed-out default home.
      LOG_ERROR("Cannot load the existing device credential cache");
      return FARLINK_CORE_START_PROFILE_UNAVAILABLE;
    }
#ifdef _WIN32
    if (attach_gui && !import_existing && settings_.HasSignalingCredentials()) {
      const auto result = AttachSharedGui(false);
      if (result != FARLINK_CORE_START_OK) return result;
    }
#endif
    enable_self_hosted_ = config_center_->IsSelfHosted();
    enable_self_hosted_last_ = enable_self_hosted_;
    if (thumbnail_) {
      thumbnail_->SetPreviewMode(config_center_->GetRemotePreviewMode());
    }
    SyncPrivacyScreenSettings();
#ifdef __APPLE__
    mac_permission_dialog_dismissed_ =
        config_center_->IsMacPermissionPromptDismissed();
#endif

    // Audio & events only: Flutter owns windowing/video surfaces.
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    if (!SDL_Init(SDL_INIT_AUDIO | SDL_INIT_EVENTS)) {
      LOG_WARN("SDL audio/events init failed in farlink_core: {}", SDL_GetError());
    } else {
      sdl_inited_ = true;
    }
    if (!unattended_host_) {
      clipboard_.Initialize();
#if defined(__APPLE__) || defined(_WIN32)
      clipboard_.ArmForSessionSharing();
      clipboard_available_ = true;
#endif
    }
    devices_.Initialize();
    if (CreateConnectionPeer() != 0 && unattended_host_) {
      LOG_ERROR("Cannot start the unattended host signaling peer");
      started_ = true;
      Shutdown();
      return -1;
    }
    if (!unattended_host_) LoadAccountSession();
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
    SetIncomingConfirmationUi(false);
#if defined(_WIN32) || defined(__APPLE__)
    ClearShellViewports();
#endif
    StopGamepads();
#if defined(_WIN32) || defined(__APPLE__)
    cursor_motion_.Stop();
#endif
    gamepad_sender_.Shutdown();  // Before peer teardown and SDL_Quit.
    RetireInputTarget();
    started_ = false;
    BeginShutdown();
    while (!ShutdownDrained()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    // Device actions publish into derived-class storage. Join before it is destroyed.
    DrainAccountTasks();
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

  bool PumpMicrophone() {
    if (!started_ || unattended_host_) return false;
    PollSessionMicrophone();
    std::lock_guard lock(microphone_mutex_);
    return !microphone_capture_.session.expired();
  }

  void Tick(bool lan_visible) {
    if (!started_) return;
    UiWorkTiming timing("tick");
    const auto now = AppLock::Clock::now();
    RefreshAppLock(now);
    timing.Stage("network");
    TickLan(lan_visible && !app_lock_.locked());
#ifdef _WIN32
    TickSharedGui(now);
#endif
    timing.Stage("settings/account");
    if (!unattended_host_ && local_preferences_.Tick(*config_center_)) BumpVersion();
    HandleRejectedCredentials();
    HandlePasswordChangeResult();
    HandleCredentialRecovery();
    if (HandleAccountEvents()) {
      BumpVersion();
    }
    TickControlActivity();
    const std::string host_credentials_digest =
        settings_.ActiveIdentity() + "|" +
        (LanAvailable() ? lan_->access_password() : std::string{}) + "|" +
        (LanAvailable() && lan_->password_pending() ? "1" : "0");
    if (host_credentials_digest != last_host_credentials_digest_) {
      last_host_credentials_digest_ = host_credentials_digest;
      BumpVersion();
    }
    TickControllerTrust();
    const std::string confirmation_digest =
        LocalClientLocked() ? std::string{} : IncomingConfirmationSnapshot().dump();
    if (confirmation_digest != last_incoming_confirmations_json_) {
      last_incoming_confirmations_json_ = confirmation_digest;
      BumpVersion();
    }
    timing.Stage("microphone");
    PollSessionMicrophone();
#ifdef _WIN32
    if (microphone_cable_dirty_.exchange(false)) BumpVersion();
#endif
    timing.Stage("gamepad/sender");
    SyncGamepads();
    timing.Stage("gamepad/host-release");
    if (devices_.IsHostScreenLocked() || !IncomingAssistanceAllowed() || remote_input_.InputPaused())
      gamepad_host_.Release();
    timing.Stage("host/mute");
    PollHostMuteStatus();
    timing.Stage("connections");
    HandleRecentConnections();
    HandleConnectionStatusChange();
    if (!app_lock_.locked()) {
      HandlePendingRejoins();
      HandleP2pRetries();
      HandlePendingPresenceProbe();
    }
    HandlePresenceProbeTimeout();
    timing.Stage("display/cursor");
    HandleDisplayResolutionChanges();
    HandlePrivacy();
    HandleCursorModes();
    timing.Stage("automation/interactions");
    // An interactive host runs one admitted automation request per tick.
    if (!unattended_host_) ProcessAutomationRequests();
    devices_.UpdateInteractions();
    BroadcastHostCursor();
    PollPortForward();
    timing.Stage("files/clipboard");
    transfers_.Poll();
    TickSessionClipboard();
    TickPairedContacts();
    if (!controlled_remote_id_.empty()) {
      if (CurrentInputTargetReady()) keyboard_.SendHeartbeat(false);
      else RetireInputTarget();
    }
#ifdef __APPLE__
    {
      const bool prev_sr = mac_screen_recording_permission_granted_;
      const bool prev_ax = mac_accessibility_permission_granted_;
      RefreshMacPermissionStatus(false);
      if (mac_screen_recording_permission_granted_ != prev_sr ||
          mac_accessibility_permission_granted_ != prev_ax) {
        BumpVersion();
      }
    }
#endif
    timing.Stage("cleanup");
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
    if (proxy_rebuild_deferred_ && !HasActiveSession()) {
      proxy_rebuild_deferred_ = false;
      CloseConnectionPeer();
      signal_rebuild_pending_ = true;
      BumpVersion();
    }
    if (signal_rebuild_pending_ && !connection_peer_cleanup_.valid()) {
      signal_rebuild_pending_ = false;
      CreateConnectionPeer();
    }
    timing.Stage("video");
    if (!app_lock_.locked()) {
      AttachVideoBridgesToSessions();
      ConfirmDisplaySources();
      PollRemoteCursors();
      SyncVideoSubscriptions();
    }
    // Periodic fallback for traffic and presence independent of cursor updates.
    if (now - last_bump_ >= std::chrono::milliseconds(200)) {
      last_bump_ = now;
      BumpVersion();
    }
  }

  uint64_t StateVersion() const {
    return state_version_.load(std::memory_order_acquire);
  }

  int AppLockCommand(int action, const char* current, const char* next,
                     int idle_minutes, int lock_on_start) {
    using Result = AppLock::Result;
    if (!started_ || unattended_host_) return static_cast<int>(Result::unavailable);
    const auto now = AppLock::Clock::now();
    RefreshAppLock(now);
    if (action == FARLINK_APP_LOCK_ACTIVITY) {
      if (app_lock_.locked()) return static_cast<int>(Result::locked);
      app_lock_.Activity(now);
      return 0;
    }

    const bool was_locked = app_lock_.locked();
    Result result;
    switch (action) {
      case FARLINK_APP_LOCK_LOCK:
        result = app_lock_.Lock(now);
        break;
      case FARLINK_APP_LOCK_UNLOCK:
        result = app_lock_.Unlock(current, now);
        break;
      case FARLINK_APP_LOCK_CONFIGURE:
        if (lock_on_start != 0 && lock_on_start != 1)
          return static_cast<int>(Result::invalid);
        result = app_lock_.Configure(current, next, idle_minutes, lock_on_start != 0, now);
        break;
      case FARLINK_APP_LOCK_DISABLE:
        result = app_lock_.Disable(current, now);
        break;
      default:
        return static_cast<int>(Result::invalid);
    }
    if (!was_locked && app_lock_.locked()) RetireLocalClientSessions();
    if (result == Result::ok || result == Result::storage_error) BumpVersion();
    return static_cast<int>(result);
  }

  bool LocalClientLocked() {
    if (app_lock_.enabled() && !app_lock_.locked()) RefreshAppLock(AppLock::Clock::now());
    return app_lock_.locked();
  }

  void SetVideoCallback(FarlinkVideoFrameCallback cb, void* user_data) {
    std::lock_guard lock(*video_cb_mutex_);
    *video_cb_fn_ = cb;
    *video_cb_user_data_ = user_data;
#ifdef _WIN32
    *windows_sink_ = {};
#endif
  }

#ifdef _WIN32
  void SetWindowsVideoSink(FarlinkVideoFrameCallback cb, void* user_data,
                           FarlinkWindowsVideoSink sink) {
    std::lock_guard lock(*video_cb_mutex_);
    *video_cb_fn_ = cb;
    *video_cb_user_data_ = user_data;
    *windows_sink_ = sink;
  }
#endif

  int ConnectDevice(const std::string& remote_id, const std::string& password,
                    bool remember_password, bool view_only,
                    const std::string& display_name = {}, bool data_only = false,
                    int ip_family = 0, std::optional<bool> color = std::nullopt) {
    if (ip_family != 0 && ip_family != 4 && ip_family != 6) return -2;
    if (LocalClientLocked()) return -3;
    if (remote_id.empty() || !signal_connected_.load()) return -1;
    dismissed_sessions_.erase(remote_id);
    if (display_name.empty())
      session_display_names_.erase(remote_id);
    else
      session_display_names_[remote_id] = display_name;
    if (const auto session = FindRemoteSession(remote_id))
      ClearSessionCredentialRejection(*session);
    const char* credential = password.c_str();
    bool used_saved_password = false;
    if (password.empty()) {
      const auto saved = std::find_if(recent_connections_.begin(), recent_connections_.end(),
          [&](const auto& entry) {
            const auto& recent = entry.second;
            return recent.remote_id == remote_id && recent.lan.device_id.empty() && recent.remember_password;
          });
      if (saved != recent_connections_.end() && !saved->second.password.empty()) {
        credential = saved->second.password.c_str();
        used_saved_password = true;
      }
    }
    if (!*credential && !trusted_devices_) return -1;
    MediaReconnect media{};
    media.media_paused = data_only;
    media.ip_family = ip_family;
    media.true_color = color;
    const int rc = ConnectTo(remote_id, credential,
                             remember_password || used_saved_password, true, false, media);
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
                                 const std::string& saved_device_id, bool view_only,
                                 const std::string& display_name = {}, bool data_only = false,
                                 int ip_family = 0, std::optional<bool> color = std::nullopt) {
    if (LocalClientLocked()) return {};
    if (address.empty() || port == 0 || port > 65535 || !LanAvailable() ||
        (lan_connecting_ && !lan_connecting_->closing)) return {};
    lan_view_only_pending_ = view_only;
    ConnectLan(address, port, password, remember_password, saved_device_id, color, {}, data_only, ip_family);
    BumpVersion();
    if (!lan_error_.empty() || !lan_connecting_) return {};
    if (!display_name.empty())
      session_display_names_[lan_connecting_->key] = display_name;
    return lan_connecting_->key;
  }

  void DisconnectDevice(const std::string& remote_id) {
    cloud_watch_requests_.erase(remote_id);
    CancelPendingConnection(remote_id);
    if (controlled_remote_id_ == remote_id) RetireInputTarget();
    if (auto session = FindRemoteSession(remote_id)) {
      CloseRemoteSession(std::move(session));
      dismissed_sessions_.insert(remote_id);
    }
    BumpVersion();
  }

  int ReconnectSignal() {
    if (LocalClientLocked()) return -3;
    const int rc = ForceSignalReconnect();
    BumpVersion();
    return rc;
  }

  std::string TrustServerCertJson(const std::string& request_json) {
    const auto failure = [](const char* error) {
      return nlohmann::json{{"ok", false}, {"error", error}, {"fingerprint", ""}}.dump();
    };
    if (LocalClientLocked()) return failure("locked");
    const auto request = nlohmann::json::parse(request_json, nullptr, false);
    if (!request.is_object() || !request.contains("host") || !request["host"].is_string() ||
        !request.contains("port") || !request["port"].is_number_integer() ||
        !request.contains("pem") || !request["pem"].is_string())
      return failure("invalid_request");
    const char* fingerprint_key = request.contains("sha256_fingerprint")
        ? "sha256_fingerprint" : "expected_sha256";
    if (!request.contains(fingerprint_key) || !request[fingerprint_key].is_string())
      return failure("invalid_request");
    const auto port = request["port"].get<int64_t>();
    if (port < 1 || port > 65535) return failure("invalid_endpoint");
    const auto result = TrustServerCertificate(request["host"].get<std::string>(),
        static_cast<int>(port), request[fingerprint_key].get<std::string>(),
        request["pem"].get<std::string>());
    BumpVersion();
    return nlohmann::json{{"ok", result.ok}, {"error", result.error},
                          {"fingerprint", result.fingerprint}}.dump();
  }

  int ClearServerCert() {
    if (LocalClientLocked()) return -3;
    const int result = ClearTrustedServerCertificate();
    BumpVersion();
    return result;
  }

  // LAN recents are keyed by a local hash. Only the advertised device ID can
  // identify the corresponding entry in the signed-in account's roster.
  const std::string& DeviceIdForRecord(const std::string& remote_id) const {
    if (remote_id.empty()) return remote_id;
    for (const auto& [_, recent] : recent_connections_) {
      if (recent.remote_id == remote_id && !recent.lan.device_id.empty()) return recent.lan.device_id;
    }
    return remote_id;
  }

  // The account client performs blocking HTTPS. Keep UI commands ordered (in
  // particular consecutive renames) with a single worker per nonempty queue.
  void QueueDeviceAction(std::function<nlohmann::json()> action) {
    {
      std::lock_guard lock(account_state_mutex_);
      device_actions_.emplace_back(account_session_generation_, std::move(action));
      if (device_actions_.size() != 1) return;
    }
    PushAccountTask(std::async(std::launch::async, [this] {
      std::unique_lock lock(account_state_mutex_);
      while (!device_actions_.empty()) {
        auto [generation, run] = std::move(device_actions_.front());
        if (generation == account_session_generation_) {
          lock.unlock();
          auto result = run();
          lock.lock();
          if (generation == account_session_generation_) {
            device_action_results_.push_back(std::move(result));
            BumpVersion();
          }
        }
        device_actions_.pop_front();
      }
    }));
  }

  int RenameDevice(const std::string& remote_id, const std::string& alias) {
    if (LocalClientLocked()) return -3;
    if (!config_center_ || remote_id.empty()) return -1;
    const int rc = config_center_->SetRecentConnectionAlias(remote_id, alias);
    if (rc != 0) return rc;
    reload_recent_connections_ = true;
    BumpVersion();
    const auto& device_id = DeviceIdForRecord(remote_id);
    {
      std::lock_guard lock(account_state_mutex_);
      if (!account_session_ || !account_session_->IsSignedIn() ||
          std::none_of(account_session_->devices.begin(), account_session_->devices.end(),
                       [&](const auto& device) { return device.device_id == device_id; })) return 0;
    }
    QueueDeviceAction([this, device_id, alias] {
      std::string error;
      const bool ok = AccountRuntime(*this).RenameDevice(device_id, alias, &error);
      return nlohmann::json{{"op", "rename_device"}, {"device_id", device_id}, {"ok", ok},
          {"route", ""}, {"router_name", ""}, {"error", std::move(error)},
          {"message", ok ? "Device name synced to the account." : "Device name saved locally. Account sync failed."}};
    });
    return 0;
  }

  int DeleteDevice(const std::string& remote_id) {
    if (LocalClientLocked()) return -3;
    if (!thumbnail_ || remote_id.empty()) return -1;
    const int rc = thumbnail_->DeleteThumbnail(remote_id);
    NotePairedContactRemoved(remote_id);
    reload_recent_connections_ = true;
    BumpVersion();
    return rc;
  }

  int WakeDevice(const std::string& wake_mac, const std::string& remote_id = {},
                 std::string* error = nullptr) {
    if (LocalClientLocked()) return -3;
    const auto& device_id = DeviceIdForRecord(remote_id);
    auto mac = lan::ParseMacAddress(wake_mac);
    if (wake_mac.empty() && !device_id.empty()) {
      std::lock_guard lock(account_state_mutex_);
      if (account_session_ && account_session_->IsSignedIn()) {
        for (const auto& device : account_session_->devices) {
          if (device.device_id == device_id) {
            mac = lan::ParseMacAddress(device.wake_mac);
            break;
          }
        }
      }
    }
    if ((!mac && (!wake_mac.empty() || device_id.empty())) || (mac && ((*mac)[0] & 1))) return -1;
    if (!AccountRuntime(*this).HasOnlineRouter()) {
      if (!mac) return -1;
      return lan::SendMagicPacket(*mac, {}, 9, error) ? 0 : -2;
    }
    QueueDeviceAction([this, mac, device_id] {
      std::string router_name, error;
      const bool routed = AccountRuntime(*this).WakeDeviceViaRouter(
          mac ? lan::FormatMacAddress(*mac) : std::string{}, device_id, &router_name, &error);
      const bool fallback = !routed && mac.has_value();
      const bool ok = routed || (fallback && lan::SendMagicPacket(*mac, {}, 9, &error));
      const char* message = routed ? "Wake packet sent via the account router." :
          ok ? "Router wake failed. Wake packet sent over the local LAN." :
          fallback ? "Router and local LAN wake both failed." : "Router wake failed. No local MAC address is available.";
      return nlohmann::json{{"op", "wake_device"}, {"device_id", device_id}, {"ok", ok},
          {"route", fallback ? "lan" : "router"}, {"router_name", std::move(router_name)},
          {"message", message}, {"error", std::move(error)}};
    });
    return 1;
  }

  void AccountLogin(const std::string& u, const std::string& p,
                    const std::string& totp) {
    if (LocalClientLocked()) return;
    StartAccountLogin(u, p, totp);
    BumpVersion();
  }

  void AccountRegister(const std::string& invite, const std::string& u,
                       const std::string& p) {
    if (LocalClientLocked()) return;
    StartAccountRegister(invite, u, p);
    BumpVersion();
  }

  void AccountSync() {
    if (LocalClientLocked()) return;
    StartAccountSync();
    BumpVersion();
  }

  void AccountLogout() {
    if (LocalClientLocked()) return;
    StartAccountLogout();
    BumpVersion();
  }

  void AccountRevokeDevice(const std::string& device_id) {
    if (LocalClientLocked()) return;
    StartAccountRevokeDevice(device_id);
    BumpVersion();
  }

  int RemoveTrusted(const std::string& public_key) {
    if (LocalClientLocked()) return -3;
    const bool ok = RemoveTrustedDevice(public_key);
    BumpVersion();
    return ok ? 0 : -1;
  }

  int SetTrustedOnly(bool enabled) {
    if (LocalClientLocked()) return -3;
    if (!config_center_) return -1;
    const int rc = config_center_->SetTrustedDevicesOnly(enabled);
    if (rc == 0) TickControllerTrust();
    BumpVersion();
    return rc;
  }

  int SessionSetQuality(const std::string& remote_id, int quality_preset,
                        int target_fps, int bitrate_cap_bps, int true_color) {
    UiWorkTiming timing("quality");
    if (LocalClientLocked()) return -3;
    auto session = FindRemoteSession(remote_id);
    if (!session) return -1;
    if (bitrate_cap_bps >= 0 && !BitrateCapPreset::ValidBps(bitrate_cap_bps)) return -2;
    if ((quality_preset >= kVideoQualityPresetCount) ||
        (target_fps > 0 && !IsValidCustomVideoFrameRate(target_fps))) return -2;
    // Chroma is negotiated when the peer is created, not a live encoder setting.
    if (true_color >= 0 && session->true_color_444_ != (true_color != 0)) return -2;
    // The legacy signal preference seeds P2P only. Applying a relay or
    // same-subnet profile must not overwrite that seed on the next connection.
    const auto route = session->traversal_mode_.load();
    const bool persist = route != MiniRtcTraversalMode::MiniRtcTraversalRelay &&
        (route != MiniRtcTraversalMode::MiniRtcTraversalLan || session->lan_session_);
    const auto& key = session->device_preference_key_;
    if (quality_preset >= 0) {
      session->custom_video_size_.store(0);
      if (bitrate_cap_bps <= 0)
        bitrate_cap_bps = VideoQualityPresetBitrate(ClampVideoQualityPreset(quality_preset));
      session->video_quality_preset_.store(quality_preset,
                                           std::memory_order_relaxed);
      if (persist && !key.empty()) config_center_->SetVideoQualityPreset(key, quality_preset);
      std::lock_guard lock(session->video_settings_mutex_);
      session->video_settings_.quality = VideoQualityPresetWireQuality(ClampVideoQualityPreset(quality_preset));
    }
    if (target_fps > 0) {
      {
        std::lock_guard lock(session->video_settings_mutex_);
        session->requested_video_frame_rate_ = target_fps;
        session->video_settings_.frame_rate = NearestVideoFrameRateTier(target_fps);
      }
      if (persist && !key.empty()) {
        config_center_->SetDeviceVideoFrameRatePreference(key, target_fps);
      }
    }
    if (bitrate_cap_bps >= 0) {
      session->video_bitrate_cap_bps_.store(bitrate_cap_bps,
                                            std::memory_order_relaxed);
      session->custom_bitrate_enabled_.store(quality_preset < 0 && bitrate_cap_bps > 0,
                                             std::memory_order_relaxed);
      if (bitrate_cap_bps > 0) {
        session->custom_bitrate_mbps_.store(
            std::max(1, bitrate_cap_bps / 1000000), std::memory_order_relaxed);
      }
      if (persist && !key.empty()) {
        config_center_->SetSessionBitrate(key, bitrate_cap_bps,
                                          quality_preset < 0 && bitrate_cap_bps > 0);
      }
    }
    if (route == MiniRtcTraversalMode::MiniRtcTraversalRelay && quality_preset >= 0)
      session->relay_profile_applied_ = true;
    SuperScreenCommand active_super_screen;
    bool refresh_super_screen = false;
    {
      std::lock_guard lock(session->super_screen_mutex_);
      active_super_screen = session->super_screen_state_;
      refresh_super_screen = target_fps > 0 && active_super_screen.enabled &&
                             active_super_screen.accepted;
    }
    if (refresh_super_screen) {
      const int effective_fps =
          NegotiatedVideoFrameRate(target_fps, session->high_fps_supported_);
      DispatchSuperScreen(*session, true,
          active_super_screen.applied_width > 0
              ? active_super_screen.applied_width : active_super_screen.width,
          active_super_screen.applied_height > 0
              ? active_super_screen.applied_height : active_super_screen.height,
          effective_fps);
    }
    session->preview_needs_sync_.store(true, std::memory_order_relaxed);
    BumpVersion();
    return 0;
  }

  int SessionSetSuperScreen(const std::string& remote_id, bool enabled,
                            int width, int height, int fps) {
    if (LocalClientLocked()) return -3;
    auto session = FindRemoteSession(remote_id);
    if (!InteractiveSessionReady(session)) return -1;
    if (!session->supports_super_screen_.load(std::memory_order_relaxed)) return -2;
    if (enabled) {
      if (width < 2 || width > 16384 || height < 2 || height > 16384 ||
          !IsValidSuperScreenRefresh(fps)) return -2;
    } else if (width || height || fps) {
      return -2;
    }
    return DispatchSuperScreen(*session, enabled, width, height, fps);
  }

  int DispatchSuperScreen(RemoteSession& session, bool enabled, int width,
                          int height, int fps) {
    RemoteAction action{};
    action.type = ControlType::super_screen;
    auto& request = action.super_screen;
    request.enabled = enabled;
    request.width = width;
    request.height = height;
    request.fps = fps;
    {
      std::lock_guard lock(session.super_screen_mutex_);
      request.request_id = ++session.next_super_screen_request_id_;
      if (!request.request_id)
        request.request_id = ++session.next_super_screen_request_id_;
      session.super_screen_state_ = request;
      session.super_screen_pending_.store(true, std::memory_order_relaxed);
    }
    if (SendSessionAction(session, action) != 0) {
      std::lock_guard lock(session.super_screen_mutex_);
      if (session.super_screen_state_.request_id == request.request_id) {
        session.super_screen_pending_.store(false, std::memory_order_relaxed);
        session.super_screen_state_.error = "send_failed";
      }
      BumpVersion();
      return -1;
    }
    BumpVersion();
    return 0;
  }

  int SessionSelectDisplay(const std::string& remote_id, int display_index) {
    if (LocalClientLocked()) return -3;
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
    if (!key.empty()) {
      std::unique_lock lock(session->display_resolution_mutex_);
      return RequestDisplaySource(*session, display_index, key, std::move(lock)) ? -1 : 0;
    }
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

  const char* RequestDisplaySource(RemoteSession& s, int slot, const std::string& key,
                                   std::unique_lock<std::mutex> lock) {
    RemoteAction action{};
    action.type = ControlType::select_display_source;
    auto& request = action.resolution_change;
    request.display_id = slot;
    request.display_key = key;
    auto& state = s.display_resolution_;
    if (state.selecting || state.pending || state.virtual_request) return "display_busy";
    request.request_id = state.BeginSource(slot, key, DisplayResolutionState::Clock::now());
    if (!request.request_id) return "display_unavailable";
    lock.unlock();
    // Install the pending identity before the send: a local peer can reply immediately.
    if (SendSessionAction(s, action) != 0) {
      lock.lock();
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
    if (display_changed) {
      if (relative_input_binding_ == target.media_binding_.load()) relative_input_binding_ = 0;
      target.last_pointer_synced_.store(false, std::memory_order_relaxed);
    }
    target.preview_needs_sync_ = true;
    if (!target.device_preference_key_.empty())
      config_center_->SetSelectedDisplay(target.device_preference_key_, display_index);
    BumpVersion();
  }

  int SessionSetWatchOnly(const std::string& remote_id, bool watch_only) {
    if (LocalClientLocked()) return -3;
    auto session = FindRemoteSession(remote_id);
    if (!session) return -1;
    if (session->view_only_locked_.load(std::memory_order_relaxed)) return -2;
    if (watch_only && controlled_remote_id_ == session->remote_id_) RetireInputTarget();
    if (watch_only) relative_input_binding_ = 0;
    if (watch_only) {
      StopSessionMicrophone(*session, true);
      SetClipboardFocus(session, false);
      session->RevokeClipboardFileOffer();
    }
    session->watch_only_.store(watch_only, std::memory_order_relaxed);
    session->enable_mouse_control_ = !watch_only;
    session->control_mouse_ = !watch_only;
    session->preview_needs_sync_ = true;
    if (watch_only) {
      if (clipboard_available_) {
        SetClipboardAllowed(*session, false);
      }
    } else if (clipboard_available_) {
      const bool clip_on =
          session->clipboard_requested_.load(std::memory_order_relaxed) &&
          !session->view_only_locked_.load(std::memory_order_relaxed);
      SetClipboardAllowed(*session, clip_on && clipboard_focus_.lock() == session);
    }
    if (!session->device_preference_key_.empty())
      config_center_->SetWatchModeEnabled(session->device_preference_key_, watch_only);
    BumpVersion();
    return 0;
  }

  int SessionSetCursorMode(const std::string& remote_id, int cursor_mode) {
    if (LocalClientLocked()) return -3;
    auto session = FindRemoteSession(remote_id);
    if (!InteractiveSessionReady(session) || cursor_mode < 0 || cursor_mode > 2 ||
        !session->supports_cursor_modes_) return -1;
    auto& cursor = SessionCursorFor(*session);
    const auto preference = static_cast<CursorMode>(cursor_mode);
    {
      std::shared_lock lock(remote_sessions_mutex_);
      if (!SendCursorModeLocked(*session, cursor, preference)) return -1;
    }
    cursor.preference = preference;
    if (!session->device_preference_key_.empty())
      config_center_->SetDeviceCursorMode(session->device_preference_key_, cursor_mode);
    BumpVersion();
    return 0;
  }

  int SessionSetAudioMuted(const std::string& remote_id, bool muted) {
    if (LocalClientLocked()) return -3;
    auto session = FindRemoteSession(remote_id);
    if (!session) return -1;
    if (muted) {
      MuteRemoteAudio(session);
    } else {
      UnmuteRemoteAudio(session);
    }
    if (!session->device_preference_key_.empty())
      config_center_->SetRemoteAudioEnabled(session->device_preference_key_, !muted);
    BumpVersion();
    return 0;
  }

  int SessionSetVolume(const std::string& remote_id, int percent) {
    if (LocalClientLocked()) return -3;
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
    if (LocalClientLocked()) return -3;
    auto session = FindRemoteSession(remote_id);
    if (!InteractiveSessionReady(session) || !session->host_mute_supported_.load()) return -1;
    RemoteAction action{};
    action.type = ControlType::host_mute;
    action.a = muted;
    if (SendSessionAction(*session, action) != 0) return -1;
    session->host_mute_requested_.store(muted, std::memory_order_relaxed);
    if (!session->device_preference_key_.empty())
      config_center_->SetHostMuteEnabled(session->device_preference_key_, muted);
    BumpVersion();
    return 0;
  }

  int SessionSetPrivacy(const std::string& remote_id, bool enabled) {
    if (LocalClientLocked()) return -3;
    auto session = FindRemoteSession(remote_id);
    if (!InteractiveSessionReady(session)) return -1;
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
    const auto command = ParseSessionToolCommand(request);
    if (!command.is_object()) return reply(false, "invalid_request");
    const auto& op = command["op"].get_ref<const std::string&>();
    // Local cleanup is allowed after a lock or loss of focus. It cannot send
    // new work, consume other viewers' results or return any remote content.
    if (op == "agent_discard") {
      const auto id = command.value("request_id", Json{});
      const auto binding = command.value("media_binding", Json{});
      if (!id.is_number_unsigned() || id == 0 || !binding.is_number_unsigned() || binding == 0)
        return reply(false, "invalid_request");
      const auto session = FindRemoteSession(remote_id);
      if (!session) return reply(true);
      if (id > UINT32_MAX) {
        std::lock_guard lock(session->automation_results_mutex_);
        if (id == session->agent_automation_id_ && binding == session->agent_automation_binding_) {
          session->agent_automation_id_ = 0;
          session->agent_automation_result_.clear();
        }
      } else if (id == session->agent_browser_request_ && binding == session->agent_browser_binding_) {
        transfers_.browser().CancelList(remote_id, std::exchange(session->agent_browser_request_, 0));
      }
      return reply(true);
    }
    if (LocalClientLocked() && op != "disconnect_incoming" &&
        !(op == "incoming_confirmation_ui" && command.value("enabled", Json{}) == false))
      return reply(false, "app_locked");
    if (op == "disconnect_device_controls") {
      if (!started_ || stopping_ || command.value("to", Json{}) != remote_id ||
          !RequestControlDisconnect(command)) return reply(false, "control_changed");
      return reply(true);
    }
    if (op == "check_agent_access" || op == "session_text" || op == "agent_automation" ||
        op == "agent_result" || op == "agent_files") {
      if (!started_ || stopping_ || unattended_host_ || remote_id.empty() ||
          dismissed_sessions_.contains(remote_id)) return reply(false, "session_not_allowed");
      std::shared_lock lock(remote_sessions_mutex_);
      const auto it = remote_sessions_.find(remote_id);
      if (it == remote_sessions_.end() || !it->second) return reply(false, "session_not_connected");
      auto session = it->second;
      auto result = AgentSessionTool(command, *session);
      if (op != "agent_files" || !Json::parse(result).value("ok", false)) return result;
      lock.unlock();
      return AgentFiles(remote_id, session, command);
    }
    if (op == "connect_data") {
      // Set intent before creating the peer, including deferred reconnects.
      // Keep the existing connect ABI and its view-only flag unchanged.
      if (!command.contains("password") || !command["password"].is_string() ||
          !command.contains("remember") || !command["remember"].is_boolean())
        return reply(false, "invalid_request");
      const auto& password = command["password"].get_ref<const std::string&>();
      const bool remember = command["remember"].get<bool>();
      if (password.find('\0') != std::string::npos) return reply(false, "invalid_request");
      std::string id;
      if (command.contains("address")) {
        if (!command["address"].is_string() || !command.contains("port") ||
            !command["port"].is_number_unsigned() || command["port"] > 65535)
          return reply(false, "invalid_request");
        id = ConnectLanEndpoint(command["address"].get<std::string>(), command["port"].get<unsigned>(),
                                password, remember, remote_id, false, {}, true);
      } else if (ConnectDevice(remote_id, password, remember, false, {}, true) == 0) {
        id = remote_id;
      }
      return Json{{"ok", !id.empty()}, {"remote_id", id}}.dump();
    }
    if (op == "wake_device") {
      const auto mac = command.find("wake_mac");
      if (mac != command.end() && !mac->is_string()) return reply(false, "invalid_request");
      std::string error;
      const int rc = WakeDevice(mac == command.end() ? std::string{} : mac->get<std::string>(),
                                remote_id, &error);
      if (rc == -3) return reply(false, "app_locked");
      if (rc == -1) return reply(false, "invalid_mac");
      return Json{{"ok", rc >= 0}, {"pending", rc == 1}, {"route", rc == 1 ? "router" : "lan"},
          {"message", rc == 1 ? "Router wake requested." :
                      rc == 0 ? "Wake packet sent over the local LAN." : "Local LAN wake failed."},
          {"error", std::move(error)}}.dump();
    }
    if (op == "incoming_confirmation_ui") {
      const auto enabled = command.find("enabled");
      if (enabled == command.end() || !enabled->is_boolean()) return reply(false, "invalid_request");
      SetIncomingConfirmationUi(enabled->get<bool>());
      BumpVersion();
      return reply(true);
    }
    if (op == "decide_incoming_request") {
      const auto ticket = command.find("ticket");
      const auto allow = command.find("allow");
      if (ticket == command.end() || !ticket->is_number_unsigned() || allow == command.end() ||
          !allow->is_boolean()) return reply(false, "invalid_request");
      if (!DecideIncomingConfirmation(remote_id, ticket->get<uint64_t>(), allow->get<bool>()))
        return reply(false, "session_replaced");
      BumpVersion();
      return reply(true);
    }
    if (op == "refresh_host_password") {
      const std::string identity = settings_.ActiveIdentity();
      std::string current_pw;
      if (const auto at = identity.find('@'); at != std::string::npos) {
        current_pw = identity.substr(at + 1);
      }
      const auto generated = GenerateRandomHostPassword(current_pw);
      if (!generated) return reply(false, "generate_failed");
      const auto error = RequestHostPasswordChange(*generated);
      return error.empty() ? reply(true) : reply(false, error);
    }
    if (op == "set_host_password") {
      const auto password = command.find("password");
      if (password == command.end() || !password->is_string()) {
        return reply(false, "invalid_request");
      }
      const auto error = RequestHostPasswordChange(password->get<std::string>());
      return error.empty() ? reply(true) : reply(false, error);
    }
    if (op == "refresh_lan_password") {
      const auto error = RefreshLanHostPassword();
      return error.empty() ? reply(true) : reply(false, error);
    }
    if (op == "set_lan_password") {
      const auto password = command.find("password");
      if (password == command.end() || !password->is_string()) {
        return reply(false, "invalid_request");
      }
      const auto error = SetLanHostPassword(password->get<std::string>());
      return error.empty() ? reply(true) : reply(false, error);
    }
    const auto integer = [&](const char* key, int max) {
      const auto value = command.find(key);
      if (value == command.end() || !value->is_number_integer() || *value < 1 || *value > max)
        return 0;
      return value->get<int>();
    };
    if (op == "incoming_clipboard") {
      const auto ticket = command.find("ticket"), enabled = command.find("enabled");
      if (!clipboard_available_ || ticket == command.end() || !ticket->is_number_unsigned() ||
          enabled == command.end() || !enabled->is_boolean()) return reply(false, "invalid_request");
      {
        std::unique_lock lock(connection_status_mutex_);
        if (!incoming_sessions_.SetClipboard(remote_id, ticket->get<uint64_t>(), enabled->get<bool>()))
          return reply(false, "session_replaced");
      }
      clipboard_.ResetHostedFileGrant(remote_id);
      ObserveClipboard(Clipboard::ChangeCount());
      BumpVersion();
      return reply(true);
    }
    if (op == "disconnect_incoming") {
      const auto ticket = command.find("ticket");
      if (ticket == command.end() || !ticket->is_number_unsigned()) return reply(false, "invalid_request");
      if (!DisconnectIncomingSession(remote_id, ticket->get<uint64_t>())) return reply(false, "session_replaced");
      BumpVersion();
      return reply(true);
    }
    auto session = FindRemoteSession(remote_id);
    if (op == "set_microphone" || op == "set_true_color" || op == "set_hdr" ||
        op == "hdr_output" || op == "turn_once" || op == "set_ip_family" || op == "pointer_capture") {
      if (!session) return reply(false, "session_not_connected");
      const auto binding = command.find("media_binding");
      if (binding == command.end() || *binding != session->media_binding_.load())
        return reply(false, "session_replaced");
    }
    if (op == "set_ip_family") {
      const auto family = command.find("ip_family");
      if (family == command.end() || !family->is_number_integer() ||
          (*family != 0 && *family != 4 && *family != 6))
        return reply(false, "invalid_request");
      if (*family == session->ice_ip_family_) return reply(true);
      if (session->lan_session_ && !lan::MatchesIpFamily(session->lan_endpoint_address_,
            session->lan_endpoint_port_, family->get<int>())) return reply(false, "ip_family_mismatch");
      return ReconnectSessionMedia(session, std::nullopt, std::nullopt, false, family->get<int>());
    }
    if (op == "hdr_output") {
      if (!session->hdr_enabled_) return reply(false, "session_replaced");
      const bool presented = command.value("presented", false);
      session->hdr_presented_ = presented;
      if (!presented) SetHdr(*session, false, "hdr_output_unavailable");
      BumpVersion();
      return reply(true);
    }
    if (op == "set_microphone" || op == "set_true_color" || op == "set_hdr") {
      const auto enabled = command.find("enabled");
      if (enabled == command.end() || !enabled->is_boolean())
        return reply(false, "invalid_request");
      const bool on = enabled->get<bool>();
      if (op == "set_hdr") {
        if (on) {
#if !defined(_WIN32) && !defined(__APPLE__)
          return reply(false, "hdr_output_unavailable");
#endif
          if (!session->preview_subscription_supported_) return reply(false, "hdr_host_unavailable");
          if (const auto* reason = TrueColorBlock(*session)) return reply(false, reason);
          if (!session->true_color_444_) return ReconnectSessionMedia(session, true, std::nullopt, true);
        }
        SetHdr(*session, on, nullptr);
        BumpVersion();
        return reply(true);
      }
      if (op == "set_microphone") {
        if (on) {
          if (const auto* error = MicrophoneBlock(*session)) return reply(false, error);
          if (!InteractiveSessionReady(session)) return reply(false, "session_not_allowed");
        }
        if (const auto* error = SetSessionMicrophone(session, on)) return reply(false, error);
        BumpVersion();
        return reply(true);
      }
      return ReconnectSessionMedia(session, on, std::nullopt);
    }
    if (op == "turn_once") {
      const auto transport = command.find("transport");
      if (transport != command.end() && *transport == "default") {
        if (!session->turn_once_) return reply(false, "relay_not_requested");
        return ReconnectSessionMedia(session, std::nullopt, std::nullopt);
      }
      if (transport == command.end() || (*transport != "udp" && *transport != "tcp"))
        return reply(false, "invalid_request");
      return ReconnectSessionMedia(session, std::nullopt, *transport == "tcp"
          ? MiniRtcTurnMode::MiniRtcTurnForceTcp : MiniRtcTurnMode::MiniRtcTurnForceUdp);
    }
    if (op == "set_bitrate") {
      const auto bps = command.find("bps"), custom = command.find("custom");
      if (bps == command.end() || !bps->is_number_integer() || *bps < 0 ||
          *bps > BitrateCapPreset::kWireMaxBps || custom == command.end() || !custom->is_boolean())
        return reply(false, "invalid_request");
      const int value = bps->get<int>();
      const bool is_custom = custom->get<bool>();
      if (!BitrateCapPreset::ValidBps(value) || (is_custom && !value)) return reply(false, "invalid_request");
      if (!session || session->closing_ || session->connection_status_ != MiniRtcConnectionConnected)
        return reply(false, "session_not_connected");
      uint32_t size = is_custom ? session->custom_video_size_.load() : 0;
      if (command.contains("width") || command.contains("height")) {
        if (!command.contains("media_binding") ||
            command.at("media_binding") != session->media_binding_.load())
          return reply(false, "session_replaced");
        const auto w = command.find("width"), h = command.find("height");
        if (w == command.end() || h == command.end() ||
            !w->is_number_integer() || !h->is_number_integer() ||
            *w < 0 || *h < 0 || *w > 16384 || *h > 16384 ||
            !PreviewSubscription::ValidResolution(w->get<int>(), h->get<int>()) ||
            (w->get<int>() & 1) || (h->get<int>() & 1) || (!is_custom && *w != 0))
          return reply(false, "invalid_request");
        if (*w != 0 && !session->preview_resolution_supported_)
          return reply(false, "resolution_unsupported");
        size = (w->get<uint32_t>() << 16) | h->get<uint32_t>();
      }
      const auto route = session->traversal_mode_.load();
      const bool persist = route != MiniRtcTraversalMode::MiniRtcTraversalRelay &&
          (route != MiniRtcTraversalMode::MiniRtcTraversalLan || session->lan_session_);
      if (persist && !session->device_preference_key_.empty() &&
          config_center_->SetSessionBitrate(session->device_preference_key_, value, is_custom) != 0)
        return reply(false, "save_failed");
      session->custom_video_size_.store(size);
      session->video_bitrate_cap_bps_.store(value);
      session->custom_bitrate_enabled_.store(is_custom);
      if (is_custom) session->custom_bitrate_mbps_.store(value / 1'000'000);
      session->preview_needs_sync_.store(true);
      BumpVersion();
      return reply(true);
    }
    if (op == "set_media_paused") {
      const auto paused = command.find("paused");
      if (paused == command.end() || !paused->is_boolean()) return reply(false, "invalid_request");
      if (!session || session->closing_) return reply(false, "session_not_connected");
      // The next subscription stops or resumes video and audio. Files and the
      // browser keep their own channels throughout.
      session->media_paused_for_file_only_.store(paused->get<bool>());
      session->preview_needs_sync_.store(true);
      BumpVersion();
      return reply(true);
    }
    if (op == "poll_automation_results") {
      if (!session) return reply(false, "session_not_connected");
      std::deque<std::string> results;
      {
        std::lock_guard lock(session->automation_results_mutex_);
        results.swap(session->automation_results_);
      }
      // Each entry carries the request_id that list_installed_apps or
      // launch_app returned, ok, and the host's result fields or its error.
      std::string out = R"({"ok":true,"results":[)";
      for (const auto& result : results) {
        if (out.back() != '[') out += ',';
        out += result;
      }
      out += "]}";
      return out;
    }
    if (op == "set_super_screen_keep_on_disconnect") {
      const auto keep = command.find("keep");
      if (!session || keep == command.end() || !keep->is_boolean()) {
        return reply(false, "invalid_request");
      }
      if (!InteractiveSessionReady(session)) {
        return reply(false, "session_not_allowed");
      }
      const int rc = SetSuperScreenKeepOnDisconnect(remote_id, keep->get<bool>());
      BumpVersion();
      return rc == 0 ? reply(true) : reply(false, "super_screen_keep_failed");
    }
    if (op == "pointer_capture") {
      const auto enabled = command.find("enabled");
      if (!session || enabled == command.end() || !enabled->is_boolean() ||
          !InteractiveSessionReady(session)) return reply(false, "session_not_allowed");
      capture_binding_ = session->media_binding_.load();
      pointer_captured_ = enabled->get<bool>();
      if (!pointer_captured_) relative_input_binding_ = 0;
      return reply(true);
    }
    if (op == "viewport_focus" || op == "share_clipboard") {
      const auto enabled = command.find("enabled");
      if (!session || enabled == command.end() || !enabled->is_boolean())
        return reply(false, "unsupported");
      const bool on = enabled->get<bool>();
      if (on && !InteractiveSessionReady(session)) return reply(false, "session_not_allowed");
      if (op == "viewport_focus") {
        if (on && gamepad_view_.lock() != session) {
          StopGamepads();
          gamepad_view_ = session;
        }
        if (!on && gamepad_view_.lock() == session) StopGamepads();
        if (!on && foreground_input_target_.lock() == session) RetireInputTarget();
        if (on) {
          // A stream keeps this claim while a local application has focus
          // for a paste. Only another stream takes it over.
          const auto previous = clipboard_stream_focus_.lock();
          if (previous && previous != session) previous->SetClipboardStreamFocused(false);
          session->SetClipboardStreamFocused(true);
          clipboard_stream_focus_ = session;
        }
        if (clipboard_available_) SetClipboardFocus(session, on);
      } else {
        if (!clipboard_available_) return reply(false, "unsupported");
        session->clipboard_requested_ = on;
        // Withdrawn consent also expires an offer the system already holds.
        if (!on) session->RevokeClipboardFileOffer();
        SetClipboardAllowed(*session, on && clipboard_focus_.lock() == session);
        BumpVersion();
      }
      return reply(true);
    }
    if (op == "switch_connection_mode") {
      if (!session || session->closing_ || !session->connection_established_ ||
          session->connection_status_ != MiniRtcConnectionConnected) {
        return reply(false, "session_not_ready");
      }
      if (!command.contains("mode") || !command["mode"].is_string()) {
        return reply(false, "invalid_request");
      }
      const auto mode = command["mode"].get<std::string>();
      if (mode != "auto" && mode != "direct" && mode != "p2p" && mode != "relay") {
        return reply(false, "invalid_mode");
      }
      const bool persist = command.value("persist", false);
      std::array<char, access_password::kMaxLength + 1> password;
      std::memcpy(password.data(), session->remote_password_, password.size());
      const bool remember = session->remember_password_;
      const bool view_only = session->watch_only_.load();
      const bool is_lan = session->lan_session_ != nullptr;
      std::string lan_addr = command.value("lan_address", std::string{});
      int lan_port = command.value("lan_port", 0);
      if (lan_addr.empty()) lan_addr = session->lan_endpoint_address_;
      if (lan_port <= 0 || lan_port > 65535) {
        lan_port = session->lan_endpoint_port_ > 0
            ? static_cast<int>(session->lan_endpoint_port_)
            : (config_center_ ? config_center_->GetDevicePreferredLanPort(session->device_preference_key_) : 52888);
      }
      if (lan_addr.empty() && config_center_ && !session->device_preference_key_.empty()) {
        lan_addr = config_center_->GetDevicePreferredLanAddress(session->device_preference_key_);
      }
      const std::string lan_dev_id = session->lan_device_id_;
      if (persist && config_center_ && !session->device_preference_key_.empty()) {
        config_center_->SetDeviceConnectionMode(session->device_preference_key_, mode);
      }
      if (mode == "direct" && !lan_addr.empty()) {
        if (!lan::MatchesIpFamily(lan_addr, lan_port, session->ice_ip_family_)) {
          OPENSSL_cleanse(password.data(), password.size());
          return reply(false, "ip_family_mismatch");
        }
        if (controlled_remote_id_ == remote_id) RetireInputTarget();
        StopSessionMicrophone(*session, true);
        CloseRemoteSession(session);
        dismissed_sessions_.insert(remote_id);
        const std::string new_key = ConnectLanEndpoint(
            lan_addr, static_cast<unsigned>(lan_port), password.data(), remember,
            lan_dev_id, view_only, {}, false, session->ice_ip_family_, session->true_color_444_);
        OPENSSL_cleanse(password.data(), password.size());
        if (new_key.empty()) {
          return reply(false, lan_error_.empty() ? "lan_connect_failed" : lan_error_);
        }
        dismissed_sessions_.erase(new_key);
        BumpVersion();
        return Json{{"ok", true}, {"mode", mode}, {"remote_id", new_key}}.dump();
      }
      std::string target_id = is_lan ? command.value("signal_device_id", std::string{}) : remote_id;
      if (target_id.empty()) {
        OPENSSL_cleanse(password.data(), password.size());
        return reply(false, "no_signal_id");
      }
      if (!signal_connected_.load()) {
        OPENSSL_cleanse(password.data(), password.size());
        return reply(false, "signal_disconnected");
      }
      pending_connection_mode_overrides_[target_id] = mode;
      cloud_watch_requests_[target_id] = view_only;
      if (controlled_remote_id_ == remote_id) RetireInputTarget();
      StopSessionMicrophone(*session, true);
      CloseRemoteSession(session);
      if (is_lan) {
        dismissed_sessions_.insert(remote_id);
      }
      dismissed_sessions_.erase(target_id);
      const int rc = ConnectTo(target_id, password.data(), remember, true, false,
          {session->true_color_444_, std::nullopt, view_only,
           session->view_only_locked_.load(), session->media_paused_for_file_only_.load(),
           session->hdr_enabled_.load(), session->ice_ip_family_});
      OPENSSL_cleanse(password.data(), password.size());
      if (rc != 0) {
        pending_connection_mode_overrides_.erase(target_id);
        return reply(false, "connect_failed");
      }
      if (auto next = FindRemoteSession(target_id)) {
        if (!next->closing_) ApplyWatchRequest(*next, view_only);
        AttachVideoBridge(*next);
      }
      BumpVersion();
      return Json{{"ok", true}, {"mode", mode}, {"remote_id", target_id}}.dump();
    }
    if (op == "display_sources") {
      if (!session || session->closing_ || session->connection_status_ != MiniRtcConnectionConnected)
        return reply(false, "session_not_connected");
      Json result{{"ok", true}};
      AppendSessionDisplays(result, *session);
      return result.dump();
    }
    // Remote annotations are drawn in Watch Mode as well as interactive control,
    // so they must not be gated by !watch_only_ inside InteractiveSessionReady.
    if (op == "send_annotation") {
      if (!session || session->closing_ ||
          session->connection_status_ != MiniRtcConnectionConnected ||
          !session->peer_ || !session->peer_events_ ||
          !session->peer_events_->IsActive() ||
          !session->peer_events_->DataAllowed()) {
        return reply(false, "session_not_connected");
      }
      const auto action_it = command.find("action");
      if (action_it == command.end() || !action_it->is_string()) {
        return reply(false, "invalid_request");
      }
      Json payload{
          {"type", static_cast<int>(ControlType::remote_annotation)},
          {"action", action_it->get<std::string>()},
          {"display_id", command.value("display_id", 0)},
      };
      if (command.contains("color") && command["color"].is_number_unsigned()) {
        payload["color"] = command["color"].get<uint32_t>();
      }
      if (command.contains("width") && command["width"].is_number()) {
        payload["width"] = command["width"].get<double>();
      }
      if (command.contains("points") && command["points"].is_array()) {
        payload["points"] = command["points"];
      }
      if (SendSessionControl(*session, payload.dump()) != 0) {
        return reply(false, "send_failed");
      }
      return Json{{"ok", true}}.dump();
    }
    if (op == "list_installed_apps" || op == "launch_app") {
      // Headless data-only connections (08-03, 08-04, 08-06) may query installed
      // apps and launch apps as soon as the reliable control channel is ready,
      // without requiring interactive mouse/video readiness or !watch_only_.
      if (!session || session->closing_ ||
          session->connection_status_ != MiniRtcConnectionConnected ||
          !session->peer_ || !session->peer_events_ ||
          !session->peer_events_->IsActive() ||
          !session->peer_events_->DataAllowed() ||
          session->view_only_locked_.load()) {
        return reply(false, "session_not_allowed");
      }
      // ICE connected can precede host admission. Wait for that host's
      // capability announcement before sending a non-idempotent launch.
      {
        std::lock_guard lock(session->remote_version_mutex_);
        if (!session->remote_host_info_received_) return reply(false, "host_not_ready");
      }
      Json arguments;
      if (op == "launch_app") {
        const auto application = command.find("application");
        if (application == command.end() || !application->is_string() ||
            application->get_ref<const std::string&>().empty())
          return reply(false, "invalid_request");
        arguments = {{"operation", "launch"}, {"application", *application}};
      } else {
        arguments = {{"operation", "list_installed_apps"}, {"include_icons", true}};
        for (const char* key : {"offset", "limit", "icon_size"}) {
          const auto value = command.find(key);
          if (value == command.end()) continue;
          if (!value->is_number_unsigned()) return reply(false, "invalid_request");
          arguments[key] = *value;
        }
        if (const auto icons = command.find("include_icons"); icons != command.end()) {
          if (!icons->is_boolean()) return reply(false, "invalid_request");
          arguments["include_icons"] = *icons;
        }
      }
      if (!++next_automation_request_) ++next_automation_request_;
      const auto id = next_automation_request_;
      const auto message = Json{{"type", "automation"}, {"version", 1}, {"id", id},
          {"method", "desktop"}, {"arguments", std::move(arguments)}}.dump();
      if (SendSessionControl(*session, message) != 0) return reply(false, "send_failed");
      return Json{{"ok", true}, {"request_id", id}}.dump();
    }
    if (!InteractiveSessionReady(session)) return reply(false, "session_not_allowed");
    if (op == "trackpad_contacts") {
      trackpad::Frame frame;
      if (!session->trackpad_backend_.load() || !session->enable_mouse_control_ ||
          !command.contains("media_binding") || command["media_binding"] != session->media_binding_.load() ||
          !trackpad::Parse(command, frame)) return reply(false, "invalid_request");
      const Json payload{{"type", static_cast<int>(ControlType::trackpad_gesture)},
                         {"kind", "contacts"}, {"phase", static_cast<int>(frame.phase)},
                         {"points", command["points"]}};
      return SendSessionControl(*session, payload.dump()) == 0
                 ? Json{{"ok", true}}.dump() : reply(false, "send_failed");
    }
    if (op == "trackpad_gesture") {
      const auto kind_it = command.find("kind");
      if (kind_it == command.end() || (*kind_it != "pinch" && *kind_it != "scroll")) {
        return reply(false, "invalid_request");
      }
      Json payload{
          {"type", static_cast<int>(ControlType::trackpad_gesture)},
          {"kind", kind_it->get<std::string>()},
          {"phase", command.value("phase", 1)},
          {"display_id", command.value("display_id", session->selected_display_)},
          {"x", command.value("x", 0.5)},
          {"y", command.value("y", 0.5)},
          {"delta", command.value("delta", 0.0)},
          {"dx", command.value("dx", 0.0)},
          {"dy", command.value("dy", 0.0)},
      };
      return SendSessionControl(*session, payload.dump()) == 0
                 ? Json{{"ok", true}}.dump()
                 : reply(false, "send_failed");
    }

    if (op == "create_virtual_display" || op == "release_virtual_display") {
      const bool create = op == "create_virtual_display";
      RemoteAction action{};
      action.type = ControlType::session_virtual_display;
      auto& v = action.virtual_display;
      auto& state = session->display_resolution_;
      {
        std::lock_guard lock(session->display_resolution_mutex_);
        const auto now = DisplayResolutionState::Clock::now();
        state.ExpireVirtual(now);
        if (!command.contains("display_binding") || command["display_binding"] != state.binding)
          return reply(false, "display_replaced");
        if (state.virtual_request || state.selecting || state.pending) return reply(false, "display_busy");
        std::string target_key;
        if (!create && command.contains("display_key") && command["display_key"].is_string()) {
          target_key = command["display_key"].get<std::string>();
        }
        const bool key_is_virtual = !target_key.empty() &&
            std::find(state.virtual_keys.begin(), state.virtual_keys.end(), target_key) != state.virtual_keys.end();
        const size_t limit = state.virtual_limit ? state.virtual_limit :
            (session->remote_platform_atomic_.load() == HostPlatform::MacOS ? 1 : kSessionVirtualDisplayLimit);
        if (create ? !state.virtual_supported || state.virtual_keys.size() >= limit
                   : !key_is_virtual)
          return reply(false, "virtual_unavailable");
        v = {DisplayResolutionState::NextRequestId(), create, false, create ? std::string{} : target_key};
        if (const auto it = command.find("mode"); it != command.end()) {
          if (!create || !it->is_array() || it->size() != 3 ||
              !std::all_of(it->begin(), it->end(), [](const Json& n) { return n.is_number_integer(); }))
            return reply(false, "invalid_request");
          const auto found = std::find_if(state.virtual_modes.begin(), state.virtual_modes.end(),
              [&](const SessionVirtualMode& mode) { return *it == Json(mode); });
          if (found == state.virtual_modes.end()) return reply(false, "virtual_unavailable");
          v.mode = *found;
        }
        state.virtual_request = DisplayResolutionState::VirtualRequest{v.request_id, create, now, v.display_key};
        state.virtual_error = "";
      }
      if (SendSessionAction(*session, action) != 0) {
        std::lock_guard lock(session->display_resolution_mutex_);
        if (state.virtual_request && state.virtual_request->id == v.request_id) {
          state.virtual_request.reset();
          state.virtual_error = "send_failed";
        }
        BumpVersion();
        return reply(false, "send_failed");
      }
      BumpVersion();
      return Json{{"ok", true}, {"request_id", v.request_id}}.dump();
    }
    if (op == "select_display_source") {
      const auto id = command.find("display_id"), key = command.find("display_key");
      if (id == command.end() || !id->is_number_integer() || *id < 0 ||
          *id >= kMaxResolutionDisplays || key == command.end() || !key->is_string())
        return reply(false, "invalid_display_source");
      const auto slot = id->get<int>();
      const auto& identity = key->get_ref<const std::string&>();
      std::unique_lock lock(session->display_resolution_mutex_);
      const auto& state = session->display_resolution_;
      if (!command.contains("display_binding") || command["display_binding"] != state.binding ||
          !command.contains("display_revision") || command["display_revision"] != state.revision)
        return reply(false, "display_replaced");
      if (const auto* error = RequestDisplaySource(*session, slot, identity, std::move(lock)))
        return reply(false, error);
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
    const bool power_action = op == "shutdown_remote_bound" || op == "reboot_remote_bound";
    if (op == "lock_windows" || op == "lock_windows_bound" || power_action) {
      if (op != "lock_windows") {
        std::lock_guard lock(session->display_resolution_mutex_);
        if (!command.contains("display_binding") || command["display_binding"] != session->display_resolution_.binding)
          return reply(false, "session_replaced");
      }
      if (power_action ? !session->supports_power_actions_.load()
                       : session->remote_platform_atomic_.load() != HostPlatform::Windows)
        return reply(false, "unsupported");
      RemoteAction action{};
      action.type = ControlType::service_command;
      action.c.flag = op == "shutdown_remote_bound" ? ServiceCommandFlag::shutdown :
          op == "reboot_remote_bound" ? ServiceCommandFlag::reboot : ServiceCommandFlag::lock_workstation;
      return SendSessionAction(*session, action) == 0 ? reply(true) : reply(false, "send_failed");
    }
    const bool sync_follow = op == "sync_display_mode";
    const bool follow = op == "follow_display_mode" || sync_follow;
    const bool scale = op == "set_display_scale";
    const bool refresh = op == "set_display_refresh";
    const bool restore = op == "follow_host_mode";
    const bool stop_following = op == "stop_display_follow";
    if (op != "display_modes" && op != "set_display_mode" && !follow && !scale && !refresh && !restore && !stop_following)
      return reply(false, "unsupported");
    RemoteAction action{};
    action.type = restore ? ControlType::restore_display_resolution :
        scale ? ControlType::display_scale : ControlType::display_resolution;
    {
      std::lock_guard lock(session->display_resolution_mutex_);
      auto& resolution = session->display_resolution_;
      resolution.Expire(SDL_GetTicks());
      resolution.ExpireVirtual(DisplayResolutionState::Clock::now());
      const bool bound = command.contains("display_binding") && command["display_binding"] == resolution.binding &&
          command.contains("display_revision") && command["display_revision"] == resolution.revision &&
          command.contains("display_id") && command["display_id"].is_number_integer() &&
          command["display_id"] >= 0 && command["display_id"] < kMaxResolutionDisplays &&
          command.contains("display_key") && command["display_key"].is_string();
      const bool legacy_read = op == "display_modes" && !command.contains("display_id") &&
          !command.contains("display_binding") && !command.contains("display_key") &&
          !command.contains("display_revision");
      if (!bound && !legacy_read) return reply(false, "display_replaced");
      const int display_id = bound ? command["display_id"].get<int>() : session->selected_display_;
      const auto display = std::find_if(resolution.displays.begin(), resolution.displays.end(),
          [&](const auto& current) { return current.display_id == display_id; });
      if (display == resolution.displays.end() || (bound && command["display_key"] != display->display_key))
        return reply(false, "display_unavailable");
      const bool following = resolution.follow && resolution.follow->display_id == display->display_id &&
                             resolution.follow->display_key == display->display_key;
      const auto received_this_screen = [&] {
        const auto decoded = session->received_video_stats_.Get();
        return decoded.display_index == size_t(display->display_id) &&
               decoded.decoded_at >= resolution.topology_changed_at;
      };
      if (op == "display_modes") {
        Json modes = Json::array();
        for (const auto& mode : display->modes) modes.push_back({mode.width, mode.height});
        const auto restored = resolution.restored_modes.find(display_id);
        const bool failed = resolution.failed && resolution.requested.display_id == display->display_id &&
                            resolution.requested.display_key == display->display_key;
        return Json{{"ok", true}, {"modes", std::move(modes)},
            {"can_follow", !display->modes.empty() && received_this_screen()},
            {"current", {display->current.width, display->current.height}},
            {"display_binding", resolution.binding},
            {"display_revision", resolution.revision},
            {"display_id", display->display_id}, {"display_key", display->display_key},
            {"scale_percent", display->scale_percent}, {"scales", display->scales},
            {"refresh_hz", display->refresh_hz}, {"refresh_rates", display->refresh_rates},
            {"following", following},
            {"follow_local_size", following ? Json::array({resolution.follow_local_size.width,
                                      resolution.follow_local_size.height}) : Json{}},
            {"follow_error", failed ? resolution.follow_error : ""},
            {"can_restore", resolution.mode_restore_supported},
            {"following_host", restored != resolution.restored_modes.end()},
            {"pending", resolution.pending || resolution.selecting.has_value() || resolution.virtual_request.has_value()},
            {"failed", failed},
            {"failed_scale", resolution.requested.scale_percent != 0},
            {"failed_restore", resolution.requested.restore}}.dump();
      }
      if (resolution.selecting || resolution.virtual_request || resolution.pending)
        return reply(false, "display_busy");
      if (stop_following) {
        if (!following) return reply(false, "display_replaced");
        resolution.StopFollowing();
        BumpVersion();
        return reply(true);
      }
      if (restore && !resolution.mode_restore_supported) return reply(false, "unsupported");
      if (follow && (!received_this_screen() || (sync_follow && !following)))
        return reply(false, "display_replaced");
      DisplayResolution target = (scale || refresh || restore) ? display->current :
          DisplayResolution{integer("width", 32768), integer("height", 32768)};
      DisplayResolution local;
      std::optional<DisplayResolution> pixels;
      if (follow) {
        local = {integer("local_width", 32768), integer("local_height", 32768)};
        if (!ValidDisplayResolution(local)) return reply(false, "invalid_request");
        const auto match = ClosestDisplayMode(*display, local);
        if (!match) {
          if (sync_follow) {
            resolution.StopFollowing();
            BumpVersion();
          }
          return reply(false, "no_matching_display_mode");
        }
        target = display->modes[*match];
        pixels = DisplayModePixels(*display, *match);
      }
      DisplayResolutionChange change{display->display_id, display->display_key, target};
      change.restore = restore;
      if (scale && !(change.scale_percent = integer("scale_percent", 500)))
        return reply(false, "invalid_display_scale");
      if (refresh && !(change.refresh_hz = integer("refresh_hz", 1000)))
        return reply(false, "invalid_display_mode");
      if (!restore && !SupportsDisplayResolution(*display, change))
        return reply(false, scale ? "invalid_display_scale" : "invalid_display_mode");
      if (follow) {
        resolution.follow_error = "";
        resolution.follow = change;
        resolution.follow_local_size = local;
        resolution.restored_modes.erase(display_id);
      } else if (!scale && !refresh && following) {
        resolution.StopFollowing();
      }
      if (!scale && !refresh && !follow) resolution.follow_error = "";
      if (!restore && DisplayChangeApplied(*display, change)) {
        resolution.failed = false;
        BumpVersion();
        return reply(true);
      }
      if (!resolution.Begin(change, SDL_GetTicks())) return reply(false, "invalid_display_mode");
      if (follow) {
        resolution.remember_requested = false;
        resolution.requested_follow_pixels = pixels;
      }
      action.resolution_change = resolution.requested;
    }
    if (SendSessionAction(*session, action) == 0) {
      BumpVersion();
      return reply(true);
    }
    std::lock_guard lock(session->display_resolution_mutex_);
    auto& state = session->display_resolution_;
    if (state.pending && state.requested.request_id == action.resolution_change.request_id) {
      state.FailMode("");
    }
    BumpVersion();
    return reply(false, "send_failed");
  }

#if defined(_WIN32) || defined(__APPLE__)
  struct ShellViewport {
    struct Rect {
      double x, y, width, height;
      bool Contains(float px, float py) const {
        return px >= x && py >= y && px < x + width && py < y + height;
      }
    };
    explicit ShellViewport(FarlinkCoreEngine* engine) : owner(engine) {}
    std::shared_ptr<RemoteSession> Session() const {
      const auto current = session.lock();
      return owner && owner->InteractiveSessionReady(current) &&
          owner->FindRemoteSession(current->remote_id_) == current &&
          current->selected_display_ == display &&
          owner->transfers_.ShellDragSupported(current->remote_id_) ? current : nullptr;
    }
    void CancelExport() {
      ++gesture_generation;
      if (target) target->CancelExport();
      if (const auto current = session.lock(); current && gesture)
        owner->transfers_.FinishShellDrag(current->remote_id_, gesture, {}, false);
      gesture = 0;
    }
    void Clear() {
      CancelExport();
      session.reset();
      target.reset();
      if (host) {
        owner->host_file_drop_.Bind(0);
        host = false;
        owner->BumpVersion();
      }
    }
    void Detach() {
      std::lock_guard lock(mutex);
      Clear();
      owner = nullptr;
    }
    // Native import and export callbacks run on the platform window thread.
    // Shutdown invalidates ownership before destroying the window target.
    std::recursive_mutex mutex;
    FarlinkCoreEngine* owner;
    std::unique_ptr<shell_drag::DropTarget> target;
    std::weak_ptr<RemoteSession> session;
    Rect picture{}, visible{};
    int display = -1;
    uint64_t token = 0, gesture_generation = 0;
    uint32_t gesture = 0;
    bool host = false;
  };

  void ClearShellViewports() {
    std::lock_guard registrations(shell_viewports_mutex_);
    for (auto& [_, state] : shell_viewports_) state->Detach();
    shell_viewports_.clear();
  }

  static const char* ShellNoticeName(shell_drag::NoticeCode code) {
    using Code = shell_drag::NoticeCode;
    switch (code) {
      case Code::kNoHostTarget: return "no_host_target";
      case Code::kHostSourceRetained: return "host_source_retained";
      case Code::kLocalSourceRetained: return "local_source_retained";
      case Code::kBusy: return "busy";
      case Code::kTimeout: return "timeout";
      case Code::kStatusUnknown: return "status_unknown";
      case Code::kTransferFailed: return "transfer_failed";
      case Code::kTransferStarted: return "queued";
      case Code::kTransferCompleted: return "completed";
      case Code::kTransferDenied: return "denied";
    }
    return "transfer_failed";
  }

  static const char* ShellSourceName(shell_drag::SourceHit hit) {
    switch (hit) {
      case shell_drag::SourceHit::Files: return "files";
      case shell_drag::SourceHit::Pending: return "pending";
      case shell_drag::SourceHit::NoFiles: break;
    }
    return "none";
  }

  // The host's hit test of every armed press that has left its stream.
  std::vector<std::pair<std::string, shell_drag::SourceHit>> ShellExportSources() {
    std::vector<std::pair<std::string, shell_drag::SourceHit>> sources;
    std::lock_guard registrations(shell_viewports_mutex_);
    for (const auto& [_, state] : shell_viewports_) {
      std::lock_guard lock(state->mutex);
      if (!state->gesture) continue;
      if (const auto session = state->session.lock())
        sources.emplace_back(session->remote_id_,
                             transfers_.ShellExportSource(session->remote_id_, state->gesture));
    }
    return sources;
  }
#endif

  int ShellDragView(void* view, const char* command) {
#if defined(_WIN32) || defined(__APPLE__)
    using Json = nlohmann::json;
    if (!started_ || !view) return -1;
    if (!command) {
      // Native destruction can precede Flutter's asynchronous clear command.
      std::lock_guard registrations(shell_viewports_mutex_);
      auto registration = shell_viewports_.extract(view);
      if (!registration.empty()) registration.mapped()->Detach();
      return 0;
    }
    const auto request = Json::parse(command, nullptr, false);
    if (!request.is_object() || !request.contains("token") ||
        !request.at("token").is_number_unsigned()) return -2;
    const auto op = request.value("op", Json{});
    // Expiring the app lock clears the viewport under its mutex.
    if (op != "clear" && LocalClientLocked()) return -1;
    const auto token = request.at("token").get<uint64_t>();
    if (!token) return -2;
    // Home and session windows own independent targets, tokens and gestures.
    std::lock_guard registrations(shell_viewports_mutex_);
    auto entry = shell_viewports_.find(view);
    if (entry == shell_viewports_.end()) {
      if (op == "clear") return 0;
      if (op != "viewport" && op != "host_drop_target") return -1;
      entry = shell_viewports_.emplace(view, std::make_shared<ShellViewport>(this)).first;
      entry->second->token = token;
    }
    const auto state = entry->second;
    const std::weak_ptr<ShellViewport> weak = state;
    std::lock_guard lock(state->mutex);
    if (token < state->token) return -1;
    if (op == "clear") {
      if (token != state->token) return -1;
      state->Clear();
      state->owner = nullptr;
      shell_viewports_.erase(entry);
      return 0;
    }
    if (op == "host_drop_target") {
      // An inline session also takes precedence when it shares the main view.
      if (state->target && !state->host && !state->session.expired()) return -1;
      if (!CanSetHostFileTransfer() || !config_center_->HostFileTransferAllowed() ||
          !config_center_->GetFrontendPreferences().drag_drop_prompt) return -1;
      if (state->host && token == state->token) {
        host_file_drop_.Bind(token);
        return 0;
      }
      state->Clear();
      state->token = token;
      host_file_drop_.Bind(token);
      state->target = shell_drag::InstallDropTarget(view, {
          [weak, token](float, float) {
            const auto state = weak.lock();
            if (!state) return false;
            std::lock_guard lock(state->mutex);
            return state->owner && state->host && state->owner->host_file_drop_.Accepts(token);
          }, [weak, token](std::vector<std::string> paths, float, float, shell_drag::Operation operation) {
            const auto state = weak.lock();
            if (!state || operation != shell_drag::Operation::Copy) return false;
            std::lock_guard lock(state->mutex);
            if (!state->owner || !state->host) return false;
            auto& owner = *state->owner;
            std::shared_lock admission(owner.connection_status_mutex_);
            if (!owner.config_center_->HostFileTransferAllowed() ||
                !owner.host_file_drop_.Offer(token, std::move(paths), owner.incoming_sessions_.LastIssuedTicket()))
              return false;
            owner.BumpVersion();
            return true;
          }, true, [] { return false; }, false});
      state->host = static_cast<bool>(state->target);
      if (!state->host) host_file_drop_.Bind(0);
      return state->host ? 0 : -1;
    }
    if (op == "dismiss_host_drop") {
      const auto id = request.find("id");
      if (!state->host || id == request.end() || !id->is_number_unsigned()) return -2;
      host_file_drop_.Take(token, id->get<uint64_t>());
      BumpVersion();
      return 0;
    }
    if (op == "viewport") {
      const auto rect = [&](const char* key) -> std::optional<ShellViewport::Rect> {
        const auto value = request.find(key);
        if (value == request.end() || !value->is_array() || value->size() != 4 ||
            !std::all_of(value->begin(), value->end(), [](const auto& n) { return n.is_number(); }))
          return {};
        ShellViewport::Rect result{(*value)[0].get<double>(), (*value)[1].get<double>(),
                                   (*value)[2].get<double>(), (*value)[3].get<double>()};
        if (!std::isfinite(result.x) || !std::isfinite(result.y) ||
            !std::isfinite(result.width) || !std::isfinite(result.height) ||
            result.width <= 0 || result.height <= 0) return {};
        return result;
      };
      const auto picture = rect("picture"), visible = rect("visible");
      if (!picture || !visible || !request.value("remote", Json{}).is_string()) return -2;
      const auto current = FindRemoteSession(request.at("remote").get_ref<const std::string&>());
      if (!InteractiveSessionReady(current) || !transfers_.ShellDragSupported(current->remote_id_)) return -1;
      const int display = current->selected_display_;
      if (state->token != token || state->session.lock() != current ||
          state->display != display) state->Clear();
      state->token = token;
      if (!state->target) {
        state->target = shell_drag::InstallDropTarget(view, {
            [weak](float x, float y) {
              const auto state = weak.lock();
              if (!state) return false;
              std::lock_guard lock(state->mutex);
              return state->visible.Contains(x, y) && state->picture.Contains(x, y) && state->Session();
            }, [weak, token](std::vector<std::string> paths, float x, float y, shell_drag::Operation op) {
              const auto state = weak.lock();
              if (!state) return false;
              std::lock_guard lock(state->mutex);
              if (state->token != token || !state->visible.Contains(x, y) ||
                  !state->picture.Contains(x, y) ||
                  (op != shell_drag::Operation::Copy && op != shell_drag::Operation::Move)) return false;
              const auto session = state->Session();
              if (!session) return false;
              const auto& rect = state->picture;
              const bool accepted = state->owner->transfers_.DropLocalFiles(
                  session->remote_id_, paths, state->display, (x - rect.x) / rect.width,
                  (y - rect.y) / rect.height, op == shell_drag::Operation::Move);
              state->owner->BumpVersion();
              return accepted;
            }, true, [weak] {
              const auto state = weak.lock();
              if (!state) return false;
              std::lock_guard lock(state->mutex);
              return !!state->Session();
            }});
        if (!state->target) return -1;
      }
      state->picture = *picture;
      state->visible = *visible;
      state->display = display;
      state->session = current;
      return 0;
    }
    if (state->token != token || !state->target) return -1;
    if (op == "cancel") {
      state->CancelExport();
      return 0;
    }
    if (op == "export_source") {
      // Lets the UI tell a file drag from an ordinary remote drag: 0 when the
      // armed press hit files on the host, 1 while the host is still
      // resolving it, 2 when there is nothing to export.
      const auto session = state->gesture ? state->session.lock() : nullptr;
      if (!session) return 2;
      switch (transfers_.ShellExportSource(session->remote_id_, state->gesture)) {
        case shell_drag::SourceHit::Files: return 0;
        case shell_drag::SourceHit::Pending: return 1;
        case shell_drag::SourceHit::NoFiles: break;
      }
      return 2;
    }
    if (op != "arm" || !request.value("x", Json{}).is_number() ||
        !request.value("y", Json{}).is_number() ||
        !request.value("secondary", Json{}).is_boolean()) return -2;
    const float x = request.at("x").get<float>(), y = request.at("y").get<float>();
    const bool secondary = request.at("secondary").get<bool>();
    if (!(x >= 0 && x <= 1 && y >= 0 && y <= 1) || !state->Session()) return -1;
    state->CancelExport();
    const auto generation = state->gesture_generation;
    state->target->ArmExport(secondary, [weak, generation, x, y, secondary] {
      const auto state = weak.lock();
      if (!state) return;
      std::lock_guard lock(state->mutex);
      if (state->gesture_generation != generation) return;
      if (const auto session = state->Session()) {
        // The host still holds the left button down from the drag press.
        // Release it before asking the host shell to hit-test files so its
        // modal drag loop exits and FilesAt/AX sees a clean desktop.
        state->owner->SendMouse(session->remote_id_, MouseFlag::left_up,
                                x, y, 0.0f, 0.0f, 0.0f);
        state->gesture = state->owner->transfers_.BeginShellDrag(
            session->remote_id_, state->display, x, y, secondary);
      }
    }, [weak, generation, secondary](std::string destination, shell_drag::Operation op) {
      const auto state = weak.lock();
      if (!state) return;
      std::lock_guard lock(state->mutex);
      if (state->gesture_generation != generation || !state->gesture) return;
      const auto gesture = std::exchange(state->gesture, 0);
      if (const auto session = state->session.lock()) {
        const bool accepted = state->Session() &&
            (op == shell_drag::Operation::Copy || op == shell_drag::Operation::Move);
        state->owner->transfers_.FinishShellDrag(session->remote_id_, gesture,
            accepted ? destination : std::string{}, accepted && secondary && op == shell_drag::Operation::Move);
      }
    });
    return 0;
#else
    return -1;
#endif
  }

  std::string FileTransferCommand(const std::string& remote_id,
                                  const std::string& command_json) {
    using Json = nlohmann::json;
    const auto failure = [](const char* error) {
      return Json{{"ok", false}, {"error", error}}.dump();
    };
    if (LocalClientLocked()) return failure("app_locked");
    if (command_json.size() > 65536) return failure("invalid_request");
    auto command = Json::parse(command_json, nullptr, false);
    if (!command.is_object() || !command.contains("op") ||
        !command["op"].is_string()) return failure("invalid_request");
    const auto op = command["op"].get<std::string>();
    const auto session = FindRemoteSession(remote_id);
    if (op == "host_send" || op == "host_drop_send") {
      const auto ticket = command.find("ticket");
      if (ticket == command.end() || !ticket->is_number_unsigned() || !ticket->get<uint64_t>())
        return failure("invalid_request");
      const auto authorized_ticket = CanSetHostFileTransfer() && !session
          ? HostFileTransferTicket(remote_id) : 0;
      if (!authorized_ticket) return failure("host_file_transfer_disabled");
      if (authorized_ticket != ticket->get<uint64_t>()) return failure("session_not_allowed");
#if defined(_WIN32) || defined(__APPLE__)
      if (op == "host_drop_send") {
        const auto id = command.find("id"), token = command.find("token");
        if (id == command.end() || !id->is_number_unsigned() || token == command.end() ||
            !token->is_number_unsigned() || !config_center_->GetFrontendPreferences().drag_drop_prompt)
          return failure("drop_expired");
        auto offered = host_file_drop_.Take(token->get<uint64_t>(), id->get<uint64_t>(), authorized_ticket);
        if (offered.empty()) return failure("drop_expired");
        command["paths"] = std::move(offered);
        BumpVersion();
      }
#else
      if (op == "host_drop_send") return failure("drop_expired");
#endif
      const auto paths = command.find("paths");
      if (paths == command.end() || !paths->is_array() || paths->empty() || paths->size() > 256)
        return failure("invalid_request");
      for (const auto& path : *paths) {
        if (!path.is_string()) return failure("invalid_request");
        const auto& value = path.get_ref<const std::string&>();
        if (value.empty() || value.size() > 4096 || value.find('\0') != std::string::npos)
          return failure("invalid_request");
        std::error_code error;
        const auto local = PathFromUtf8(value);
        if (!local.is_absolute() || !std::filesystem::is_regular_file(std::filesystem::symlink_status(local, error)))
          return failure("file_unreadable");
      }
      for (const auto& path : *paths)
        if (!transfers_.ProcessSelectedFile(path.get_ref<const std::string&>(), {}, file_label_,
                                            remote_id, 0, authorized_ticket))
          return failure("session_not_allowed");
      return Json{{"ok", true}}.dump();
    }
    if (op == "poll") {
      const bool authorized = FileTransferGranted(remote_id, session);
      Json result{{"ok", true}, {"connected", InteractiveSessionReady(session)},
                  {"authorized", authorized},
                  {"browser_supported", transfers_.BrowserSupported(remote_id)},
                  {"pause_supported", transfers_.PauseSupported(remote_id)},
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
        const auto u8_path = info.file_path.u8string();
        result["tasks"].push_back({{"id", info.file_id}, {"name", info.file_name},
            {"local_path", std::string(u8_path.begin(), u8_path.end())},
            {"size", info.file_size}, {"transferred", info.sent_bytes},
            {"rate_bps", info.paused ? 0u : info.rate_bps}, {"receiving", info.receiving},
            {"paused", info.paused},
            {"status", status}});
      }
      if (authorized) {
        for (auto& event : transfers_.browser().TakeEvents(remote_id, session->agent_browser_request_))
          result["events"].push_back({{"id", event.id}, {"result", std::move(event.result)}});
      }
      return result.dump(-1, ' ', false, Json::error_handler_t::replace);
    }
    if (!InteractiveSessionReady(session)) {
      // The ICE status changes before the Connected callback publishes
      // admission. Never retry a real denial, a closing peer or a watch session.
      if (op == "open" && session && !session->closing_ && !session->watch_only_ &&
          !session->view_only_locked_ && !session->connection_established_ &&
          session->connection_status_ == MiniRtcConnectionConnected)
        return failure("session_pending");
      return failure("session_not_allowed");
    }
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
    if (op == "thumbnails") {
      const auto paths = command.find("paths"), size = command.find("size");
      if (!command.contains("local") || !command["local"].is_boolean() ||
          paths == command.end() || !paths->is_array() ||
          (size != command.end() && !size->is_number_integer()) ||
          !std::all_of(paths->begin(), paths->end(), [](const auto& path) { return path.is_string(); }))
        return failure("invalid_request");
      const bool local = command["local"].get<bool>();
      if (!local && !transfers_.BrowserSupported(remote_id)) return failure("browser_unsupported");
      // The browser validates the batch and its edge length, and reports all
      // thumbnails as one event.
      const int edge = size == command.end() ? 96
          : static_cast<int>(std::clamp<int64_t>(size->get<int64_t>(), 0, 4096));
      const auto id = transfers_.RequestThumbnails(remote_id,
          paths->get<std::vector<std::string>>(), edge, local);
      return Json{{"ok", true}, {"id", id}}.dump();
    }
    if (op == "mkdir") {
      if (!text("path") || !text("name") || !command.contains("local") ||
          !command["local"].is_boolean()) return failure("invalid_request");
      const bool local = command["local"].get<bool>();
      if (!local && !transfers_.BrowserSupported(remote_id)) return failure("browser_unsupported");
      const auto id = transfers_.browser().MakeDirectory(
          remote_id, command["path"].get<std::string>(),
          command["name"].get<std::string>(), local);
      return Json{{"ok", true}, {"id", id}}.dump();
    }
    if (op == "cancel_list" || op == "cancel" || op == "pause" || op == "resume") {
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
        if (op == "cancel") {
          if (!transfers_.CancelBrowserTransfer(remote_id, file_id))
            return failure("already_finished");
        } else if (!transfers_.PauseBrowserTransfer(remote_id, file_id, op == "pause"))
          return failure("pause_unavailable");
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
    if (action_flag < MouseFlag::move || action_flag > MouseFlag::forward_up) return;
    if (action_flag == MouseFlag::move_relative) {
      SendRelativeMouse(remote_id, dx, dy);
      return;
    }
    const auto session = PrepareInputTarget(remote_id);
    if (!session) return;
    if (action_flag == MouseFlag::move) relative_input_binding_ = 0;
    RemoteAction action{};
    action.type = ControlType::mouse;
    action.m = {};
    action.m.flag = static_cast<MouseFlag>(action_flag);
    action.m.x = norm_x;
    action.m.y = norm_y;
    action.m.s = static_cast<int>(wheel_y);
    // Buttons and scroll must stay at the host's current pointer during
    // mouse-look. Binary clicks then also carry the latest motion counters.
    if (action.m.flag != MouseFlag::move && session->supports_relative_mouse_ &&
        (capture_binding_ == session->media_binding_.load()
             ? pointer_captured_
             : CursorHiddenByHost(SessionCursorFor(*session).state))) {
      BeginRelativeInput(*session);
      action.m.position = MousePosition::current;
    }
    SendRemoteInput(action, wheel_y);
  }

  void SendRelativeMouse(const std::string& remote_id, double dx, double dy) {
    if (!std::isfinite(dx) || !std::isfinite(dy) || (dx == 0 && dy == 0)) return;
    const auto session = PrepareInputTarget(remote_id, /*relative=*/true);
    if (!session) return;
    const auto extent = RelativeMouseExtent(*session);
    BeginRelativeInput(*session);
    constexpr double kMaxDelta = 32767.0;  // Same bound as both injectors.
    RemoteAction action{};
    action.type = ControlType::mouse;
    action.m = {};
    action.m.flag = MouseFlag::move_relative;
    action.m.dx = static_cast<float>(std::clamp(dx, -kMaxDelta, kMaxDelta) / extent.width);
    action.m.dy = static_cast<float>(std::clamp(dy, -kMaxDelta, kMaxDelta) / extent.height);
    SendRemoteInput(action);
  }

  void SendKey(const std::string& remote_id, int key_code, bool is_down) {
    if (key_code <= 0 || key_code > 0xfe) return;
    if (is_down ? !PrepareInputTarget(remote_id)
                : controlled_remote_id_ != remote_id || !CurrentInputTargetReady()) return;
    keyboard_.SendKeyCommand(key_code, is_down);
  }

  void OpenPermissionSettings(int kind) {
    if (LocalClientLocked()) return;
#ifdef __APPLE__
    RefreshMacPermissionStatus(true);
    if (kind == 0) {
      if (mac_screen_recording_permission_granted_) {
        BumpVersion();
        return;
      }
      OpenScreenRecordingPreferences();
    } else if (kind == 1) {
      if (mac_accessibility_permission_granted_) {
        BumpVersion();
        return;
      }
      OpenAccessibilityPreferences();
    }
    RefreshMacPermissionStatus(true);
    BumpVersion();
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
      if (account_session_ || account_totp_required_) return false;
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

#if defined(__APPLE__) || defined(_WIN32)
  // Resolve before taking the account lock. A restored display (request 0)
  // cannot complete a new invitation from the same mobile device.
  std::map<std::string, std::string> ActiveDisplayOwners() {
    std::map<std::string, std::string> owners;
    for (const auto& lease : session_virtual_leases_) {
      if (lease.releasing || lease.detached || lease.pending || lease.key.empty() ||
          !lease.owner.command.request_id || !SessionVirtualControllerActive(lease.owner)) continue;
      if (const auto verified = VerifiedController(lease.owner.remote_id))
        owners.emplace(lease.owner.remote_id, verified->public_key);
    }
    return owners;
  }

  int InviteDisplay(const std::string& target) {
    using namespace mobile_controller;
    // Only the interactive owner of the signaling identity can invite. On
    // Windows AttachSharedGui claims it from the unattended service.
    if (!started_ || stopping_ || unattended_host_ || managed_host_frontend_ ||
        !peer_ || !signal_connected_ || !display_invite::ValidId(target) ||
        target == client_id_ || !display_invite::ValidId(client_id_)) return -1;
    if (!IncomingAssistanceAllowed() || !AllowAccountTrust()) return -4;
#ifdef __APPLE__
    if (!mac_screen_recording_permission_granted_) return -5;
#else
    if (!devices_.SessionVirtualSupported() || devices_.SuperScreenOwnsTopology() ||
        !IsCurrentSessionUserDesktopActive() ||
        privacy_.Requested() || privacy_.Engaged() || config_center_->IsEnablePrivacyScreen()) return -8;
    // Windows appends its reserved streams after the original outputs.
    // The mobile display command only addresses slots 0 through 7.
    constexpr size_t kMobileDisplaySlots = 8;
    const auto first_slot = devices_.HostVideoStreamCount() - devices_.SessionVirtualLimit();
    if (first_slot + session_virtual_leases_.size() >= kMobileDisplaySlots) return -6;
#endif
    if (devices_.SessionVirtualSupported() &&
        session_virtual_leases_.size() >= devices_.SessionVirtualLimit()) return -6;
    const auto now = std::chrono::steady_clock::now();
    nlohmann::json invite;
    std::string nonce;
    try {
      const auto presence = device_presence_cache_.GetOnline(target);
      const auto owners = ActiveDisplayOwners();
      std::lock_guard lock(account_state_mutex_);
      if (!account_session_ || !account_session_->IsSignedIn() ||
          account_session_->bound_device_id != client_id_ || !AllowAccountTrust() ||
          !HasAccountBinding(*account_session_, trusted_devices_->PublicKey())) return -4;
      const auto& devices = account_session_->devices;
      const auto it = std::find_if(devices.begin(), devices.end(), [&](const auto& d) {
        return d.device_id == target && (d.platform == "ios" || d.platform == "android");
      });
      if (it == devices.end() || !presence.value_or(it->online)) return -1;
      if (!it->auto_trust_enabled || !trusted_devices_->Contains(it->public_key, true)) return -4;
      if (std::any_of(owners.begin(), owners.end(),
                      [&](const auto& entry) { return entry.second == it->public_key; })) return -7;
      if (const auto old = display_invitations_.find(target); old != display_invitations_.end() &&
          old->second.generation == account_session_generation_ && now < old->second.deadline) return -7;
      nonce = TrustedDevices::Nonce();
      invite = {{"type", "display_invite"}, {"from", std::string(client_id_)}, {"to", target},
                {"from_key", trusted_devices_->PublicKey()}, {"to_key", it->public_key},
                {"time", DisplayInviteNow()}, {"nonce", nonce}};
      invite["signature"] = trusted_devices_->Sign(DisplayInviteTranscript(invite));
      display_invitations_[target] = {nonce, it->public_key, account_session_generation_,
                                      now + std::chrono::seconds(45), {}};
    } catch (...) { return -1; }
    if (GetServerCapabilities().display_invite_v1) {
      const auto raw = invite.dump();
      if (PeerSendSignalMessage(peer_, raw.data(), raw.size()) != 0) {
        std::lock_guard lock(account_state_mutex_);
        display_invitations_.erase(target);
        return -1;
      }
    } else {
      // Compatibility with self-hosted versions predating addressed invites.
      QueueDeviceAction([this, target, nonce, invite = std::move(invite)] {
        const bool ok = AccountRuntime(*this).PostDisplayInvite(invite);
        std::lock_guard lock(account_state_mutex_);
        const auto it = display_invitations_.find(target);
        if (it != display_invitations_.end() && it->second.nonce == nonce)
          it->second.status = ok ? "sent" : "unavailable";
        return nlohmann::json{{"op", "display_delivery"}, {"ok", ok}};
      });
    }
    BumpVersion();
    return 0;
  }

  // A successful signal write is not a connected screen. Match the actual
  // bound display lease to the admitted, verified mobile device instead.
  void AppendDisplayState(nlohmann::json& root) {
    const auto owners = ActiveDisplayOwners();
    std::lock_guard lock(account_state_mutex_);
    if (!account_session_ || !account_session_->IsSignedIn()) {
      display_invitations_.clear();
      return;
    }
    const auto& devices = account_session_->devices;
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(display_invitations_, [&](const auto& item) {
      const auto& request = item.second;
      if (request.generation != account_session_generation_) return true;
      if ((request.status.empty() || request.status == "sent") && now < request.deadline) return false;
      device_action_results_.push_back({{"op", "wireless_display"}, {"device_id", item.first}, {"ok", false},
          {"error", now >= request.deadline ? "timeout" : request.status}});
      return true;
    });
    for (auto& row : root["incoming_sessions"]) {
      const auto owner = owners.find(row.at("remote_id").get_ref<const std::string&>());
      if (owner == owners.end()) continue;
      for (const auto& d : devices) {
        if (d.public_key != owner->second || d.public_key.empty() ||
            (d.platform != "android" && d.platform != "ios")) continue;
        row["display_device_id"] = d.device_id;
        const auto pending = display_invitations_.find(d.device_id);
        if (pending != display_invitations_.end() && pending->second.target_key == d.public_key) {
          device_action_results_.push_back({{"op", "wireless_display"}, {"device_id", d.device_id}, {"ok", true}});
          display_invitations_.erase(pending);
        }
        break;
      }
    }
    for (auto& d : root["account"]["devices"]) {
      if (display_invitations_.contains(d.at("device_id").get_ref<const std::string&>()))
        d["display_invite_pending"] = true;
    }
  }
#endif

  int UpdateSettingsJson(const std::string& patch_str) {
    if (LocalClientLocked()) return -3;
    if (!config_center_) return -1;
    auto j = nlohmann::json::parse(patch_str, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return -2;
#if defined(__APPLE__) || defined(_WIN32)
    if (const auto field = j.find("wireless_display"); field != j.end()) {
      if (j.size() != 1 || !field->is_string()) return -2;
      return InviteDisplay(field->get<std::string>());
    }
#endif
    if (const auto policy = j.find("control_policy"); policy != j.end()) {
      if (j.size() != 1 || !started_ || !CanConfigureSameAccountControl()) return -1;
      if (!StartControlPolicyUpdate(AccountControlPolicy::Parse(*policy))) return -1;
      BumpVersion();
      return 0;
    }
#ifdef _WIN32
    if (const auto unmute = j.find("unmute_cable_input"); unmute != j.end()) {
      if (!started_ || j.size() != 1 || !unmute->is_boolean() || !unmute->get<bool>() ||
          !UnmuteCableInputFromSettings()) return -1;
      BumpVersion();
      return 0;
    }
#endif
    const auto old_proxy = j.contains("network_proxy") ? std::optional(config_center_->GetNetworkProxy()) : std::nullopt;
    if (auto rc = core_detail::UpdateLocalPreferences(j, *config_center_, local_preferences_,
            started_ && !unattended_host_, !managed_host_frontend_ &&
            devices_.SystemSleepProtection() != CaptureSleepProtection::unsupported)) {
      if (*rc == 0) {
        if (old_proxy && !managed_host_frontend_ && !(*old_proxy == config_center_->GetNetworkProxy())) {
#ifdef _WIN32
          if (shared_identity_ && !unattended_host_ &&
              old_proxy->BypassTunnels() != config_center_->GetNetworkProxy().BypassTunnels() &&
              !PublishSharedIdentity(true)) {
            if (config_center_->SetNetworkProxy(*old_proxy) != 0)
              LOG_ERROR("Could not roll back the local proxy setting");
            return -1;
          }
#endif
          if (HasActiveSession()) {
            proxy_rebuild_deferred_ = true;
          } else {
            CloseConnectionPeer();
            signal_rebuild_pending_ = true;
          }
        }
        // Only a successfully launched, verified installer may put viewers
        // into update recovery. Checking/downloading must leave input alone.
        if (j.contains("install_update")) {
          const auto notice = updates::BuildHostRestartingMessage();
          for (const auto& id : ConnectedControllers(Demand::video)) {
            if (SendControllerData(id, notice.data(), notice.size(), control_data_label_.c_str()) != 0)
              LOG_WARN("Could not send the pending update notice to a controller");
          }
        }
        if (j.contains("capture_prevent_sleep")) devices_.ApplyCaptureSleepPreference(j["capture_prevent_sleep"].get<bool>());
        BumpVersion();
      }
      return *rc;
    }

    if (const auto field = j.find("bind_signaling_server"); field != j.end())
      return j.size() == 1 ? BindSignalingServer(*field) : -2;

    if (const auto field = j.find("host_file_transfer_allowed"); field != j.end()) {
      if (j.size() != 1 || !field->is_boolean()) return -2;
      if (!CanSetHostFileTransfer() || SetHostFileTransferAllowed(field->get<bool>()) != 0)
        return -1;
#if defined(_WIN32) || defined(__APPLE__)
      if (!field->get<bool>()) host_file_drop_.Bind(0);
#endif
      BumpVersion();
      return 0;
    }

    if (const auto field = j.find("foreground_shortcuts"); field != j.end()) {
      if (j.size() != 1) return -2;
      if (!started_ || unattended_host_) return -1;
      const int result = config_center_->SetForegroundShortcuts(*field);
      if (result == 0) BumpVersion();
      return result;
    }

    if (const auto field = j.find("ctrl_command_swap"); field != j.end()) {
      if (j.size() != 1 || !field->is_object() || field->size() != 2 ||
          !field->contains("remote_id") || !(*field)["remote_id"].is_string() ||
          !field->contains("enabled") || !(*field)["enabled"].is_boolean()) return -2;
      const auto session = FindRemoteSession((*field)["remote_id"].get_ref<const std::string&>());
      if (!InteractiveSessionReady(session) || session->device_preference_key_.empty() ||
          !CrossPlatformKeyboardSupported(LocalHostPlatform(), session->remote_platform_atomic_.load())) return -1;
      const int result = config_center_->SetCtrlCommandSwapEnabled(
          session->device_preference_key_, (*field)["enabled"].get<bool>());
      if (result == 0) BumpVersion();
      return result;
    }

    if (const auto field = j.find("allow_same_account_control"); field != j.end()) {
      if (j.size() != 1 || !field->is_boolean()) return -2;
      if (!started_ || !CanConfigureSameAccountControl()) return -1;
      if (config_center_->SetAllowSameAccountControl(field->get<bool>()) != 0) return -1;
      TickControllerTrust();
      BumpVersion();
      return 0;
    }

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
      if (j.size() != 1 || !field->is_boolean()) return -2;
      if (!started_ || managed_host_frontend_ || unattended_host_ ||
          config_center_->SetRemoteAssistAllowed(field->get<bool>()) != 0) return -1;
      ApplyIncomingAssistancePolicy();
      SetMicrophonePlaybackAllowed(IncomingAssistanceAllowed());
      BumpVersion();
      return 0;
    }
    if (const auto field = j.find("confirm_incoming_connections"); field != j.end()) {
      if (j.size() != 1 || !field->is_boolean()) return -2;
      if (!started_ || managed_host_frontend_ || unattended_host_ ||
          config_center_->SetConfirmIncomingConnections(field->get<bool>()) != 0) return -1;
      SyncIncomingAdmissionPolicy();
      TickControllerTrust();
      BumpVersion();
      return 0;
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
      AccountEndpointChanged();
      enable_self_hosted_ = enabled;
      CloseConnectionPeer();
      signal_rebuild_pending_ = true;
    }
    if (j.contains("remote_preview_source") || j.contains("save_remote_previews")) {
      if ((j.contains("remote_preview_source") && !j["remote_preview_source"].is_string()) ||
          (j.contains("save_remote_previews") && !j["save_remote_previews"].is_boolean())) return -2;
      const auto previous_preview_mode = config_center_->GetRemotePreviewMode();
      const int rc = config_center_->SetRemotePreviewSettings(
          j.value("save_remote_previews", config_center_->IsSaveRemotePreviews()),
          j.value("remote_preview_source", std::string(config_center_->GetRemotePreviewSource())));
      if (rc != 0) return rc;
      const auto mode = config_center_->GetRemotePreviewMode();
      if (mode != previous_preview_mode || mode == RemotePreviewMode::Disabled) {
        // A reload may be deferred while an earlier connection is closing.
        // Never publish paths from the previous mode in the meantime.
        for (auto& [_, recent] : recent_connections_) recent.image_path.clear();
        reload_recent_connections_ = true;
      }
      const int result = thumbnail_ ? thumbnail_->SetPreviewMode(mode) : 0;
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [_, session] : remote_sessions_) {
        if (!session || session->closing_) continue;
        std::lock_guard frame_lock(session->video_frame_mutex_);
        if (mode != RemotePreviewMode::Screenshot) {
          session->thumbnail_frame_.reset();
          session->thumbnail_snapshot_ = {};
          session->thumbnail_width_ = session->thumbnail_height_ = 0;
          session->background_snapshot_time_ = {};
        }
        if (mode == RemotePreviewMode::Disabled) {
          session->wallpaper_preview_.reset();
          session->wallpaper_assembler_.Reset();
        } else if (mode == RemotePreviewMode::Wallpaper && session->wallpaper_preview_) {
          session->recent_connection_dirty_ = true;
        }
      }
      if (result != 0) return -1;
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
    if (const auto refresh = j.find("refresh_permissions");
        refresh != j.end() && refresh->is_boolean() && refresh->get<bool>()) {
#ifdef __APPLE__
      RefreshMacPermissionStatus(true);
#endif
    }
    if (const auto dismiss = j.find("dismiss_permission_guide");
        dismiss != j.end() && dismiss->is_boolean()) {
#ifdef __APPLE__
      mac_permission_dialog_dismissed_ = dismiss->get<bool>();
      config_center_->SetMacPermissionPromptDismissed(mac_permission_dialog_dismissed_);
#endif
    }
    if (const auto prefs = j.find("device_preferences");
        prefs != j.end() && prefs->is_object()) {
      if (!prefs->contains("device_id") || !(*prefs)["device_id"].is_string()) return -2;
      const auto device_id = (*prefs)["device_id"].get<std::string>();
      const bool is_lan = prefs->value("lan", false);
      const auto lan_device_id = prefs->value("lan_device_id", std::string{});
      const auto key = DevicePreferenceKey(device_id, is_lan, lan_device_id);
      if (key.empty()) return -2;
      if (prefs->contains("connection_mode") && (*prefs)["connection_mode"].is_string()) {
        if (config_center_->SetDeviceConnectionMode(
                key, (*prefs)["connection_mode"].get<std::string>()) != 0) return -2;
      }
      if (prefs->contains("lan_address") && (*prefs)["lan_address"].is_string()) {
        if (config_center_->SetDevicePreferredLanAddress(
                key, (*prefs)["lan_address"].get<std::string>()) != 0) return -2;
      }
      if (prefs->contains("lan_port") && (*prefs)["lan_port"].is_number_integer()) {
        if (config_center_->SetDevicePreferredLanPort(
                key, (*prefs)["lan_port"].get<int>()) != 0) return -2;
      }
      if (prefs->contains("quality_preset") && (*prefs)["quality_preset"].is_number_integer()) {
        if (config_center_->SetVideoQualityPreset(
                key, (*prefs)["quality_preset"].get<int>()) != 0) return -2;
      }
      if (prefs->contains("target_fps") && (*prefs)["target_fps"].is_number_integer()) {
        if (config_center_->SetDeviceVideoFrameRatePreference(
                key, (*prefs)["target_fps"].get<int>()) != 0) return -2;
      }
    }
    if (const auto ql = j.find("device_quick_launch");
        ql != j.end() && ql->is_object()) {
      const auto device_id = ql->value("device_id", std::string{});
      const auto ql_json = ql->value("quick_launch_json", std::string{});
      if (!device_id.empty()) {
        // Dispatch off the Flutter UI thread: AccountRuntime::Perform waits on
        // account_busy_ and performs a blocking HTTPS PUT (08-03).
        PushAccountTask(std::async(
            std::launch::async,
            [this, device_id, ql_json]() {
              std::string err;
              AccountRuntime(*this).UpdateDeviceQuickLaunch(device_id, ql_json, &err);
            }));
      }
    }
    BumpVersion();
    return 0;
  }

  std::string BuildSnapshotJson() {
    UiWorkTiming timing("snapshot");
    const bool locked = LocalClientLocked();
    nlohmann::json root;
    root["abi_version"] = FARLINK_CORE_ABI_VERSION;
    if (!locked) root["can_bind_signaling_server"] = true;
    root["state_version"] = StateVersion();
    if (started_ && !unattended_host_) root["app_lock"] = app_lock_.Snapshot();
    if (locked) {
      AppendIncomingSessions(root, true);
      return root.dump();
    }

    // Local device info
    std::string active_id = client_id_;
    std::string active_pw;
    const std::string id_with_pw = settings_.ActiveIdentity();
    if (const auto at = id_with_pw.find('@'); at != std::string::npos) {
      if (active_id.empty()) active_id = id_with_pw.substr(0, at);
      active_pw = id_with_pw.substr(at + 1);
    }

    nlohmann::json local;
    bool pw_pending = false;
    std::string pw_error;
    {
      std::lock_guard lock(password_change_mutex_);
      pw_pending = password_change_pending_ || credential_recovery_in_progress_;
      pw_error = last_password_change_error_;
    }
    local["device_id"] = active_id;
    local["host_name"] = GetHostName();
    local["password"] = active_pw;
    local["password_change_pending"] = pw_pending;
    local["password_change_error"] = pw_error;
    local["platform"] = LocalPlatformLabel();
    local["version"] = app_version_;
    if (started_ && !managed_host_frontend_ && !unattended_host_)
      local["allow_remote_assist"] = IncomingAssistanceAllowed();
    if (started_ && !managed_host_frontend_ && !unattended_host_)
      local["confirm_incoming_connections"] = config_center_->ConfirmIncomingConnections();
    local["incoming_confirmation_ui"] = incoming_confirmation_ui_.load();
    local["signal_connected"] = signal_connected_.load(std::memory_order_relaxed);
    local["signal_status"] = SignalStatusName(signal_status_);
    local["signal_tls_error"] = signal_status_ == MiniRtcSignalStatus::MiniRtcSignalTlsCertError;
    local["signal_status_text"] = signal_status_ == MiniRtcSignalStatus::MiniRtcSignalTlsCertError
        ? "tls_cert_error" : signal_status_str_;
    local["server_ca_cert_path"] = config_center_ ? config_center_->GetSignalServerCaCertPath() : "";
    local["trusted_server_cert_fingerprint"] = TrustedServerCertFingerprint();
    local["trusted_server_cert_managed"] = IsTrustedServerCertManaged();
    local["self_hosted"] = enable_self_hosted_;
    local["server_host"] =
        config_center_ ? config_center_->GetSignalServerHost() : "";
    local["server_port"] =
        config_center_ ? config_center_->GetSignalServerPort() : 0;
    local["trusted_devices_only"] =
        config_center_ ? config_center_->IsTrustedDevicesOnly() : false;
    if (started_ && CanConfigureSameAccountControl()) {
      local["allow_same_account_control"] = config_center_->AllowSameAccountControl();
      local["same_account_control_effective"] = IncomingAssistanceAllowed() && AllowAccountTrust();
    }
    local["save_remote_previews"] = !config_center_ || config_center_->IsSaveRemotePreviews();
    local["remote_preview_source"] = config_center_ ? config_center_->GetRemotePreviewSource() : "wallpaper";
    if (started_ && !unattended_host_ && !managed_host_frontend_) {
      local["microphone_playback_allowed"] = microphone_playback_allowed_.load();
#ifdef _WIN32
      if (const auto* warning = CableWarning()) local["microphone_cable_warning"] = warning;
#endif
    }
    if (started_ && !unattended_host_) {
      auto& preferences = local["preferences"];
      local_preferences_.Append(*config_center_, preferences);
#if defined(_WIN32) || defined(__APPLE__)
      if (!LocalClientLocked()) host_file_drop_.Append(preferences);
#endif
      const char* route = "pending";
      if (managed_host_frontend_) route = "managed";
      else if (proxy_rebuild_deferred_) route = "deferred";
      else if (!signal_rebuild_pending_ && peer_) {
        if (signal_proxy_mode_ == MiniRtcProxyUnavailable) route = "unavailable";
        else if (signal_connected_) {
          route = signal_proxy_mode_ == MiniRtcProxyHttp ? "http" :
              signal_proxy_mode_ == MiniRtcProxySocks5 ? "socks5" : "direct";
        } else if (signal_status_ == MiniRtcSignalFailed) route = "failed";
      }
      preferences["signal_proxy_status"] = route;
      if (!managed_host_frontend_ && devices_.SystemSleepProtection() != CaptureSleepProtection::unsupported)
        preferences["capture_prevent_sleep"] = config_center_->GetFrontendPreferences().capture_prevent_sleep;
    }
    if (started_ && !unattended_host_) {
      local["foreground_shortcuts"] = config_center_->GetForegroundShortcuts();
    }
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
    if (CanSetHostFileTransfer())
      local["host_file_transfer_allowed"] = config_center_->HostFileTransferAllowed();
    local["file_transfer_save_path"] = config_center_ ? config_center_->GetFileTransferSavePath() : "";
    if (CanSetLanWakeMacSharing()) {
      local["share_lan_wake_mac"] = config_center_->ShareLanWakeMac();
    }
    const bool lan_available = LanAvailable();
    std::string lan_address;
    int lan_port = 52888;
    if (lan_available) {
      lan_address = lan_->identity().settings().value("address", "");
      const auto& available_interfaces = lan_->interfaces();
      if (lan_address.empty() && !available_interfaces.empty()) {
        lan_address = available_interfaces.front().address;
      } else if (!lan_address.empty() && !available_interfaces.empty()) {
        const bool found = std::any_of(
            available_interfaces.begin(), available_interfaces.end(),
            [&](const auto& iface) { return iface.address == lan_address; });
        if (!found) lan_address = available_interfaces.front().address;
      }
      const unsigned resolved_port = lan_->PortFor(lan_address);
      lan_port = resolved_port > 0
                     ? static_cast<int>(resolved_port)
                     : lan_->identity().settings().value("port", 52888);
    }
    local["lan_available"] = lan_available;
    local["lan_listening"] = lan_available ? lan_->listening() : false;
    local["lan_address"] = lan_address;
    local["lan_port"] = lan_port;
    local["lan_password"] = lan_available ? lan_->access_password() : "";
    local["lan_password_pending"] = lan_available ? lan_->password_pending() : false;
    if (started_ && !managed_host_frontend_ && !unattended_host_) {
      local["capture_sleep_protection"] =
          CaptureSleepProtectionCode(devices_.SystemSleepProtection());
    }
    local["fingerprint"] = trusted_devices_ ? trusted_devices_->Fingerprint() : "";
    {
      auto info = nlohmann::json::parse(GetLocalDeviceInfoJson(), nullptr, false);
      if (!info.is_object()) info = nlohmann::json::object();
      if (!app_version_.empty()) info["app_version"] = app_version_;
      if (!lan_address.empty()) info["lan_ip"] = lan_address;
      local["device_info_json"] = info.dump();
    }
    root["local"] = std::move(local);

    // Permissions
    nlohmann::json perms;
    perms["platform"] = LocalPlatformLabel();
#ifdef __APPLE__
    perms["screen_recording"] = mac_screen_recording_permission_granted_;
    perms["accessibility"] = mac_accessibility_permission_granted_;
    perms["requires_permission_guide"] =
        (!mac_screen_recording_permission_granted_ ||
         !mac_accessibility_permission_granted_) &&
        !mac_permission_dialog_dismissed_;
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
    acct["error_code"] = AccountErrorCode();
    acct["tls_error"] = AccountTlsError();
    const auto account_endpoint = CurrentAccountEndpoint();
    acct["server_host"] = account_endpoint.host;
    acct["server_port"] = account_endpoint.port;
    acct["totp_required"] = AccountTotpRequired();
    const auto router = AccountRuntime(*this).Snapshot();
    acct["router_online"] = router.router_online;
    acct["online_router_count"] = router.online_router_count;
    acct["control_policy"] = ControlPolicy().ToJson();
    nlohmann::json acct_devices = nlohmann::json::array();
    const bool signal_up = signal_connected_.load(std::memory_order_relaxed);
    for (const auto& d : AccountSyncedDevices()) {
      const auto live = device_presence_cache_.GetOnline(d.device_id);
      const auto pref_key = DevicePreferenceKey(d.device_id, false, "");
      acct_devices.push_back({
          {"device_id", d.device_id},
          {"name", d.DisplayName()},
          {"alias", d.alias},
          {"wake_mac", d.wake_mac},
          {"platform", d.platform},
          {"public_key", d.public_key},
          {"online", live.has_value() ? *live : (signal_up ? d.online : false)},
          {"presence_known", live.has_value()},
          {"last_seen", d.last_seen},
          {"preferred_connection_mode",
           config_center_ ? config_center_->GetDeviceConnectionMode(pref_key) : "auto"},
          {"preferred_lan_address",
           config_center_ ? config_center_->GetDevicePreferredLanAddress(pref_key) : ""},
          {"preferred_lan_port",
           config_center_ ? config_center_->GetDevicePreferredLanPort(pref_key) : 52888},
          {"preferred_quality_preset",
           config_center_ ? config_center_->GetVideoQualityPreset(pref_key) : 0},
          {"preferred_fps",
           config_center_ ? config_center_->GetDeviceVideoFrameRatePreference(pref_key) : 60},
          {"quick_launch_json", d.quick_launch_json},
          {"device_info_json", d.device_info_json},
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
      const auto presence = is_lan
          ? (LanAvailable()
                 ? lan_->RecentPresence(rec.remote_id, std::chrono::steady_clock::now())
                 : std::nullopt)
          : device_presence_cache_.GetOnline(rec.remote_id);
      const auto pref_key =
          DevicePreferenceKey(rec.remote_id, is_lan, rec.lan.device_id);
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
          {"thumbnail_version", [&] {
            std::error_code ec;
            if (rec.image_path.empty() || !std::filesystem::is_regular_file(rec.image_path, ec)) {
              return std::string{};
            }
            const auto sz = std::filesystem::file_size(rec.image_path, ec);
            const auto mt = std::filesystem::last_write_time(rec.image_path, ec);
            if (ec) return std::string{};
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                mt.time_since_epoch()).count();
            return std::to_string(static_cast<int64_t>(ms)) + ":" +
                   std::to_string(static_cast<uint64_t>(sz));
          }()},
          {"preferred_connection_mode",
           config_center_ ? config_center_->GetDeviceConnectionMode(pref_key) : "auto"},
          {"preferred_lan_address",
           config_center_ ? config_center_->GetDevicePreferredLanAddress(pref_key) : ""},
          {"preferred_lan_port",
           config_center_ ? config_center_->GetDevicePreferredLanPort(pref_key) : 52888},
          {"preferred_quality_preset",
           config_center_ ? config_center_->GetVideoQualityPreset(pref_key) : 0},
          {"preferred_fps",
           config_center_ ? config_center_->GetDeviceVideoFrameRatePreference(pref_key) : 60},
      });
    }
    root["devices"] = std::move(devices_arr);

    AppendIncomingSessions(root, false);
    AppendControlEvents(root);
#if defined(__APPLE__) || defined(_WIN32)
    AppendDisplayState(root);
#endif
    {
      std::lock_guard lock(account_state_mutex_);
      if (!device_action_results_.empty()) root["device_action_results"].swap(device_action_results_);
    }
    auto& incoming = root["incoming_sessions"];
    const bool host_file_available = CanSetHostFileTransfer();
    for (auto& row : incoming) {
      // LAN IDs are transient. Associate the account's label with the
      // verified controller, never with its self-reported host name.
      const auto& id = row["remote_id"].get_ref<const std::string&>();
      if (const auto peer = VerifiedController(id); peer && !peer->public_key.empty()) {
        for (const auto& device : root["account"]["devices"]) {
          if (device["public_key"] != peer->public_key) continue;
          row["account_device_id"] = device["device_id"];
          row["platform"] = device["platform"];
          if (!device["alias"].get_ref<const std::string&>().empty())
            row["display_name"] = device["alias"];
          // Keep the live controller's name when no remark was set. Older
          // account profiles can still contain the generic Android label.
          else if (row["display_name"] == id && device["name"] != device["device_id"])
            row["display_name"] = device["name"];
          break;
        }
      }
      row["can_send_files"] = host_file_available &&
          HostFileTransferTicket(row["remote_id"].get_ref<const std::string&>()) ==
              row["ticket"].get<uint64_t>();
    }

    // Active / connecting / failed sessions
    timing.Stage("sessions");
    nlohmann::json sessions_arr = nlohmann::json::array();
#if defined(_WIN32) || defined(__APPLE__)
    // Resolved before the session lock: a viewport locks sessions itself.
    const auto export_sources = ShellExportSources();
#endif
    {
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [id, s] : remote_sessions_) {
        if (!s || dismissed_sessions_.contains(id) || (s->closing_ && cloud_watch_requests_.contains(id))) continue;
        nlohmann::json sj;
        sj["remote_id"] = id;
        const bool has_frame = AppendSessionDisplays(sj, *s);
        if (s->lan_session_) {
          sj["lan_address"] = s->lan_endpoint_address_;
          sj["lan_port"] = s->lan_endpoint_port_;
          sj["lan_device_id"] = s->lan_device_id_;
          sj["lan_error"] = s->lan_session_->error;
        }
        const auto traversal = s->traversal_mode_.load();
        sj["traversal"] = TraversalModeName(traversal);
        sj["connection_mode"] = s->requested_connection_mode_;
        sj["ip_family"] = s->ice_ip_family_;
        if (s->net_traffic_stats_.HasRecentReport()) {
          const auto stats = s->net_traffic_stats_.Load();
          sj["rtt_ms"] = stats.rtt_ms;
          sj["video_bitrate_bps"] = stats.video_inbound_stats.bitrate;
          sj["video_loss"] = stats.video_inbound_stats.loss_rate;
          if (stats.video_received_fps >= 0) sj["receive_fps"] = stats.video_received_fps;
          sj["encrypted"] = stats.srtp_active;
          sj["client_ip"] = EndpointIp(stats.local_endpoint);
          sj["remote_ip"] = EndpointIp(stats.remote_endpoint);
        }
        const auto codecs = s->net_traffic_stats_.LoadVideoCodecs();
        const char* codec = CodecLabel(codecs.local_decoder);
        if (!*codec) codec = CodecLabel(codecs.remote_encoder);
        if (*codec) sj["codec"] = codec;
        if (!codecs.remote_encoder.empty()) {
          sj["video_encoder"] = codecs.remote_encoder;
          sj["hardware_encoder"] = HardwareCodec(codecs.remote_encoder);
        }
        if (!codecs.local_decoder.empty()) {
          sj["video_decoder"] = codecs.local_decoder;
          sj["hardware_decoder"] = HardwareCodec(codecs.local_decoder);
        }
#ifdef _WIN32
        if (has_frame) {
          FarlinkWindowsVideoSink sink;
          void* user;
          {
            std::lock_guard lock(*video_cb_mutex_);
            sink = *windows_sink_;
            user = *video_cb_user_data_;
          }
          if (sink.raster_fps) {
            const auto fps = sink.raster_fps(user, id.c_str());
            if (fps >= 0) sj["raster_fps"] = fps;
          }
        }
#endif
        const double wait_ms = s->video_latency_->PlayoutWaitMeanMs();
        const double decode_ms = s->video_latency_->DecodeMeanMs();
        if (has_frame && wait_ms >= 0) sj["playout_wait_ms"] = wait_ms;
        if (has_frame && decode_ms >= 0) sj["decode_time_ms"] = decode_ms;
        // Get() only prunes expired samples; it does not consume the rolling window.
        const auto latency = s->video_latency_->Get();
        if (latency && latency->samples > 0 && std::isfinite(latency->average_ms) &&
            latency->average_ms >= 0) {
          sj["frame_latency_ms"] = latency->average_ms;
        } else if (decode_ms >= 0) {
          sj["frame_latency_ms"] = decode_ms + std::max(0.0, wait_ms);
        }
        {
          std::lock_guard metadata_lock(s->remote_version_mutex_);
          sj["capture_method"] = s->remote_capture_method_;
          sj["remote_version"] = s->remote_version_;
          sj["trust_reject_reason"] = s->trust_reject_reason_;
        }
        sj["watch_only"] = s->watch_only_.load();
        sj["view_only_locked"] = s->view_only_locked_.load();
        sj["mouse_control"] = s->enable_mouse_control_;
        if (clipboard_available_) {
          sj["clipboard_requested"] = s->clipboard_requested_.load();
          sj["clipboard_file_transfer"] = ClipboardFileTransferJson(id);
        }
        const bool relative = s->supports_relative_mouse_.load();
        sj["game_mouse_available"] = relative;
        sj["supports_relative_mouse"] = relative;
        sj["trackpad_backend"] = s->trackpad_backend_.load();
        sj["supports_power_actions"] = s->supports_power_actions_.load();
        if (!s->closing_ && s->connection_status_ == MiniRtcConnectionConnected) {
          sj["cursor"] = SessionCursorFor(*s).ToJson();
        }
        {
          // The saved choice is what the host is asked for on every output.
          const auto cursor = session_cursors_.find(id);
          sj["cursor_mode"] = cursor != session_cursors_.end() && cursor->second.preference
              ? static_cast<int>(*cursor->second.preference)
              : config_center_->GetDeviceCursorMode(s->device_preference_key_);
        }
        sj["audio_muted"] = !s->audio_capture_button_pressed_;
        sj["volume_percent"] = s->device_preference_key_.empty() ? 100 :
            config_center_->GetAudioVolumePercent(s->device_preference_key_);
        sj["host_mute"] = s->host_mute_requested_.load();
        sj["host_mute_supported"] = s->host_mute_supported_.load();
        {
          std::lock_guard super_lock(s->super_screen_mutex_);
          const auto& state = s->super_screen_state_;
          sj["super_screen"] = {
              {"supported", s->supports_super_screen_.load()},
              {"enabled", state.enabled && state.accepted},
              {"pending", s->super_screen_pending_.load()},
              {"driver", state.driver},
              {"width", state.applied_width > 0 ? state.applied_width : state.width},
              {"height", state.applied_height > 0 ? state.applied_height : state.height},
              {"fps", state.applied_fps > 0 ? state.applied_fps : state.fps},
              {"error", state.error}};
        }
        const auto output_mute = s->host_output_mute_.load();
        if (s->host_mute_supported_ && output_mute != HostMuteState::unknown)
          sj["host_output_muted"] = output_mute == HostMuteState::muted;
        sj["shell_file_drag_supported"] = transfers_.ShellDragSupported(id);
        const char* export_source = "none";
#if defined(_WIN32) || defined(__APPLE__)
        for (const auto& [remote, hit] : export_sources) {
          if (remote != id || hit == shell_drag::SourceHit::NoFiles) continue;
          export_source = ShellSourceName(hit);
          if (hit == shell_drag::SourceHit::Files) break;
        }
#endif
        sj["shell_export_source"] = export_source;
        AppendSessionMedia(sj, *s);
        sj["media_paused"] = s->media_paused_for_file_only_.load();
        sj["host_disconnected"] =
            s->host_disconnected_.load(std::memory_order_acquire);
        const int quality_preset = s->video_quality_preset_.load();
        sj["quality_preset"] = quality_preset;
        const auto custom_size = s->custom_video_size_.load();
        sj["custom_width"] = custom_size >> 16;
        sj["custom_height"] = custom_size & 0xffff;
        sj["supports_resolution_cap"] = s->preview_resolution_supported_.load();
        sj["bitrate_cap_bps"] = s->video_bitrate_cap_bps_.load();
        sj["custom_bitrate_enabled"] = s->custom_bitrate_enabled_.load();
        sj["custom_bitrate_mbps"] = s->custom_bitrate_mbps_.load();
        sj["selected_display"] = s->selected_display_;
        int target_fps;
        int applied_fps = 0;
        {
          std::lock_guard vlock(s->video_settings_mutex_);
          target_fps = s->requested_video_frame_rate_;
          const bool high = s->high_fps_supported_.load();
          sj["supports_high_fps"] = high;
          sj["supports_video_settings"] = s->video_settings_supported_ || s->preview_subscription_supported_;
          sj["max_fps"] = high ? (s->remote_platform_atomic_ == HostPlatform::Android ? 120 : 144) : 60;
          if (!s->preview_subscription_supported_ && s->applied_video_settings_.accepted)
            applied_fps = s->applied_video_settings_.frame_rate;
        }
        sj["target_fps"] = target_fps;
        // Smart mode on a relay demands less than the saved choice above.
        const bool relay_throttled = RelayQuality::Throttled(*s);
        sj["relay_quality_throttled"] = relay_throttled;
        sj["effective_quality_preset"] = relay_throttled
            ? static_cast<int>(RelayQuality::kPreset)
            : static_cast<int>(ClampVideoQualityPreset(quality_preset));
        if (applied_fps > 0) {
          sj["effective_target_fps"] = applied_fps;
        } else if (s->remote_platform_atomic_ != HostPlatform::Android) {
          sj["effective_target_fps"] =
              relay_throttled ? std::min(target_fps, RelayQuality::kFrameRate) : target_fps;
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
        if (s->host_restarting_.load(std::memory_order_acquire)) {
          // The installer may have been dismissed. A stale "connected"
          // status alone is not evidence that the original host survived.
          const auto announced = std::chrono::nanoseconds(s->host_restart_notice_ns_.load());
          if (connection_status == MiniRtcConnectionConnected &&
              s->received_video_stats_.Get().decoded_at.time_since_epoch() >=
                  announced + std::chrono::seconds(10)) {
            s->host_restarting_.store(false, std::memory_order_release);
          } else {
            sj["host_update"] = {
                {"retry_after_ms", s->host_restart_retry_after_ms_.load()},
                {"window_ms", s->host_restart_window_ms_.load()}};
          }
        }
        const bool rejected = s->credential_rejected_.load() || s->password_prompt_reset_pending_.load();
        if (P2pRetrying(id)) {
          // Strict P2P stays one logical connection attempt across retries.
          sj["status"] = "connecting";
          sj["connection_phase"] = "p2p_retrying";
          sj["connection_detail"] = "正在持续尝试 P2P 直连打洞...";
        }
        if (!sj.contains("status")) {
          sj["status"] = ConnectionStatusName(connection_status);
          const bool relay = traversal == MiniRtcTraversalRelay ||
              (!s->lan_session_ && traversal == MiniRtcTraversalUnknown &&
               (s->params_.turn_mode == MiniRtcTurnForceUdp || s->params_.turn_mode == MiniRtcTurnForceTcp));
          sj["connection_phase"] = rejected || (s->lan_session_ && s->lan_session_->failed) ? "failed" :
              ConnectionPhase(*s, connection_status, relay, has_frame);
          if (s->lan_session_) {
            sj["connection_detail"] = "LAN · " + s->lan_endpoint_address_ + ":" +
                std::to_string(s->lan_endpoint_port_);
          } else if (relay) {
            sj["connection_detail"] = s->params_.turn_mode == MiniRtcTurnForceTcp ? "TURN / TCP" :
                s->params_.turn_mode == MiniRtcTurnForceUdp ? "TURN / UDP" : "TURN relay";
          } else if (traversal == MiniRtcTraversalP2P || traversal == MiniRtcTraversalLan) {
            sj["connection_detail"] = traversal == MiniRtcTraversalLan ? "LAN" : "P2P direct";
          }
        }
        core_snapshot::AppendPrivacyReport(sj, privacy_report);
        sj["credential_rejected"] = rejected;
        const auto remote_platform = s->remote_platform_atomic_.load();
        sj["platform"] = PlatformName(remote_platform);
        if (remote_platform == HostPlatform::Android && connection_status == MiniRtcConnectionConnected)
          sj["android_editor"] = s->android_editor_.load();
        if (connection_status == MiniRtcConnectionConnected && s->session_observability_) {
          const auto since = s->session_observability_->connected_since_epoch_ns.load(
              std::memory_order_relaxed);
          const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
              std::chrono::steady_clock::now().time_since_epoch()).count();
          if (since >= 0 && since <= now) sj["elapsed_seconds"] = (now - since) / 1000000000;
        }
        if (!s->device_preference_key_.empty() &&
            CrossPlatformKeyboardSupported(LocalHostPlatform(), remote_platform)) {
          sj["ctrl_command_swap"] = config_center_->IsCtrlCommandSwapEnabled(s->device_preference_key_);
        }
        sessions_arr.push_back(std::move(sj));
      }
    }
    root["sessions"] = std::move(sessions_arr);
    if (!root["sessions"].empty()) timing.ActiveSession();
    timing.Stage("serialize");
    root["incoming_confirmation_requests"] = IncomingConfirmationSnapshot();
    root["lan_error"] = lan_error_;
#if defined(_WIN32) || defined(__APPLE__)
    for (auto& notice : transfers_.TakeShellDragNotices()) {
      root["shell_drag_notices"].push_back({
          {"code", ShellNoticeName(notice.code)}, {"remote_id", std::move(notice.remote)},
          {"file_name", std::move(notice.file_name)}, {"message", std::move(notice.message)},
          {"source_retained", notice.source_retained}});
    }
#endif

    return root.dump();
  }

 private:
  void RefreshAppLock(AppLock::Clock::time_point now) {
    if (!app_lock_.Expire(now)) return;
    RetireLocalClientSessions();
    BumpVersion();
  }

  void RetireLocalClientSessions() {
    SetIncomingConfirmationUi(false);
    StopGamepads();
    RetireInputTarget();
    if (const auto viewer = clipboard_focus_.lock()) SetClipboardFocus(viewer, false);
#if defined(_WIN32) || defined(__APPLE__)
    ClearShellViewports();
#endif
    relative_input_binding_ = 0;
    session_cursors_.clear();
    cloud_watch_requests_.clear();
    p2p_retries_.clear();
    for (auto& [_, request] : pending_reconnects_)
      OPENSSL_cleanse(request.password.data(), request.password.size());
    pending_reconnects_.clear();
    std::string pending_probe;
    {
      std::lock_guard lock(pending_presence_probe_mutex_);
      OPENSSL_cleanse(pending_presence_password_.data(), pending_presence_password_.size());
      pending_probe = pending_presence_remote_id_;
    }
    if (!pending_probe.empty()) CancelPendingConnection(pending_probe);

    // Controller-side sessions are closed to retire input, media and local
    // file grants. Hosted sessions stay on their existing authorization.
    std::vector<std::shared_ptr<RemoteSession>> viewers;
    {
      std::shared_lock lock(remote_sessions_mutex_);
      for (const auto& [_, session] : remote_sessions_) {
        if (session) viewers.push_back(session);
      }
    }
    file_transfer_grants_.clear();
    for (const auto& session : viewers) {
      session->rejoin_ = false;
      if (const auto video = std::static_pointer_cast<core_detail::CoreVideoBridge>(
              session->GetVideoRenderer())) video->EndDelivery();
      ResetPortForwardSession(session->remote_id_);
      MuteRemoteAudio(session);
      CloseRemoteSession(session);
      dismissed_sessions_.insert(session->remote_id_);
    }
  }

  void AppendIncomingSessions(nlohmann::json& root, bool locked) {
    auto& incoming = root["incoming_sessions"] = nlohmann::json::array();
    std::shared_lock lock(connection_status_mutex_);
    const auto now = IncomingSessions::Clock::now();
    for (const auto& [id, entry] : incoming_sessions_.rows()) {
      const auto name = connection_host_names_.find(id);
      const auto sub = preview_subscriptions_.Get(id);
      const bool data_only =
          entry.data_only() || (sub.has_value() && sub->fps == 0 && !sub->audio);
      auto& row = incoming.emplace_back(nlohmann::json{
          {"remote_id", id}, {"ticket", entry.ticket},
          {"display_name", name != connection_host_names_.end() && !name->second.empty() ? name->second : id},
          {"started_at_ms", std::chrono::duration_cast<std::chrono::milliseconds>(entry.started.time_since_epoch()).count()},
          {"elapsed_seconds", std::chrono::duration_cast<std::chrono::seconds>(now - entry.connected).count()},
          {"data_only", data_only}, {"watch_only", entry.watch_only},
          {"can_disconnect", id.starts_with("lan/") || entry.transport != 0}});
      if (id.starts_with("lan/")) row["connection_detail"] = "LAN";
      if (!locked) {
        row["clipboard_available"] = clipboard_available_;
        row["clipboard_enabled"] = entry.clipboard_grant != 0;
      }
    }
  }

  static bool MediaSessionConnected(const RemoteSession& session) {
    return !session.closing_ && session.connection_status_ == MiniRtcConnectionConnected;
  }

  const char* ColorSwitchBlock(const RemoteSession& session) const {
    if (!MediaSessionConnected(session) || !session.connection_established_)
      return "session_not_connected";
    if (!session.remote_password_[0] && !trusted_devices_)
      return "credentials_required";
    if (session.lan_session_) {
      return session.lan_session_->channel->certificate_sha256.empty()
          ? "lan_certificate_unavailable" : nullptr;
    }
    if (!signal_connected_) return "signaling_unavailable";
    if (session.connection_auth_.Get().retry_after > 0) return "authentication_throttled";
    return nullptr;
  }

  const char* MicrophoneBlock(const RemoteSession& session) {
    if (!MediaSessionConnected(session)) return "session_not_connected";
    if (session.watch_only_ || session.view_only_locked_) return "session_not_allowed";
    if (session.voice_route_ == 2) return "host_virtual_microphone_missing";
    if (session.voice_route_ == 3) return "host_voice_service";
    if (!session.supports_microphone_playback_) return "host_playback_unavailable";
    if (!session.host_microphone_allowed_) return "host_microphone_disabled";
    if (!session.net_traffic_stats_.AudioDataSrtpActive()) return "encryption_required";
    const auto now = SDL_GetTicks();
    if (now >= next_microphone_input_probe_) {
      microphone_input_error_ = MicrophoneInputUnavailable(true);
      next_microphone_input_probe_ = now + 1000;
    }
    return microphone_input_error_;
  }

  const char* TrueColorBlock(const RemoteSession& session) {
    if (!MediaSessionConnected(session)) return "session_not_connected";
    if (!LocalTrueColorPlaybackAvailable()) return "local_true_color_unavailable";
    if (!session.host_true_color_ready_) return "host_true_color_unavailable";
    return nullptr;
  }

  const char* RelayBlock(const RemoteSession& session) {
    if (session.lan_session_) return "relay_requires_device_id";
    if (const auto* reason = ColorSwitchBlock(session)) return reason;
    if (!session.params_.enable_srtp || !session.net_traffic_stats_.AudioDataSrtpActive())
      return "encryption_required";
    if (session.turn_once_) return "relay_already_requested";
    if (!session.net_traffic_stats_.TurnTransports()) return "turn_not_configured";
    return nullptr;
  }

  static void SetHdr(RemoteSession& session, bool enabled, const char* error) {
    session.hdr_enabled_ = enabled;
    session.hdr_presented_ = false;
    session.hdr_status_ = error;
    session.hdr_request_id_ = 0;
    session.hdr_wait_since_ = {};
    if (auto renderer = std::static_pointer_cast<core_detail::CoreVideoBridge>(session.GetVideoRenderer()))
      renderer->SetHdrOutputEnabled(enabled);
    session.preview_needs_sync_ = true;
  }

  std::string ReconnectSessionMedia(const std::shared_ptr<RemoteSession>& session,
      std::optional<bool> color, std::optional<MiniRtcTurnMode> relay, bool enable_hdr = false,
      std::optional<int> ip_family = std::nullopt) {
    using Json = nlohmann::json;
    const auto fail = [](const char* code) { return Json{{"ok", false}, {"error", code}}.dump(); };
    if (!session) return fail("session_not_connected");
    if (const auto* reason = ColorSwitchBlock(*session)) return fail(reason);
    if (relay) {
      if (const auto* reason = RelayBlock(*session)) return fail(reason);
      const auto transport = *relay == MiniRtcTurnForceTcp ? 2 : 1;
      if (!(session->net_traffic_stats_.TurnTransports() & transport))
        return fail("turn_transport_unavailable");
    }
    if (color && *color) {
      if (const auto* reason = TrueColorBlock(*session)) return fail(reason);
    }
    if (color && *color == session->true_color_444_) {
      // A viewer can explicitly retry a 4:4:4 offer which yielded 4:2:0.
      // Never reconnect just because a format report is still pending.
      const auto renderer = std::static_pointer_cast<core_detail::CoreVideoBridge>(
          session->GetVideoRenderer());
      const auto chroma = renderer ? renderer->MediaOutput().chroma : nullptr;
      if (!*color || !chroma || std::string_view(chroma) != "420")
        return Json{{"ok", true}}.dump();
    }
    const bool hdr = enable_hdr || (!color && session->hdr_enabled_.load());
    ClearSessionCredentialRejection(*session);
    const auto& id = session->remote_id_;
    if (session->lan_session_) {
      if (!LanAvailable() || (lan_connecting_ && lan_connecting_ != session->lan_session_ &&
          !lan_connecting_->closing)) return fail("lan_unavailable");
      const auto& certificate = session->lan_session_->channel->certificate_sha256;
      const bool locked = session->view_only_locked_;
      const bool watching = session->watch_only_;
      const bool remember = session->remember_password_;
      std::array<char, access_password::kMaxLength + 1> password;
      std::memcpy(password.data(), session->remote_password_, password.size());
      if (controlled_remote_id_ == id) RetireInputTarget();
      StopSessionMicrophone(*session, true);
      CloseRemoteSession(session);
      lan_view_only_pending_ = locked;
      ConnectLan(session->lan_endpoint_address_, session->lan_endpoint_port_,
          password.data(), remember, session->lan_device_id_,
          color.value_or(session->true_color_444_), certificate, false,
          ip_family.value_or(session->ice_ip_family_));
      OPENSSL_cleanse(password.data(), password.size());
      if (!lan_error_.empty() || !lan_connecting_ || lan_connecting_->closing)
        return fail("lan_reconnect_failed");
      if (auto next = FindRemoteSession(lan_connecting_->key)) {
        next->media_paused_for_file_only_ = session->media_paused_for_file_only_.load();
        SetHdr(*next, hdr, nullptr);
        if (watching) {
          next->watch_only_ = true;
          next->control_mouse_ = false;
          next->enable_mouse_control_ = false;
        }
      }
      dismissed_sessions_.insert(id);
      BumpVersion();
      return Json{{"ok", true}, {"reconnecting", true}, {"remote_id", lan_connecting_->key}}.dump();
    }
    if ((color || ip_family) && session->turn_once_) relay = session->params_.turn_mode;
    pending_connection_mode_overrides_[id] = session->requested_connection_mode_;
    pending_reconnects_[id] = {session->remote_password_, session->remember_password_,
        false, true, {color.value_or(session->true_color_444_), relay,
                      session->watch_only_.load(), session->view_only_locked_.load(),
                      session->media_paused_for_file_only_.load(), hdr,
                      ip_family.value_or(session->ice_ip_family_)}};
    if (controlled_remote_id_ == id) RetireInputTarget();
    session->media_reconnect_queued_ = true;
    StopSessionMicrophone(*session, true);
    CloseRemoteSession(session);
    BumpVersion();
    return Json{{"ok", true}, {"reconnecting", true}, {"remote_id", id}}.dump();
  }

  void AppendSessionMedia(nlohmann::json& out, const RemoteSession& session) {
    auto media = nlohmann::json::object();
    media["binding"] = session.media_binding_.load();
    const bool connected = MediaSessionConnected(session);
    media["turn_transports"] = connected ? session.net_traffic_stats_.TurnTransports() : 0;
    if (connected && session.net_traffic_stats_.HasRecentReport())
      media["audio_data_encrypted"] = session.net_traffic_stats_.AudioDataSrtpActive();
    const auto renderer = std::static_pointer_cast<core_detail::CoreVideoBridge>(session.GetVideoRenderer());
    const auto video = connected && renderer ? renderer->MediaOutput() : core_detail::CoreVideoBridge::Output{};
    const bool true_color = video.chroma && std::string_view(video.chroma) == "444";
    out["true_color"] = true_color;
    media["true_color_requested"] = session.true_color_444_;
    media["chroma"] = video.chroma ? video.chroma : "unknown";
    media["decoded_bits"] = video.decoded_bits;
    media["texture"] = video.texture ? video.texture : "unknown";
    media["hdr_input"] = video.hdr_input;
    media["hdr_requested"] = session.hdr_enabled_.load(std::memory_order_relaxed);
    media["hdr_active"] = session.hdr_enabled_ && session.hdr_presented_ &&
                          video.hdr_input && video.decoded_bits == 10;
    if (!session.hdr_enabled_) {
      if (const auto* status = session.hdr_status_.load()) media["hdr_unavailable"] = status;
    }
    if (const auto* code = TrueColorBlock(session)) media["true_color_unavailable"] = code;
    if (const auto* code = ColorSwitchBlock(session)) media["color_switch_unavailable"] = code;
    if (connected && session.true_color_444_ && video.chroma && std::string_view(video.chroma) == "420")
      media["true_color_result"] = "host_sent_420";
    if (session.turn_once_) {
      media["turn_transport"] = session.params_.turn_mode == MiniRtcTurnMode::MiniRtcTurnForceTcp ? "tcp" : "udp";
      const auto traversal = session.traversal_mode_.load();
      const auto status = session.connection_status_.load();
      const auto& stats = session.net_traffic_stats_;
      const auto expected = session.params_.turn_mode == MiniRtcTurnForceTcp ? 2 : 1;
      if (connected && traversal == MiniRtcTraversalRelay && stats.AudioDataSrtpActive() &&
          stats.SelectedForcedTurn() == expected) {
        media["turn_state"] = "relay";
      } else if (session.closing_ || status == MiniRtcConnectionFailed ||
          status == MiniRtcConnectionDisconnected || status == MiniRtcConnectionClosed ||
          status == MiniRtcConnectionIncorrectPassword || status == MiniRtcConnectionNoSuchTransmissionId ||
          status == MiniRtcConnectionRemoteUnavailable || (connected && stats.HasRecentReport() &&
            (traversal == MiniRtcTraversalP2P || traversal == MiniRtcTraversalLan ||
             (stats.SrtpActive() && !stats.AudioDataSrtpActive())))) {
        media["turn_state"] = "failed";
        media["turn_error"] = connected ? "secure_relay_not_negotiated" : "turn_connection_failed";
      } else {
        media["turn_state"] = "connecting";
      }
    }
    if (session.media_reconnect_queued_) {
      if (const auto it = pending_reconnects_.find(session.remote_id_); it != pending_reconnects_.end()) {
        if (it->second.media.turn_once) {
          media["turn_state"] = "connecting";
          media["turn_transport"] = *it->second.media.turn_once == MiniRtcTurnMode::MiniRtcTurnForceTcp
              ? "tcp" : "udp";
          media.erase("turn_error");
        } else if (session.turn_once_) {
          media.erase("turn_transport");
          media.erase("turn_error");
          media["turn_state"] = "restoring";
        }
        out["status"] = "connecting";
        if (it->second.media.turn_once) {
          out["connection_phase"] = "turn_connecting";
          out["connection_detail"] = *it->second.media.turn_once == MiniRtcTurnForceTcp ? "TURN / TCP" : "TURN / UDP";
        } else {
          out["connection_phase"] = session.lan_session_ ? "lan_connecting" : "signaling";
        }
      }
    }
    if (const auto* code = RelayBlock(session)) media["turn_unavailable"] = code;
    if (session.gamepad_ticket_) {
      media["gamepad"] = gamepad_view_.lock().get() == &session && gamepad_sender_.Connected()
          ? "connected" : "available";
    } else if (session.remote_platform_atomic_.load() == HostPlatform::Windows) {
      media["gamepad"] = "windows_unavailable";
    }
    media["virtual_microphone"] = session.voice_route_ == 1;
    if (const auto* code = MicrophoneBlock(session)) media["microphone_unavailable"] = code;
    media["microphone_pending"] = connected && session.microphone_pending_;
    media["microphone_active"] = connected && session.microphone_active_;
    media["microphone_error"] = session.microphone_error_.load();
    out["media"] = std::move(media);
  }

  // The receive that belongs to this connection, for its own session row.
  nlohmann::json ClipboardFileTransferJson(const std::string& remote_id) {
    using Status = file_transfer::ReceiveStatus;
    using OfferError = Clipboard::FileOfferError;
    nlohmann::json out{{"state", "idle"}, {"file_count", 0}, {"completed_bytes", 0},
                       {"total_bytes", 0}, {"error", ""}};
    const auto progress = clipboard_.FileReceiveSnapshot(remote_id);
    if (!progress) return out;
    const auto& transfer = progress->transfer;
    const char* state = "receiving";
    // Offered files wait in the system clipboard for a native paste.
    if (transfer.offered) state = "offered";
    else if (transfer.status == Status::Completed) state = "completed";
    else if (transfer.status == Status::Cancelled) state = "cancelled";
    else if (transfer.status == Status::Failed) {
      state = "failed";
      switch (progress->offer_error) {
        case OfferError::NoError: out["error"] = "transfer_failed"; break;
        case OfferError::UnavailableRuntime: out["error"] = "unavailable_runtime"; break;
        case OfferError::MountFailed: out["error"] = "mount_failed"; break;
        case OfferError::PublishFailed: out["error"] = "publish_failed"; break;
      }
    }
    out["id"] = progress->id;
    out["state"] = state;
    out["file_count"] = transfer.files;
    out["completed_bytes"] = transfer.received;
    out["total_bytes"] = transfer.total;
    return out;
  }

  std::string SessionDisplayName(const RemoteSession& s,
                                 const std::string& live_host_name) {
    std::string device_id = s.lan_device_id_;
    if (device_id.empty() && s.lan_session_)
      device_id = s.lan_session_->target.device_id;
    const Thumbnail::RecentConnection* recent = nullptr;
    for (const auto& [_, record] : recent_connections_) {
      if (record.remote_id == s.remote_id_) {
        recent = &record;
        break;
      }
      if (!device_id.empty() && !record.lan.device_id.empty() &&
          record.lan.device_id == device_id) {
        recent = &record;
        break;
      }
      if (!s.lan_endpoint_address_.empty() && !record.lan.address.empty() &&
          record.lan.address == s.lan_endpoint_address_ &&
          (s.lan_endpoint_port_ == 0 || record.lan.port == s.lan_endpoint_port_)) {
        recent = &record;
        break;
      }
    }
    if (config_center_) {
      const auto alias = config_center_->GetRecentConnectionAlias(s.remote_id_);
      if (!alias.empty()) return alias;
      if (!device_id.empty() && device_id != s.remote_id_) {
        const auto device_alias = config_center_->GetRecentConnectionAlias(device_id);
        if (!device_alias.empty()) return device_alias;
      }
      if (recent) {
        const auto recent_alias =
            config_center_->GetRecentConnectionAlias(recent->remote_id);
        if (!recent_alias.empty()) return recent_alias;
      }
    }
    const auto account_devices = AccountSyncedDevices();
    std::string account_host;
    for (const auto& device : account_devices) {
      if (device.device_id.empty()) continue;
      if (device.device_id != s.remote_id_ &&
          (device_id.empty() || device.device_id != device_id)) continue;
      if (!device.alias.empty()) return device.alias;
      if (!device.host_name.empty() && device.host_name != "unknown")
        account_host = device.host_name;
    }
    if (const auto override_it = session_display_names_.find(s.remote_id_);
        override_it != session_display_names_.end() && !override_it->second.empty())
      return override_it->second;
    if (!live_host_name.empty() && live_host_name != "unknown")
      return live_host_name;
    if (recent) {
      const auto saved = settings_.RecentConnectionDisplayName(*recent);
      if (!saved.empty() && saved != recent->remote_id) return saved;
    }
    if (!account_host.empty()) return account_host;
    return s.remote_id_.empty() ? live_host_name : s.remote_id_;
  }

  bool AppendSessionDisplays(nlohmann::json& out, RemoteSession& s) {
    std::string live_host_name;
    {
      std::lock_guard version_lock(s.remote_version_mutex_);
      live_host_name = s.remote_host_name_;
    }
    const std::string display_name = SessionDisplayName(s, live_host_name);
    std::scoped_lock lock(s.remote_version_mutex_, s.display_resolution_mutex_);
    s.display_resolution_.Expire(SDL_GetTicks());
    s.display_resolution_.ExpireVirtual(DisplayResolutionState::Clock::now());
    const auto decoded = s.received_video_stats_.Get();
    out["display_name"] = display_name;
    out["display_count"] = std::max<size_t>(1, s.display_info_list_.size());
    out["width"] = decoded.width;
    out["height"] = decoded.height;
    out["fps"] = decoded.fps.value_or(0);
    core_snapshot::AppendDisplaySources(out, s.remote_host_info_received_ && !s.closing_ &&
        s.connection_status_ == MiniRtcConnectionConnected, s.display_info_list_, s.display_resolution_, decoded);
    return decoded.width > 0 && decoded.height > 0;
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

  std::string RequestHostPasswordChange(const std::string& password) {
    if (!started_ || unattended_host_ || managed_host_frontend_) {
      return "unsupported";
    }
    if (!access_password::Valid(password)) {
      return "invalid_password";
    }
    if (!peer_ || !signal_connected_) {
      return "signal_disconnected";
    }

    std::string request_id;
    {
      std::lock_guard<std::mutex> lock(password_change_mutex_);
      if (password_change_pending_ || credential_recovery_in_progress_) {
        return "password_pending";
      }
      request_id =
          CreateHostPasswordRequestId(++next_password_change_request_id_);
      password_change_pending_ = true;
      password_change_result_ready_ = false;
      password_change_succeeded_ = false;
      password_change_result_uncertain_ = false;
      password_change_recovery_ = false;
      password_change_requested_at_ = std::chrono::steady_clock::now();
      pending_password_change_request_id_ = request_id;
      password_change_six_only_ = false;
      last_password_change_error_.clear();
    }

    const bool self_hosted = config_center_->IsSelfHosted();
    const std::string server_host = self_hosted
                                        ? config_center_->GetSignalServerHost()
                                        : config_center_->GetDefaultServerHost();
    const int server_port = self_hosted
                                ? config_center_->GetSignalServerPort()
                                : config_center_->GetDefaultSignalServerPort();
    const std::string pending_identity =
        std::string(client_id_) + "@" + password;
    if (!settings_.StagePendingPasswordChange(
            pending_identity, self_hosted, server_host, server_port,
            request_id)) {
      {
        std::lock_guard<std::mutex> lock(password_change_mutex_);
        password_change_pending_ = false;
        pending_password_change_request_id_.clear();
        last_password_change_error_ = "stage_failed";
      }
      LOG_ERROR("Could not durably stage password change in farlink_core");
      BumpVersion();
      return "stage_failed";
    }

    const nlohmann::json signal_request = {
        {"type", "change_password"},
        {"request_id", request_id},
        {"new_password", password},
    };
    const std::string message = signal_request.dump();
    if (PeerSendSignalMessage(peer_, message.data(), message.size()) != 0) {
      {
        std::lock_guard<std::mutex> lock(password_change_mutex_);
        password_change_pending_ = false;
        pending_password_change_request_id_.clear();
        last_password_change_error_ = "send_failed";
      }
      if (!settings_.ClearPendingPasswordChange()) {
        LOG_WARN("Could not clear unsent pending password change");
      }
      BumpVersion();
      return "send_failed";
    }

    BumpVersion();
    return "";
  }

  void HandlePasswordChangeResult() {
    if (managed_host_frontend_) return;
    bool succeeded = false;
    bool uncertain = false;
    bool six_only = false;

    {
      std::lock_guard<std::mutex> lock(password_change_mutex_);
      if (password_change_pending_ && !password_change_result_ready_ &&
          std::chrono::steady_clock::now() - password_change_requested_at_ >=
              std::chrono::seconds(10)) {
        password_change_result_ready_ = true;
        password_change_succeeded_ = false;
        password_change_result_uncertain_ = true;
      }

      if (!password_change_result_ready_) {
        return;
      }

      succeeded = password_change_succeeded_;
      uncertain = password_change_result_uncertain_;
      six_only = password_change_six_only_;
      password_change_pending_ = false;
      password_change_result_ready_ = false;
      password_change_succeeded_ = false;
      password_change_result_uncertain_ = false;
      password_change_recovery_ = false;
      pending_password_change_request_id_.clear();
      password_change_six_only_ = false;
      if (!succeeded) {
        last_password_change_error_ =
            six_only ? "six_only" : (uncertain ? "uncertain" : "rejected");
      } else {
        last_password_change_error_.clear();
      }
    }

    if (!succeeded) {
      if (uncertain) {
        LOG_WARN("Password change outcome is unknown; re-authenticating");
      } else {
        LOG_WARN("Password change failed");
        if (!settings_.ClearPendingPasswordChange()) {
          LOG_WARN("Could not clear rejected pending password change");
        }
      }
      if (uncertain && peer_) {
        CloseConnectionPeer();
        signal_rebuild_pending_ = true;
      }
      BumpVersion();
      return;
    }

    if (!settings_.PromotePendingPasswordChange()) {
      LOG_WARN("Password changed on server; pending recovery record retained");
    }
    LOG_INFO("Password changed successfully in farlink_core");
    if (peer_) {
      CloseConnectionPeer();
      signal_rebuild_pending_ = true;
    }
    BumpVersion();
  }

  void HandleCredentialRecovery() {
    if (managed_host_frontend_) return;
    CredentialRecoveryAction action;
    {
      std::lock_guard<std::mutex> lock(password_change_mutex_);
      action = std::exchange(credential_recovery_action_,
                             CredentialRecoveryAction::Idle);
      if (action == CredentialRecoveryAction::RetryActive) {
        credential_recovery_attempt_pending_ = false;
      }
    }

    if (action == CredentialRecoveryAction::ResumePending) {
      const bool self_hosted = config_center_->IsSelfHosted();
      std::string request_id;
      const auto identity = settings_.PendingPasswordChangeIdentity(
          self_hosted,
          self_hosted ? config_center_->GetSignalServerHost()
                      : config_center_->GetDefaultServerHost(),
          self_hosted ? config_center_->GetSignalServerPort()
                      : config_center_->GetDefaultSignalServerPort(),
          &request_id);
      const auto at = identity.find('@');
      if (!peer_ || !signal_connected_ || at == std::string::npos ||
          request_id.empty() || identity.substr(0, at) != client_id_) {
        return;
      }
      const auto password = identity.substr(at + 1);
      {
        std::lock_guard<std::mutex> lock(password_change_mutex_);
        if (password_change_pending_) return;
        password_change_pending_ = true;
        password_change_result_ready_ = false;
        password_change_succeeded_ = false;
        password_change_result_uncertain_ = false;
        password_change_recovery_ = true;
        password_change_requested_at_ = std::chrono::steady_clock::now();
        pending_password_change_request_id_ = request_id;
        password_change_six_only_ = false;
        last_password_change_error_.clear();
      }
      const auto message =
          nlohmann::json{{"type", "change_password"},
                         {"request_id", request_id},
                         {"new_password", password}}
              .dump();
      if (PeerSendSignalMessage(peer_, message.data(), message.size()) != 0) {
        std::lock_guard<std::mutex> lock(password_change_mutex_);
        password_change_result_ready_ = true;
        password_change_result_uncertain_ = true;
      }
      BumpVersion();
      return;
    }

    if (action == CredentialRecoveryAction::RetryActive) {
      LOG_INFO("Pending credential was not accepted; retrying active credential");
      if (peer_) {
        CloseConnectionPeer();
        signal_rebuild_pending_ = true;
      }
      BumpVersion();
      return;
    }

    if (action == CredentialRecoveryAction::PromotePending) {
      if (!settings_.PromotePendingPasswordChange()) {
        LOG_WARN("Recovered credential is active but promotion remains pending");
      } else {
        LOG_INFO("Recovered password change with pending credential");
      }
    } else if (action == CredentialRecoveryAction::ClearPending) {
      if (!settings_.ClearPendingPasswordChange()) {
        LOG_WARN("Active credential recovered but pending record could not be cleared");
      } else {
        LOG_INFO("Password change was not committed; retained active credential");
      }
    } else {
      return;
    }

    {
      std::lock_guard<std::mutex> lock(password_change_mutex_);
      credential_recovery_in_progress_ = false;
      credential_recovery_attempt_pending_ = false;
      last_password_change_error_.clear();
    }
    BumpVersion();
  }

  std::string RefreshLanHostPassword() {
    if (!LanAvailable()) return "lan_unavailable";
    if (lan_->password_pending()) return "password_pending";
    lan_->ResetPassword();
    BumpVersion();
    return "";
  }

  std::string SetLanHostPassword(const std::string& password) {
    if (!LanAvailable()) return "lan_unavailable";
    if (lan_->password_pending()) return "password_pending";
    if (!access_password::Valid(password)) return "invalid_password";
    try {
      lan_->SetPassword(password);
    } catch (const std::exception&) {
      return "invalid_password";
    }
    BumpVersion();
    return "";
  }

  bool CanSetHostFileTransfer() const {
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
    return started_ && config_center_ && !managed_host_frontend_ && !unattended_host_;
#else
    return false;
#endif
  }

  std::string DevicePreferenceKey(const std::string& device_id, bool is_lan,
                                  const std::string& lan_device_id) const {
    if (is_lan) {
      const auto id = !lan_device_id.empty() ? lan_device_id : device_id;
      if (id.empty()) return {};
      return nlohmann::json::array({"lan", id}).dump();
    }
    if (device_id.empty() || !config_center_) return {};
    return nlohmann::json::array({"signal",
        config_center_->GetSignalServerHost(),
        config_center_->GetSignalServerPort(), device_id}).dump();
  }

  bool CanSetLanWakeMacSharing() const {
#if defined(_WIN32) || defined(__APPLE__) || (defined(__linux__) && !defined(__OHOS__))
    return started_ && config_center_;
#else
    return false;
#endif
  }

  void BeginRelativeInput(RemoteSession& session) {
    const auto binding = session.media_binding_.load();
    if (relative_input_binding_ == binding) return;
    // A lost final delta from a previous lock must not move the next click.
    // Start a new cumulative epoch only at the beginning of a burst.
    std::lock_guard lock(session.input_encoder_mutex_);
    session.input_encoder_.ResetRelative();
    session.last_pointer_synced_.store(false, std::memory_order_relaxed);
    relative_input_binding_ = binding;
  }

  static DisplayResolution RelativeMouseExtent(RemoteSession& session) {
    // The Super Screen status can arrive before the new host display list.
    // Its accepted mode replaces the old physical display, including slot 0.
    if (session.supports_super_screen_) {
      std::lock_guard lock(session.super_screen_mutex_);
      const auto& screen = session.super_screen_state_;
      if (screen.enabled && screen.accepted) {
        const int width = screen.applied_width > 0 ? screen.applied_width : screen.width;
        const int height = screen.applied_height > 0 ? screen.applied_height : screen.height;
        if (width > 0 && height > 0) return {width, height};
      }
    }
    {
      std::lock_guard lock(session.remote_version_mutex_);
      const int index = session.selected_display_;
      if (index >= 0 && index < static_cast<int>(session.display_info_list_.size())) {
        const auto& display = session.display_info_list_[index];
        // Windows injects pixels. Core Graphics uses the inclusive point extent.
        const int inset = session.remote_platform_ == HostPlatform::MacOS ? 1 : 0;
        if (display.width > inset && display.height > inset)
          return {display.width - inset, display.height - inset};
      }
    }
    // The display list can lag behind the first frame or a topology change.
    const auto source = session.received_video_stats_.Get();
    if (source.width > 0 && source.height > 0) return {source.width, source.height};
    return {1920, 1080};
  }

  std::shared_ptr<RemoteSession> PrepareInputTarget(const std::string& remote_id,
                                                    bool relative = false) {
    auto target = FindRemoteSession(remote_id);
    if (!InteractiveSessionReady(target) || target->media_paused_for_file_only_ || (relative && !target->supports_relative_mouse_))
      return nullptr;
    if (controlled_remote_id_ != target->remote_id_ || foreground_input_target_.lock() != target) {
      RetireInputTarget();
      controlled_remote_id_ = target->remote_id_;
      foreground_input_target_ = target;
    }
    return target;
  }

  void StopGamepads() {
    gamepad_sender_.Stop();
    gamepad_view_.reset();
  }

  void SyncGamepads() {
    auto session = gamepad_view_.lock();
    if (!session || !InteractiveSessionReady(session) || session->media_paused_for_file_only_ ||
        FindRemoteSession(session->remote_id_) != session) {
      StopGamepads();
      return;
    }
    const uint64_t ticket = session->gamepad_ticket_.load();
    gamepad_sender_.Start(ticket, [this, session, ticket](const pad::Packet& bytes) {
      // Never stall focus changes waiting for a peer being torn down.
      std::shared_lock lock(remote_sessions_mutex_, std::try_to_lock);
      if (!lock.owns_lock() || session->gamepad_ticket_ != ticket || session->closing_ ||
          session->connection_status_ != MiniRtcConnectionConnected || !session->peer_ ||
          session->media_paused_for_file_only_ || session->watch_only_ || session->view_only_locked_ ||
          !session->peer_events_ || !session->peer_events_->IsActive() ||
          !session->peer_events_->DataAllowed()) return false;
      const auto target = session->peer_events_->WireId(session->remote_id_);
      return PeerSendReliableDataFrameToPeer(session->peer_, bytes.data(), bytes.size(),
          session->control_data_label_.c_str(), target.data(), target.size()) == 0;
    });
  }

  bool CurrentInputTargetReady() {
    const auto target = foreground_input_target_.lock();
    return InteractiveSessionReady(target) && !target->media_paused_for_file_only_ && FindRemoteSession(controlled_remote_id_) == target;
  }

  void RetireInputTarget() {
    if (controlled_remote_id_.empty()) return;
    relative_input_binding_ = 0;
    // A reconnect may reuse the textual ID. Never send a held key's release
    // or heartbeat to a replacement peer that did not receive the down.
    if (const auto target = foreground_input_target_.lock();
        !target || FindRemoteSession(controlled_remote_id_) != target) {
      controlled_remote_id_.clear();
    }
    keyboard_.ForceReleasePressedKeys();
    controlled_remote_id_.clear();
    foreground_input_target_.reset();
  }

  bool InteractiveSessionReady(const std::shared_ptr<RemoteSession>& session) {
    if (!started_ || unattended_host_ || app_lock_.locked() || !session) return false;
    std::shared_lock lock(remote_sessions_mutex_);
    return !session->closing_ && session->connection_established_ &&
        session->connection_status_ == MiniRtcConnectionConnected &&
        !session->watch_only_ && !session->view_only_locked_ &&
        session->peer_ && session->peer_events_ && session->peer_events_->IsActive() &&
        session->peer_events_->DataAllowed();
  }

  std::string AgentFiles(const std::string& id, const std::shared_ptr<RemoteSession>& session,
                         const nlohmann::json& command) {
    using Json = nlohmann::json;
    const auto fail = [](const char* error) { return Json{{"ok", false}, {"error", error}}.dump(); };
    auto& request = session->agent_browser_request_;
    auto& browser = transfers_.browser();
    const auto action = command.value("action", Json{});
    if (FindRemoteSession(id) != session || command["media_binding"] != session->media_binding_.load())
      return fail("session_replaced");
    // Opening a browser grants reciprocal access. Only the normal file
    // window may do that after the user reviews the existing consent flow.
    if (!FileTransferGranted(id, session)) return fail("consent_required");
    if (!transfers_.BrowserSupported(id)) return fail("browser_unsupported");
    if (action == "check") return R"({"ok":true})";
    if (action == "result") {
      if (!request || command.value("request_id", Json{}) != request ||
          command["media_binding"] != session->agent_browser_binding_) return fail("stale_request");
      auto result = browser.TakeResult(id, request);
      if (result.is_null()) return R"({"ok":true,"pending":true})";
      request = 0;
      if (!result.is_object() || result.value("ok", Json{}) != true) return fail("browser_failed");
      if (!result.contains("entries")) return R"({"ok":true,"created":true})";
      const auto offset = command.value("offset", Json{}), limit = command.value("limit", Json{});
      if (!offset.is_number_unsigned() || !limit.is_number_unsigned() || limit < 1 || limit > 100 ||
          offset > 1000000 || !result["entries"].is_array()) return fail("invalid_request");
      auto& rows = result["entries"];
      Json page{{"ok", true}, {"path", result.value("path", Json{})}, {"parent", result.value("parent", Json{})},
                {"total", rows.size()}, {"entries", Json::array()}};
      size_t index = offset.get<size_t>();
      while (index < rows.size() && page["entries"].size() < limit.get<size_t>())
        page["entries"].push_back(std::move(rows[index++]));
      if (index < rows.size()) page["next_offset"] = index;
      return page.dump(-1, ' ', false, Json::error_handler_t::replace);
    }
    if (action == "transfers") {
      Json tasks = Json::array();
      using Status = FileTransferState::FileTransferStatus;
      for (const auto& info : transfers_.BrowserTransfers(id)) {
        if (tasks.size() >= 100) break;
        tasks.push_back({{"id", info.file_id}, {"name", info.file_name}, {"size", info.file_size},
            {"direction", info.receiving ? "download" : "upload"}, {"transferred", info.sent_bytes},
            {"status", info.status == Status::Completed ? "completed" :
                       info.status == Status::Cancelled ? "cancelled" :
                       info.status == Status::Failed ? "failed" : info.paused ? "paused" :
                       info.status == Status::Queued ? "queued" :
                       info.status == Status::Cancelling ? "cancelling" : "active"}});
      }
      return Json{{"ok", true}, {"tasks", std::move(tasks)}}.dump(-1, ' ', false, Json::error_handler_t::replace);
    }
    Json op{{"op", action}, {"local", false}, {"path", command.value("path", Json{})}};
    if (action == "mkdir") op["name"] = command.value("name", Json{});
    if (action == "upload" || action == "download") {
      op = {{"op", "copy"}, {"download", action == "download"},
            {"paths", Json::array({command.value("path", Json{})})},
            {"destination", command.value("destination", Json{})}};
      return FileTransferCommand(id, op.dump());
    }
    if (action != "list" && action != "mkdir") return fail("unsupported");
    if (request) browser.CancelList(id, std::exchange(request, 0));
    const auto answer = FileTransferCommand(id, op.dump());
    const auto parsed = Json::parse(answer);
    if (parsed.value("ok", false)) {
      request = parsed.at("id").get<uint32_t>();
      session->agent_browser_binding_ = command.at("media_binding").get<uint64_t>();
    }
    return answer;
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
#ifdef __APPLE__
      if (session.true_color_444_) core_detail::PrepareSdr444Metal();
#endif
      auto bridge = std::make_shared<core_detail::CoreVideoBridge>(
          session.remote_id_, video_cb_mutex_, video_cb_fn_,
          video_cb_user_data_);
#ifdef _WIN32
      bridge->SetWindowsSink(windows_sink_);
#endif
      bridge->SetHdrOutputEnabled(session.hdr_enabled_);
      session.SetVideoRenderer(std::move(bridge));
    }
  }

  static void ApplyWatchRequest(RemoteSession& session, bool watch_only) {
    if (!watch_only) return;
    session.RevokeClipboardFileOffer();
    session.watch_only_.store(true);
    session.view_only_locked_.store(false);
    session.control_mouse_ = false;
    session.enable_mouse_control_ = false;
  }

  int SendSessionControl(const RemoteSession& session, const std::string& message) {
    std::shared_lock lock(remote_sessions_mutex_);
    if (!session.peer_ || session.closing_) return -1;
    return MiniRtcSendReliableDataFrame(session.peer_, message.data(), message.size(),
                                        session.control_data_label_.c_str());
  }

  int SendSessionAction(const RemoteSession& session, const RemoteAction& action) {
    return SendSessionControl(session, action.to_json());
  }

  // UI-thread host state. A new admission must receive a complete first
  // sample even if it reuses a previous controller's textual ID.
  struct CursorDelivery {
    uint64_t ticket = 0;
    bool accepts_images = false;
    bool motion = false;
    int display = -1;
    // The viewer can attach its virtual surface after the first image.
    bool initial_sprite = true;
    std::chrono::steady_clock::time_point sprite_repeat{};
    CursorState sent{};
    std::chrono::steady_clock::time_point heartbeat{};
    std::chrono::steady_clock::time_point retry_at{};
  };

  void BroadcastHostCursor() {
    if (!screen_capturer_is_started_ || devices_.IsHostScreenLocked() ||
        !IncomingAssistanceAllowed()) {
      cursor_deliveries_.clear();
#if defined(_WIN32) || defined(__APPLE__)
      cursor_motion_.Pause();
#endif
      return;
    }
    bool images = false;
    {
      std::shared_lock lock(connection_status_mutex_);
      std::erase_if(cursor_deliveries_, [&](const auto& entry) {
        return !incoming_sessions_.Find(entry.first, entry.second.ticket) ||
               !incoming_sessions_.WantsVideo(entry.first) ||
               incoming_sessions_.Display(entry.first) < 0;
      });
      for (const auto& [id, session] : incoming_sessions_.rows()) {
        if (!session.video || session.ActiveDisplay() < 0 || id.find("web") != std::string::npos ||
            (managed_host_frontend_ && !id.starts_with("lan/"))) continue;
        auto& delivery = cursor_deliveries_[id];
        delivery.ticket = session.ticket;
        delivery.accepts_images = cursor_image_controllers_.contains(id);
#if defined(_WIN32) || defined(__APPLE__)
        const bool fast_motion = cursor_motion_controllers_.contains(id) &&
            (session.display_binding || std::any_of(last_display_resolutions_.begin(), last_display_resolutions_.end(),
                [&](const DisplayResolutionInfo& info) {
                  if (info.display_id != session.display) return false;
                  return info.is_virtual.value_or(false) ||
                      (!info.display_key.empty() && std::any_of(
                          session_virtual_leases_.begin(), session_virtual_leases_.end(),
                          [&](const auto& lease) {
                            return !lease.releasing && lease.key == info.display_key;
                          }));
                }));
        if (delivery.display != session.display || delivery.motion != fast_motion) {
          delivery.display = session.display;
          delivery.motion = fast_motion;
          delivery.heartbeat = {};
          delivery.sent = {};
          delivery.sprite_repeat = {};
          delivery.initial_sprite = true;
        }
#endif
        images |= delivery.accepts_images;
      }
    }
#if defined(_WIN32) || defined(__APPLE__)
    std::vector<CursorMotion::Target> motion;
    for (const auto& [id, delivery] : cursor_deliveries_) {
      if (delivery.motion && delivery.display >= 0 && delivery.display < 32)
        motion.push_back({id, delivery.ticket, delivery.display});
    }
#ifdef __APPLE__
    // Each ScreenCaptureKit stream independently applies showsCursor.
    std::erase_if(motion, [this](const CursorMotion::Target& target) {
      return devices_.CaptureCursorEmbeddedOn(target.display);
    });
#endif
    if (motion.empty()) {
      cursor_motion_.Pause();
    } else {
      cursor_motion_.Update(devices_.display_info_list(), std::move(motion), host_cursor_sequence_,
          [this](const CursorMotion::Target& t, const mobile_cursor::Position& packet) {
            {
              std::shared_lock lock(connection_status_mutex_);
              if (!incoming_sessions_.Find(t.id, t.ticket) ||
                  !incoming_sessions_.WantsVideo(t.id) ||
                  incoming_sessions_.Display(t.id) != t.display ||
                  !cursor_motion_controllers_.contains(t.id)) return false;
            }
            return SendControllerDataUnreliable(t.id, packet.data(), packet.size(), kDataStream) == 0;
          });
    }
#endif
    if (cursor_deliveries_.empty()) return;
    if (!host_cursor_) host_cursor_.emplace();
    CursorState sample{};
    if (!host_cursor_->Sample(devices_.display_info_list(), selected_display_.load(),
                              &sample, images ? &host_cursor_image_ : nullptr)) {
      sample.render_mode = CursorRenderMode::unknown;
      if (sample.hidden_reason == CursorHiddenReason::unspecified)
        sample.hidden_reason = CursorHiddenReason::sampling_failed;
    }
#ifdef __APPLE__
    // ScreenCaptureKit publishes its completed showsCursor configuration.
    // Windows supplies per-frame metadata directly from the captured output.
    if (sample.visible && devices_.CaptureCursorEmbeddedOn(sample.display_id)) {
      sample.render_mode = CursorRenderMode::embedded;
      sample.visible = false;
      sample.shape = RemoteCursorShape::none;
      sample.image_hash = 0;
    }
#endif
    const auto now = std::chrono::steady_clock::now();
    for (auto& [id, delivery] : cursor_deliveries_) {
      if (now < delivery.retry_at) continue;
      const bool refresh = TakeCursorPositionRefresh(id);
      CursorState state = sample;
      // Windows and macOS have one OS pointer. Do not warp a sibling
      // viewer to this display's normalized coordinates, or infer game
      // capture just because the pointer is on the other screen.
      if (delivery.display >= 0 && state.position_valid &&
          state.display_id != delivery.display) {
        state = {};
        state.display_id = -1;
        state.render_mode = CursorRenderMode::hidden;
        state.shape = RemoteCursorShape::none;
      }
      if (!delivery.accepts_images) state.image_hash = 0;
      if (delivery.motion) state.position_update = false;
      const bool resend = delivery.motion && state.image_hash &&
          delivery.sprite_repeat != std::chrono::steady_clock::time_point{} &&
          now >= delivery.sprite_repeat;
      if (!refresh && !resend && now < delivery.heartbeat &&
          SameCursorAppearance(delivery.sent, state)) continue;
      if (!delivery.motion && !refresh && state.position_update) {
        std::lock_guard lock(remote_pointer_input_mutex_);
        const auto it = last_remote_pointer_input_time_.find(id);
        if (it != last_remote_pointer_input_time_.end() &&
            now - it->second < std::chrono::milliseconds(150)) state.position_update = false;
      }
      state.seq = ++host_cursor_sequence_;
      RemoteAction action{};
      action.type = ControlType::cursor_state;
      action.cs = state;
      // The mouse stream can open before the viewer commits Connected. The
      // first negotiated mode refresh must also seed its bitmap cache.
      if (state.image_hash && (refresh || resend || state.image_hash != delivery.sent.image_hash))
        action.cursor_image_rgba_rle_b64.swap(host_cursor_image_);
      const auto wire = action.to_json();
      if (!action.cursor_image_rgba_rle_b64.empty())
        action.cursor_image_rgba_rle_b64.swap(host_cursor_image_);
      if (SendControllerData(id, wire.data(), wire.size(), mouse_label_.c_str()) == 0) {
        if (delivery.motion && state.image_hash && !host_cursor_image_.empty()) {
          if (delivery.initial_sprite) {
            delivery.initial_sprite = false;
            delivery.sprite_repeat = now + std::chrono::seconds(1);
          } else if (resend) {
            delivery.sprite_repeat = {};
          }
        }
        delivery.sent = state;
        delivery.heartbeat = now + std::chrono::milliseconds(500);
      } else {
        delivery.sent = {};
        delivery.heartbeat = {};
        delivery.retry_at = now + std::chrono::milliseconds(100);
      }
    }
  }

  // One projection per connection. The peer callback owns the decoded RGBA
  // cache. Encode a payload for Flutter only when a different bitmap arrives.
  struct SessionCursor {
    uint64_t binding = 0;
    CursorState state = InitialCursor();
    uint64_t image_seq = 0;
    std::string image_b64;
    bool relative = false;
    std::optional<CursorMode> preference;
    std::optional<CursorMode> sent_mode;
    std::optional<CursorMode> attempted_mode;
    std::chrono::steady_clock::time_point next_mode_request{};

    // The caller holds remote_cursor_state_mutex_ and samples the clock after
    // acquiring it, so a transport update cannot be newer than the UI tick.
    bool UpdateLocked(RemoteSession& session, uint64_t now) {
      const bool previous_relative = relative;
      relative = session.supports_relative_mouse_.load();
      const int ack = session.cursor_mode_ack_.load(std::memory_order_acquire);
      const bool acknowledged_embedded = sent_mode &&
          ack == EncodeCursorModeAck(*sent_mode, true);
      auto& presentation = session.cursor_presentation_;
      const auto& received = session.remote_cursor_state_;
      CursorState next = InitialCursor(acknowledged_embedded);
      if (session.remote_cursor_state_received_ && presentation.HasFreshSample(now)) {
        if (received.render_mode == CursorRenderMode::unknown) {
          // Preserve the last valid appearance across short sampling failures.
          next = state;
        } else {
          next = received;
          if (next.render_mode == CursorRenderMode::legacy) {
            if (acknowledged_embedded) next = InitialCursor(true);
            else next.render_mode = next.visible ? CursorRenderMode::separate
                                                : CursorRenderMode::unknown;
          }
          if (next.render_mode == CursorRenderMode::hidden &&
              (next.hidden_reason == CursorHiddenReason::no_pointing_device ||
               next.hidden_reason == CursorHiddenReason::system_hidden)) {
            next.shape = presentation.Resolve(now, session.remote_platform_atomic_.load());
            next.visible = next.shape != RemoteCursorShape::none;
            if (next.visible) next.render_mode = CursorRenderMode::separate;
          }
        }
      }
      if (!next.visible || next.render_mode == CursorRenderMode::embedded ||
          next.render_mode == CursorRenderMode::hidden) {
        next.visible = false;
        next.shape = RemoteCursorShape::none;
        next.image_hash = 0;
      }
      if (next.image_hash && next.image_hash != state.image_hash) {
        const auto it = session.remote_cursor_images_.find(next.image_hash);
        if (it == session.remote_cursor_images_.end()) {
          // Metadata may precede the reliable bitmap. Recheck on the next tick.
          next.image_hash = 0;
        } else {
          const auto& image = it->second;
          next.image_width = image.width;
          next.image_height = image.height;
          next.hotspot_x = image.hotspot_x;
          next.hotspot_y = image.hotspot_y;
          next.image_scale = image.scale;
          image_b64.resize(4 * ((image.rgba.size() + 2) / 3) + 1);
          const int bytes = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(image_b64.data()),
              image.rgba.data(), static_cast<int>(image.rgba.size()));
          image_b64.resize(bytes);
        }
      }
      if (state.image_hash != next.image_hash) {
        ++image_seq;
        if (!next.image_hash) image_b64.clear();
      }
      if (SameCursorAppearance(state, next)) return previous_relative != relative;
      state = next;
      return true;
    }

    nlohmann::json ToJson() const {
      nlohmann::json cursor;
      // A custom bitmap supplements shapes that have no local equivalent.
      cursor["shape"] = state.image_hash ? "custom" : CursorShapeName(state.shape);

      cursor["visible"] = state.visible;
      cursor["render_mode"] = CursorRenderModeName(state.render_mode);
      cursor["embedded"] = state.render_mode == CursorRenderMode::embedded;
      cursor["hidden_by_host"] = CursorHiddenByHost(state);
      cursor["image_seq"] = image_seq;
      cursor["image_b64"] = image_b64;
      cursor["image_width"] = state.image_hash ? state.image_width : 0;
      cursor["image_height"] = state.image_hash ? state.image_height : 0;
      cursor["image_scale"] = state.image_hash ? state.image_scale : 1.0f;
      cursor["hotspot_x"] = state.image_hash ? state.hotspot_x : 0;
      cursor["hotspot_y"] = state.image_hash ? state.hotspot_y : 0;
      return cursor;
    }
  };

  SessionCursor& SessionCursorFor(const RemoteSession& session) {
    auto& cursor = session_cursors_[session.remote_id_];
    const auto binding = session.media_binding_.load();
    if (cursor.binding != binding) {
      cursor = {};
      cursor.binding = binding;
    }
    return cursor;
  }

  static bool SendCursorModeLocked(RemoteSession& session, SessionCursor& cursor,
                                   CursorMode mode) {
    if (!session.peer_ || session.closing_) return false;
    if (cursor.sent_mode == mode) {
      const int ack = session.cursor_mode_ack_.load(std::memory_order_acquire);
      if (ack == EncodeCursorModeAck(mode, false) || ack == EncodeCursorModeAck(mode, true))
        return true;
    }
    const auto now = std::chrono::steady_clock::now();
    if (cursor.attempted_mode == mode && now < cursor.next_mode_request)
      return cursor.sent_mode == mode;
    cursor.attempted_mode = mode;
    cursor.next_mode_request = now + std::chrono::seconds(1);
    RemoteAction action{};
    action.type = ControlType::cursor_mode_request;
    action.cursor_mode = mode;
    const auto message = action.to_json();
    const int result = MiniRtcSendReliableDataFrame(session.peer_, message.data(),
        message.size(), session.control_data_label_.c_str());
    if (result != 0) return false;
    cursor.sent_mode = mode;
    return true;
  }

  void PollRemoteCursors() {
    std::shared_lock lock(remote_sessions_mutex_);
    std::erase_if(session_cursors_, [&](const auto& entry) {
      const auto it = remote_sessions_.find(entry.first);
      return it == remote_sessions_.end() || !it->second || it->second->closing_ ||
             it->second->connection_status_ != MiniRtcConnectionConnected;
    });
    for (const auto& [id, session] : remote_sessions_) {
      if (!session || session->closing_ || session->connection_status_ != MiniRtcConnectionConnected)
        continue;
      if (session->media_paused_for_file_only_) continue;
      auto& cursor = SessionCursorFor(*session);
      if (session->supports_cursor_modes_ && !session->watch_only_ && !session->view_only_locked_) {
        if (!cursor.preference) cursor.preference = static_cast<CursorMode>(
            config_center_->GetDeviceCursorMode(session->device_preference_key_));
        // The user's choice applies to every output, virtual ones included.
        // The host reports whether it had to embed the cursor after all.
        SendCursorModeLocked(*session, cursor, *cursor.preference);
      }
      std::lock_guard cursor_lock(session->remote_cursor_state_mutex_);
      const bool was_hidden = CursorHiddenByHost(cursor.state);
      if (cursor.UpdateLocked(*session, SDL_GetTicks())) {
        if (was_hidden && !CursorHiddenByHost(cursor.state) &&
            relative_input_binding_ == cursor.binding) relative_input_binding_ = 0;
        BumpVersion();
      }
    }
  }

  void SyncVideoSubscriptions() {
    const auto now = std::chrono::steady_clock::now();
    std::shared_lock lock(remote_sessions_mutex_);
    for (const auto& [_, s] : remote_sessions_) {
      if (!s->peer_ || s->closing_ || !s->connection_established_ ||
          s->connection_status_ != MiniRtcConnectionConnected) continue;
      if (!s->preview_subscription_supported_) {
        std::lock_guard settings_lock(s->video_settings_mutex_);
        if (!s->preview_subscription_supported_) SyncLiveVideoSettingsLocked(*s, s->peer_);
        continue;
      }
      if (s->hdr_enabled_ && s->hdr_request_id_ && !s->media_paused_for_file_only_) {
        const auto renderer = std::static_pointer_cast<core_detail::CoreVideoBridge>(s->GetVideoRenderer());
        const auto video = renderer ? renderer->MediaOutput() : core_detail::CoreVideoBridge::Output{};
        // The stream deadline measures negotiation, not visibility. The
        // native plane is intentionally hidden while menus or stats cover
        // it. Only a renderer failure may reject an established PQ input.
        if (video.hdr_input && video.decoded_bits == 10) {
          s->hdr_wait_since_ = {};
        } else if (s->hdr_wait_since_ == std::chrono::steady_clock::time_point{}) {
          s->hdr_wait_since_ = now;
        } else if (now - s->hdr_wait_since_ > std::chrono::seconds(6)) {
          const auto* status = s->hdr_status_.load();
          SetHdr(*s, false, status ? status : "hdr_stream_unavailable");
          BumpVersion();
        }
      }
      const bool dirty = s->preview_needs_sync_.exchange(false);
      const bool acknowledged = s->preview_ack_.load() == s->preview_request_ && s->preview_accepted_;
      if (!dirty && (acknowledged || now - s->preview_request_at_ < std::chrono::seconds(5))) continue;
      // Smart mode on a relay demands an economical stream. The saved preset,
      // frame rate and cap are only read, so a direct path restores them.
      const bool relay_throttled = RelayQuality::Throttled(*s);
      const auto preset = relay_throttled ? RelayQuality::kPreset
          : ClampVideoQualityPreset(s->video_quality_preset_.load());
      constexpr bool adaptive = false;
      int raw_fps;
      int fps;
      {
        std::lock_guard settings_lock(s->video_settings_mutex_);
        raw_fps = s->requested_video_frame_rate_;
        const int tier = IsValidVideoFrameRate(raw_fps)
            ? raw_fps : NearestVideoFrameRateTier(raw_fps);
        fps = NegotiatedVideoFrameRate(tier, s->high_fps_supported_);
      }
      if (relay_throttled) {
        fps = std::min(fps, RelayQuality::kFrameRate);
        raw_fps = std::min(raw_fps, RelayQuality::kFrameRate);
      }
      auto demand = PreviewSubscription::Interactive(VideoQualityPresetWireQuality(preset), fps,
          EffectiveDegradationPreference(fps, std::optional<bool>(adaptive)),
          s->audio_capture_button_pressed_);
      demand.adaptive_resolution = adaptive;
      if (s->high_fps_supported_ && IsValidCustomVideoFrameRate(raw_fps) &&
          raw_fps != fps) {
        demand.custom_frame_rate = raw_fps;
      }
      demand.hdr = s->hdr_enabled_.load(std::memory_order_relaxed);
      if (s->preview_bandwidth_supported_) {
        const int cap = s->video_bitrate_cap_bps_.load();
        demand.max_bitrate_bps = BitrateCapPreset::WireCapBpsForPeer(
            relay_throttled ? RelayQuality::BitrateCapBps(cap) : cap, s->high_bitrate_supported_);
      }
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
        const bool custom = !relay_throttled && s->custom_bitrate_enabled_.load();
        if (custom) demand.quality = VideoQualityPresetWireQuality(VideoQualityPreset::kOriginal);
        const auto size = custom ? s->custom_video_size_.load() : 0;
        const auto [w, h] = VideoSubscriptionBound(
            custom ? VideoQualityPreset::kOriginal : preset, width, height,
            size >> 16, size & 0xffff, s->remote_platform_atomic_ == HostPlatform::Android);
        demand.width = w;
        demand.height = h;
      }
      // Do not carry HDR, custom FPS, resolution or encoder settings into
      // a pause. Older hosts validate these even for a zero-FPS request.
      if (s->media_paused_for_file_only_) demand = PreviewSubscription{};
      demand.request_id = ++s->preview_request_;
      if (!demand.request_id) demand.request_id = ++s->preview_request_;
      s->hdr_request_id_ = demand.hdr.value_or(false) ? demand.request_id : 0;
      auto fields = demand.ToJson();
      fields["watch_only"] = s->watch_only_.load(std::memory_order_relaxed) ||
                             s->view_only_locked_.load(std::memory_order_relaxed);
      const auto message = fields.dump();
      s->preview_request_at_ = now;
      if (MiniRtcSendReliableDataFrame(s->peer_, message.data(), message.size(),
                                     s->control_data_label_.c_str()) == 0)
        s->preview_requested_ = std::move(demand);
    }
  }

  void ObserveClipboard(uint64_t change) {
    clipboard_.ObserveClipboard(change);
    clipboard_baseline_ = change;
    clipboard_read_attempts_ = 0;
  }

  void ReadClipboardChange(uint64_t change) {
    if (change != clipboard_retry_change_) {
      clipboard_retry_change_ = change;
      clipboard_read_attempts_ = 0;
    }
    if (clipboard_.HandleLocalUpdate(true) || ++clipboard_read_attempts_ >= 6)
      ObserveClipboard(change);
  }

  void SetClipboardAllowed(RemoteSession& session, bool allowed) {
    if (session.clipboard_allowed_.exchange(allowed) != allowed) {
      ++session.input_generation_;
      if (allowed) ObserveClipboard(Clipboard::ChangeCount());
    }
  }

  void SetClipboardFocus(const std::shared_ptr<RemoteSession>& session, bool focused) {
    const auto previous = clipboard_focus_.lock();
    if (!focused && previous != session) return;
    if (previous && (!focused || previous != session)) SetClipboardAllowed(*previous, false);
    if (!focused) {
      if (previous && previous->clipboard_requested_.load() &&
          InteractiveSessionReady(previous)) {
        last_clipboard_viewer_ = previous;
        last_clipboard_blur_count_ = Clipboard::ChangeCount();
      } else {
        last_clipboard_viewer_.reset();
      }
      clipboard_focus_.reset();
      return;
    }
    const bool same_viewer = last_clipboard_viewer_.lock() == session;
    const uint64_t blur_count = last_clipboard_blur_count_;
    last_clipboard_viewer_.reset();
    clipboard_focus_ = session;
    const bool allow =
        !session->media_paused_for_file_only_ && session->clipboard_requested_.load() && InteractiveSessionReady(session);
    SetClipboardAllowed(*session, allow);
    if (allow && same_viewer) {
      const auto current = Clipboard::ChangeCount();
      if (current != blur_count) {
        ObserveClipboard(blur_count);
        ReadClipboardChange(current);
      }
    }
  }

  void TickSessionClipboard() {
    if (!clipboard_available_) return;
    const auto now = std::chrono::steady_clock::now();
    if (now < next_clipboard_poll_) return;
    const auto viewer = clipboard_focus_.lock();
    if (viewer && viewer->clipboard_allowed_ && !InteractiveSessionReady(viewer)) SetClipboardFocus(viewer, false);
    bool sharing = viewer && viewer->clipboard_allowed_;
    if (!sharing) {
      std::shared_lock lock(connection_status_mutex_);
      for (const auto& [id, entry] : incoming_sessions_.rows()) {
        if (entry.clipboard_grant) { sharing = true; break; }
      }
    }
    // Sample the cheap OS change counter sooner during sharing. Expensive
    // payload reads still happen only on a new local copy.
    next_clipboard_poll_ = now + std::chrono::milliseconds(sharing ? 32 : 150);
    const auto change = Clipboard::ChangeCount();
    if (!sharing) ObserveClipboard(change);
    else if (change != clipboard_baseline_) ReadClipboardChange(change);
    clipboard_.ApplyPendingRemoteText();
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
  AppLock app_lock_;
#ifdef _WIN32
  bool shared_gui_eligible_ = false;
  bool shared_gui_change_pending_ = false;
  AppLock::Clock::time_point next_shared_gui_poll_{};
#endif
  // Guarded by account_state_mutex_, including account generation changes.
  std::deque<std::pair<uint64_t, std::function<nlohmann::json()>>> device_actions_;
  nlohmann::json device_action_results_;
#if defined(_WIN32) || defined(__APPLE__)
  std::mutex shell_viewports_mutex_;
  std::unordered_map<void*, std::shared_ptr<ShellViewport>> shell_viewports_;
  core_detail::HostFileDrop host_file_drop_;
#endif
  bool clipboard_available_ = false;
  std::weak_ptr<RemoteSession> clipboard_focus_;
  // The stream that last had focus, including while a local window has it.
  std::weak_ptr<RemoteSession> clipboard_stream_focus_;
  uint32_t next_automation_request_ = 0;
  std::weak_ptr<RemoteSession> last_clipboard_viewer_;
  uint64_t last_clipboard_blur_count_ = 0;
  uint64_t clipboard_baseline_ = 0;
  uint64_t clipboard_retry_change_ = 0;
  unsigned clipboard_read_attempts_ = 0;
  std::chrono::steady_clock::time_point next_clipboard_poll_{};
  bool sdl_inited_ = false;
  bool proxy_rebuild_deferred_ = false;
  core_detail::LocalPreferencesRuntime local_preferences_{app_version_};
  std::weak_ptr<RemoteSession> gamepad_view_;
  pad::Sender gamepad_sender_;
  std::weak_ptr<RemoteSession> foreground_input_target_;
  // The Flutter viewport knows whether it is actually locked, including
  // temporary Alt releases. Keep the old cursor heuristic for older viewers.
  uint64_t capture_binding_ = 0;
  bool pointer_captured_ = false;
  uint64_t relative_input_binding_ = 0;
  std::optional<CursorStateProvider> host_cursor_;
  std::string host_cursor_image_;
  std::atomic<uint32_t> host_cursor_sequence_{0};
#if defined(_WIN32) || defined(__APPLE__)
  CursorMotion cursor_motion_;
#endif
  std::unordered_map<std::string, CursorDelivery> cursor_deliveries_;
  std::unordered_map<std::string, SessionCursor> session_cursors_;
  // Optional display name supplied with a connect request, keyed by session
  // remote_id_, preferred over raw host names in session snapshots.
  std::unordered_map<std::string, std::string> session_display_names_;
  std::unordered_map<std::string, bool> cloud_watch_requests_;
  std::set<std::string> dismissed_sessions_;
  std::set<std::string> confirming_display_sources_;
  std::string last_incoming_confirmations_json_;
  std::string last_password_change_error_;
  std::string last_host_credentials_digest_;
  struct FileTransferGrant {
    std::weak_ptr<RemoteSession> session;
    std::weak_ptr<PeerEventHandler> peer;
    uint64_t generation;
  };
  std::unordered_map<std::string, FileTransferGrant> file_transfer_grants_;
  std::atomic<uint64_t> state_version_{1};
  std::chrono::steady_clock::time_point last_bump_{};
  uint64_t next_microphone_input_probe_ = 0;
  const char* microphone_input_error_ = nullptr;

  std::shared_ptr<std::mutex> video_cb_mutex_ = std::make_shared<std::mutex>();
#ifdef _WIN32
  std::shared_ptr<FarlinkWindowsVideoSink> windows_sink_ =
      std::make_shared<FarlinkWindowsVideoSink>();
#endif
  std::shared_ptr<FarlinkVideoFrameCallback> video_cb_fn_ =
      std::make_shared<FarlinkVideoFrameCallback>(nullptr);
  std::shared_ptr<void*> video_cb_user_data_ = std::make_shared<void*>(nullptr);
};

}  // namespace crossdesk

struct FarlinkCore {
  std::unique_ptr<crossdesk::FarlinkCoreEngine> engine;
};

namespace {
std::mutex shell_core_mutex;
std::set<FarlinkCore*> shell_cores;
}

extern "C" {

uint32_t farlink_core_abi_version(void) { return FARLINK_CORE_ABI_VERSION; }

FarlinkCore* farlink_core_create(const char* app_version) {
  auto* handle = new FarlinkCore();
  handle->engine = std::make_unique<crossdesk::FarlinkCoreEngine>(
      app_version && app_version[0] ? app_version : CROSSDESK_VERSION);
  {
    std::lock_guard lock(shell_core_mutex);
    shell_cores.insert(handle);
  }
  return handle;
}

int32_t farlink_core_start(FarlinkCore* core) {
  return (core && core->engine) ? core->engine->Start() : -1;
}

void farlink_core_tick(FarlinkCore* core, int32_t lan_visible) {
  if (core && core->engine) core->engine->Tick(lan_visible != 0);
}

int32_t farlink_core_pump_microphone(FarlinkCore* core) {
  return core && core->engine && core->engine->PumpMicrophone();
}

void farlink_core_destroy(FarlinkCore* core) {
  {
    std::lock_guard lock(shell_core_mutex);
    shell_cores.erase(core);
  }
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

int32_t farlink_core_connect_profile(
    FarlinkCore* core, const char* remote_id, const char* password,
    int32_t remember_password, int32_t view_only, int32_t ip_family, int32_t true_color) {
  if (!core || !core->engine || !remote_id || true_color < -1 || true_color > 1) return -1;
  return core->engine->ConnectDevice(remote_id, password ? password : "",
      remember_password != 0, view_only != 0, {}, false, ip_family,
      true_color < 0 ? std::nullopt : std::optional<bool>{true_color != 0});
}

char* farlink_core_connect_lan_profile(
    FarlinkCore* core, const char* address, uint32_t port, const char* password,
    int32_t remember_password, const char* saved_device_id, int32_t view_only,
    int32_t ip_family, int32_t true_color) {
  if (!core || !core->engine || !address || true_color < -1 || true_color > 1) return nullptr;
  const auto id = core->engine->ConnectLanEndpoint(
      address, port, password ? password : "", remember_password != 0,
      saved_device_id ? saved_device_id : "", view_only != 0, {}, false, ip_family,
      true_color < 0 ? std::nullopt : std::optional<bool>{true_color != 0});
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

char* farlink_core_inspect_server_cert_json(FarlinkCore* core, const char* host, int32_t port) {
  if (!core || !core->engine) return nullptr;
  return crossdesk::DuplicateString(core->engine->InspectServerCertificateJson(host ? host : "", port));
}

char* farlink_core_trust_server_cert_json(FarlinkCore* core, const char* request_json) {
  if (!core || !core->engine) return nullptr;
  return crossdesk::DuplicateString(core->engine->TrustServerCertJson(request_json ? request_json : ""));
}

int32_t farlink_core_clear_trusted_server_cert(FarlinkCore* core) {
  return core && core->engine ? core->engine->ClearServerCert() : -1;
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
  // Retain the exported ABI for older frontends. Capture is automatic only.
  return enabled ? -2 : 0;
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

int32_t farlink_core_session_set_super_screen(FarlinkCore* core,
                                              const char* remote_id,
                                              int32_t enabled,
                                              int32_t width,
                                              int32_t height,
                                              int32_t fps) {
  if (!core || !core->engine || !remote_id ||
      (enabled != 0 && enabled != 1)) return -1;
  return core->engine->SessionSetSuperScreen(
      remote_id, enabled != 0, width, height, fps);
}

char* farlink_core_files_command_json(FarlinkCore* core, const char* remote_id,
                                      const char* command_json) {
  if (!core || !core->engine || !remote_id || !command_json) return nullptr;
  return crossdesk::DuplicateString(core->engine->FileTransferCommand(remote_id, command_json));
}

int32_t farlink_core_shell_drag_view(FarlinkCore* core, void* view, const char* command_json) {
  std::lock_guard lock(shell_core_mutex);
  return shell_cores.contains(core) ? core->engine->ShellDragView(view, command_json) : -1;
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

#ifdef _WIN32
void farlink_core_set_windows_video_sink(FarlinkCore* core, FarlinkVideoFrameCallback fallback,
                                         void* user_data, FarlinkWindowsVideoSink sink) {
  if (core && core->engine) core->engine->SetWindowsVideoSink(fallback, user_data, sink);
}
#endif

void farlink_core_send_mouse(FarlinkCore* core, const char* remote_id,
                             int32_t action_flag, float norm_x, float norm_y,
                             float dx, float dy, float wheel_y) {
  if (core && core->engine && remote_id) {
    core->engine->SendMouse(remote_id, action_flag, norm_x, norm_y, dx, dy,
                            wheel_y);
  }
}

void farlink_core_send_relative_mouse(FarlinkCore* core, const char* remote_id,
                                      double dx, double dy) {
  if (core && core->engine && remote_id)
    core->engine->SendRelativeMouse(remote_id, dx, dy);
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

int32_t farlink_core_app_lock(FarlinkCore* core, int32_t action,
                              const char* current_password, const char* new_password,
                              int32_t idle_minutes, int32_t lock_on_start) {
  if (!core || !core->engine) return -1;
  return core->engine->AppLockCommand(action, current_password, new_password,
                                      idle_minutes, lock_on_start);
}

}  // extern "C"

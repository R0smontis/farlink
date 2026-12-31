#include "audio_output_trim.h"
#include "features/devices/session_device_manager.h"

#ifdef __APPLE__
#include "platform/macos/input/mouse/mouse_capturer.h"
#include "platform/macos/input/keyboard/keyboard_capturer.h"
#endif

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_timer.h>

#include <display_stream_id.h>
#include <remote_action.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <shared_mutex>
#include <system_error>
#include <utility>

#include "app/launch_options.h"
#include "device_controller_factory.h"
#include "screen_capturer_factory.h"
#include "platform.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"
#include "speaker_capturer_factory.h"
#if defined(__linux__) && !defined(__OHOS__)
#include "platform/linux/screen_capturer/screen_capturer_linux.h"
#endif
#ifdef __APPLE__
#include <string_view>

#include "platform/macos/screen_capturer/screen_capturer_sck.h"
#include "platform/macos/virtual_display/mac_headless_display_options.h"
#endif
#ifdef _WIN32
#include <nlohmann/json.hpp>
#include "platform/windows/screen_capturer/capture_metrics.h"
#include "platform/windows/screen_capturer/display_label.h"
#include "platform/windows/screen_capturer/screen_capturer_win.h"
#include "service_host.h"
#include "platform/windows/input/wheel_target.h"
#endif

namespace crossdesk {
namespace {

constexpr uint64_t kCaptureResumeKeyFrameGapMs = 500;

// Playback queue latency budget. SDL3 audio streams queue input bytes without
// any inherent bound, so every millisecond of producer/consumer imbalance —
// network burst, decoding hiccup, machine suspend — would otherwise become
// permanent extra audio latency: sound drifts behind the video and never
// catches up. The cap below bounds worst-case queued playback latency at
// 150 ms of PCM. Combined with the receive jitter buffer's 30-60 ms target,
// end-to-end network+playback audio latency stays inside roughly 180 ms even
// in the worst case, and typical LAN operation sits far below that. When the
// backlog exceeds the cap the oldest PCM is dropped in 10 ms frames, so the
// stream stays glitch-minimal while latency returns to the budget instead of
// accumulating unboundedly.
//
// Decoded Opus arrives as exactly one 10 ms 48 kHz s16 frame per push:
// 960 bytes mono or 1920 bytes stereo — negotiated per session through
// a=x-minirtc-audio-stereo, so a peer's channel count never changes
// mid-session. The playback stream's input format is created to match.
constexpr int kAudioSampleRate = 48000;
constexpr int kAudioMonoFrameBytes = 960;    // 10 ms s16 mono
constexpr int kAudioStereoFrameBytes = 1920;  // 10 ms s16 stereo
// The Windows collector owns the event only while a sample is requested.
// Avoid both per-frame kernel calls and per-frame locks outside diagnostics.
bool CaptureMetricsEnabled(std::chrono::steady_clock::time_point now) {
#ifdef _WIN32
  return WindowsCaptureMetricsEnabled(now);
#else
  (void)now;
  return SPDLOG_ACTIVE_LEVEL <= SPDLOG_LEVEL_DEBUG;
#endif
}

// Decoded audio frame channel count: exactly one frame is pushed per
// callback, so 1920 bytes is unambiguously stereo (two batched mono frames
// never coalesce into one push — the decoder emits one frame per decode).
inline int AudioFrameChannels(size_t frame_bytes) {
  return frame_bytes == size_t(kAudioStereoFrameBytes) ? 2 : 1;
}
#if defined(_WIN32) || defined(__OHOS__) || defined(__APPLE__)
constexpr auto kKeyboardCaptureRetryDelay = std::chrono::seconds(1);
#endif


} // namespace



SessionDeviceManager::SessionDeviceManager(GuiRuntime &owner)
    : owner_(owner),
      speaker_capture_(
          [] {
            return std::unique_ptr<SpeakerCapturer>(
                SpeakerCapturerFactory().Create());
          },
          [this, send_failed = false](unsigned char *data, size_t size,
                                      const char *) mutable {
            if (owner_.SuppressSystemAudioForVoice()) return;
            MiniRtcAudioFrame frame{};
            frame.data = reinterpret_cast<const char *>(data);
            frame.size = size;
            bool failed = false;
            for (const auto& id : owner_.ConnectedControllers(GuiRuntime::Demand::audio)) {
              const int result = owner_.WithController(
                  id, [&](MiniRtcPeerPtr* peer, const std::string& wire) {
                    frame.captured_timestamp = MiniRtcGetSystemTimeMicros(peer);
                    return PeerSendAudioFrameToPeer(peer, &frame,
                                                    owner_.audio_label_.c_str(),
                                                    wire.data(), wire.size());
                  });
              if (result < 0) {
                if (!send_failed && !failed)
                  LOG_WARN("System audio send rejected: stream={}, bytes={}, result={}",
                           owner_.audio_label_, size, result);
                failed = true;
              }
            }
            send_failed = failed;
          }) {}

SessionDeviceManager::~SessionDeviceManager() {
#if defined(_WIN32) || defined(__APPLE__)
  StopAdditionalDisplays();
#endif
#if defined(__APPLE__) || defined(_WIN32)
  audio_start_.Stop(owner_.audio_delivery_mutex_);
#endif
#ifdef __APPLE__
  // The game-mode sender thread is joinable; letting it die with the
  // object would be std::terminate, and the capturer must restore the
  // cursor while the object graph is still intact.
  StopMouseCapturer();
#endif
#ifdef _WIN32
  // A removal retried after DestroyDevices still uses the provisioning state.
  if (session_virtual_thread_.joinable()) session_virtual_thread_.join();
#endif
  speaker_capture_.Shutdown();
}

#ifdef _WIN32
bool SessionDeviceManager::OwnsNativeCursor() const {
  const auto* windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_);
  return windows && windows->OwnsNativeCursor();
}
void SessionDeviceManager::SetNativeCursorPolicy(bool default_enabled, bool current_enabled) {
  owner_.host_cursor_default_ = default_enabled;
  owner_.host_cursor_preference_ = current_enabled;
  if (auto* windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_))
    windows->SetNativeCursorPolicy(default_enabled, current_enabled);
}
#endif

void SessionDeviceManager::ResetCaptureMetrics() {
  std::lock_guard<std::mutex> lock(capture_metrics_mutex_);
  ++capture_metrics_generation_;
  capture_metrics_started_ = last_capture_callback_ = {};
  capture_callbacks_ = capture_forwarded_ = 0;
  capture_secure_callbacks_ = 0;
  capture_send_errors_ = 0;
  capture_max_gap_us_ = capture_send_us_ = capture_max_send_us_ = 0;
}

uint64_t SessionDeviceManager::RecordCaptureCadence(
    std::chrono::steady_clock::time_point now, int fps,
    bool from_secure_desktop) {
  std::lock_guard<std::mutex> lock(capture_metrics_mutex_);
  if (capture_metrics_started_ == std::chrono::steady_clock::time_point{})
    capture_metrics_started_ = now;
  const auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(
                              now - capture_metrics_started_)
                              .count();
  if (elapsed_us >= 2000000) {
    if (capture_forwarded_) {
      const char* source = capture_secure_callbacks_ == 0 ? "normal_desktop"
                           : capture_secure_callbacks_ == capture_callbacks_
                               ? "secure_desktop"
                               : "mixed";
      (void)source;
      (void)fps;
#ifdef _WIN32
      LOG_INFO(
          "Capture delivery: source={} normal_callbacks={} secure_callbacks={} "
          "target_fps={} input_fps={:.2f} "
          "forwarded_fps={:.2f} callbacks={} "
          "forwarded={} send_errors={} max_callback_gap_us={} "
          "send_avg_us={} send_max_us={} window_ms={}",
          source, capture_callbacks_ - capture_secure_callbacks_,
          capture_secure_callbacks_, fps,
          capture_callbacks_ * 1000000.0 / elapsed_us,
          capture_forwarded_ * 1000000.0 / elapsed_us, capture_callbacks_,
          capture_forwarded_, capture_send_errors_,
          capture_max_gap_us_, capture_send_us_ / capture_forwarded_,
          capture_max_send_us_, elapsed_us / 1000);
#else
      LOG_DEBUG(
          "Capture delivery: source={} normal_callbacks={} secure_callbacks={} "
          "target_fps={} input_fps={:.2f} "
          "forwarded_fps={:.2f} callbacks={} "
          "forwarded={} send_errors={} max_callback_gap_us={} "
          "send_avg_us={} send_max_us={} window_ms={}",
          source, capture_callbacks_ - capture_secure_callbacks_,
          capture_secure_callbacks_, fps,
          capture_callbacks_ * 1000000.0 / elapsed_us,
          capture_forwarded_ * 1000000.0 / elapsed_us, capture_callbacks_,
          capture_forwarded_, capture_send_errors_,
          capture_max_gap_us_, capture_send_us_ / capture_forwarded_,
          capture_max_send_us_, elapsed_us / 1000);
#endif
    }
    capture_metrics_started_ = now;
    capture_callbacks_ = capture_forwarded_ = 0;
    capture_secure_callbacks_ = 0;
    capture_send_errors_ = 0;
    capture_max_gap_us_ = capture_send_us_ = capture_max_send_us_ = 0;
  }
  if (last_capture_callback_ != std::chrono::steady_clock::time_point{}) {
    capture_max_gap_us_ =
        std::max<int64_t>(capture_max_gap_us_,
                          std::chrono::duration_cast<std::chrono::microseconds>(
                              now - last_capture_callback_)
                              .count());
  }
  last_capture_callback_ = std::max(last_capture_callback_, now);
  ++capture_callbacks_;
  if (from_secure_desktop) ++capture_secure_callbacks_;
  return capture_metrics_generation_;
}

void SessionDeviceManager::Initialize() {
  screen_capturer_factory_ = new ScreenCapturerFactory();
  device_controller_factory_ = new DeviceControllerFactory();
  keyboard_capturer_ =
      static_cast<KeyboardCapturer *>(device_controller_factory_->Create(
          DeviceControllerFactory::Device::Keyboard));
}

#ifdef _WIN32
void SessionDeviceManager::SetSuperScreenRecoveryPath(
    const std::filesystem::path& path) {
  super_screen_manager_.SetRecoveryPath(path);
  std::string error;
  if (!super_screen_manager_.Recover(&error))
    LOG_ERROR("Super Screen crash recovery failed: {}", error);
}

bool SessionDeviceManager::SuperScreenSupported() const {
  return super_screen_manager_.Supported();
}

void SessionDeviceManager::SetSuperScreenTopologyOwned(bool owned) {
  if (super_screen_owns_topology_.exchange(owned) == owned) return;
  if (auto* windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_))
    windows->SetSuperScreenTopologyOwned(owned);
}

bool SessionDeviceManager::RequestSuperScreen(
    std::string remote_id, const SuperScreenCommand& command) {
  {
    std::shared_lock lock(owner_.connection_status_mutex_);
    const auto& rows = owner_.incoming_sessions_.rows();
    if (rows.find(remote_id) == rows.end() ||
        owner_.incoming_sessions_.WatchOnly(remote_id)) return false;
  }
  // Keep the current stream and input devices live throughout authorization.
  // An early request can arrive before the first ordinary capture tick.
  if (command.enabled && !SuperScreenOwnsTopology()) {
    SetSuperScreenTopologyOwned(true);
    if (!owner_.screen_capturer_is_started_) {
      if (StartScreenCapturer() != 0) {
        SetSuperScreenTopologyOwned(false);
        return false;
      }
      owner_.screen_capturer_is_started_ = true;
    }
  }
  // Drain WASAPI loopback before Super Screen disables physical HDMI/DP
  // displays so removing the default render endpoint cannot crash miniaudio.
  super_screen_transitioning_ = true;
  speaker_capture_.SetEnabled(false);
  super_screen_manager_.Request(std::move(remote_id), command);
  return true;
}

bool SessionDeviceManager::SetSuperScreenKeepOnDisconnect(
    const std::string& remote_id, bool keep) {
  std::shared_lock lock(owner_.connection_status_mutex_);
  const auto& rows = owner_.incoming_sessions_.rows();
  return rows.find(remote_id) != rows.end() && !owner_.incoming_sessions_.WatchOnly(remote_id) &&
         super_screen_manager_.SetKeepOnDisconnect(remote_id, keep);
}

void SessionDeviceManager::SuperScreenOwnerDisconnected(const std::string& remote_id) {
  super_screen_manager_.OnOwnerDisconnected(remote_id);
}

bool SessionDeviceManager::RouteSuperScreenCapture(
    const std::wstring& device, super_screen_policy::Mode mode) {
  if (GetLaunchOptions().no_local_capture) return false;
  if (EnsureCaptureReady() != 0) return false;
  auto* windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_);
  if (!windows) return false;
  if (owner_.screen_capturer_is_started_ && StopScreenCapturer() != 0)
    return false;
  windows->SetSuperScreenDisplay(device, mode);
  // No physical frame is needed after the final controller disconnects.
  if (device.empty() && owner_.ConnectedControllers(GuiRuntime::Demand::video).empty()) return true;
  force_keyframe_on_next_frame_.store(true, std::memory_order_release);
  if (StartScreenCapturer() != 0) return false;
  owner_.screen_capturer_is_started_ = true;
  // Capture has published its new aliases. Replace the mouse geometry now,
  // before the first input event after the switch or any acknowledgement.
  owner_.selected_display_ = windows->GetCurrentMonitorIndex();
  return SyncDisplayInfo();
}

SuperScreenManager::CaptureHooks
SessionDeviceManager::SuperScreenCaptureHooks() {
  SuperScreenManager::CaptureHooks hooks;
  hooks.capture_virtual = [this](const std::wstring& device,
                                 super_screen_policy::Mode mode) {
    return RouteSuperScreenCapture(device, mode);
  };
  hooks.capture_physical = [this] { return RouteSuperScreenCapture({}, {}); };
  hooks.captured_current_output = [this] {
    auto* windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_);
    return windows && windows->HasCapturedCurrentOutput() && SyncDisplayInfo();
  };
  return hooks;
}

void SessionDeviceManager::UpdateSuperScreen(
    const std::function<bool(const std::string&)>& owner_active) {
  const bool was_transitioning = super_screen_transitioning_;
  super_screen_manager_.Update(owner_active, SuperScreenCaptureHooks());
  const auto status = super_screen_manager_.GetStatus();
  super_screen_transitioning_ = status.pending;
  if (was_transitioning && !super_screen_transitioning_ &&
      speaker_capture_desired_ && !owner_.unattended_host_) {
    speaker_capture_.SetEnabled(true);
  }
  SetSuperScreenTopologyOwned(status.pending || status.enabled || status.recovery_pending);
  if (super_screen_manager_.NeedsOwner()) {
    for (const auto& id : owner_.ConnectedControllers(GuiRuntime::Demand::video)) {
      if (!owner_active(id)) continue;
      std::shared_lock lock(owner_.connection_status_mutex_);
      const auto& rows = owner_.incoming_sessions_.rows();
      if (rows.find(id) != rows.end() && !owner_.incoming_sessions_.WatchOnly(id) &&
          super_screen_manager_.Adopt(id)) break;
    }
  }
}

std::vector<SuperScreenManager::Completion>
SessionDeviceManager::TakeSuperScreenCompletions() {
  return super_screen_manager_.TakeCompletions();
}

void SessionDeviceManager::ShutdownSuperScreen() {
  // Drain the live duplication and WinRT callbacks before CCD detaches their
  // source. Shutdown must never route capture back onto a disappearing target.
  if (owner_.screen_capturer_is_started_) StopScreenCapturer();
  super_screen_manager_.Shutdown({});
  super_screen_transitioning_ = false;
  if (SuperScreenOwnsTopology()) {
    SetSuperScreenTopologyOwned(false);
    // BeginShutdown's normal mode restore was deferred while CCD was owned.
    owner_.RestoreHostDisplayResolutions(true);
  }
}
#endif

int SessionDeviceManager::EnsureCaptureReady() {
  // A captureless instance reports readiness without initializing anything:
  // LAN sessions may legitimately be outgoing-only, and the prepare hook must
  // not abort them. Hosting paths fail later at StartScreenCapturer with a
  // clear error, which is the correct outcome for --no-local-capture.
  if (GetLaunchOptions().no_local_capture) return 0;
  return screen_capturer_ ? 0 : InitializeScreenCapturer();
}

uint64_t SessionDeviceManager::ForwardDisplayFrame(
    const std::string& stream_id, MiniRtcVideoFrame& frame, bool keyframe,
    std::chrono::steady_clock::time_point now) {
  // Only a peer that has requested this output may receive this stream. In
  // particular, an idle preview or a joining peer must not get a broadcast.
  int display = -1;
#if defined(_WIN32) || defined(__APPLE__)
  const auto slot = DisplayStreamIndex(stream_id);
  if (!slot || *slot >= registered_display_stream_count_) return 0;
  display = static_cast<int>(*slot);
#endif
  uint64_t errors = 0;
  for (const auto& id : owner_.ConnectedControllers(GuiRuntime::Demand::video, display)) {
    if (owner_.managed_host_frontend_ && id.rfind("lan/", 0) != 0) continue;
    if (!owner_.DisplayResolutionsReadyForCapture(id) ||
        !owner_.preview_subscriptions_.ShouldSend(id, now, stream_id)) continue;
    const auto result = owner_.WithController(id, [&](MiniRtcPeerPtr* peer,
                                                       const std::string& wire) {
      using Delivery = IncomingSessions::VideoDelivery;
      std::unique_lock sessions(owner_.connection_status_mutex_);
      const auto delivery = owner_.incoming_sessions_.PrepareVideoFrame(id, display);
      sessions.unlock();
      if (delivery == Delivery::skip) return 0;
      if (keyframe || delivery == Delivery::keyframe)
        MiniRtcRequestVideoKeyFrameForPeer(peer, stream_id.c_str(), wire.data(), wire.size());
      frame.captured_timestamp = MiniRtcGetSystemTimeMicros(peer);
      return PeerSendVideoFrameToPeer(peer, &frame, stream_id.c_str(),
                                      wire.data(), wire.size());
    });
    errors += result != 0;
  }
  return errors;
}

int SessionDeviceManager::InitializeScreenCapturer() {
  // Controller-only instances never touch capture: on macOS a second
  // same-machine instance's ScreenCaptureKit enumeration disrupts a capturing
  // instance's stream startup through replayd (round-8 arm-d evidence: 8/8
  // zero-failure runs with the controller captureless versus 1/8 baseline).
  if (GetLaunchOptions().no_local_capture) {
    LOG_INFO("Local capture disabled by --no-local-capture");
    return -1;
  }
  if (!screen_capturer_) {
    screen_capturer_ =
        static_cast<ScreenCapturer *>(screen_capturer_factory_->Create());
  }
  screen_capturer_->SetPrivacyController(&owner_.privacy_);
#ifdef _WIN32
  if (auto windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_)) {
    windows->SetUnattendedHost(owner_.unattended_host_);
    windows->SetSuperScreenTopologyOwned(SuperScreenOwnsTopology());
    windows->SetNativeCursorPolicy(owner_.host_cursor_default_, owner_.host_cursor_preference_);
  }
#endif

  last_frame_time_ = {};
  ResetCaptureMetrics();
  // Capture at the highest supported frame-rate tier so high-rate viewers are
  // never starved. ScreenCaptureKit only produces frames up to the display's
  // actual refresh and content changes, and MiniRTC admits frames per viewer
  // at each negotiated rate, so the elevated cap does not raise the delivered
  // rate for legacy 30/60 viewers nor restart native capture on switches.
  const int fps = kMaxVideoFrameRate;
  LOG_INFO("Init screen capturer with {} fps", fps);
  SetDisplayInfoList({});
  registered_display_stream_count_ = 0;
  session_virtual_slots_ = 0;
  last_video_frame_stream_id_.clear();
  invalid_video_stream_id_logged_ = false;

  const int init_ret = screen_capturer_->Init(
      fps, [this, fps](unsigned char *data, int size, int width, int height,
                       const char *display_name,
                       const MiniRtcNativeVideoFrame *native_frame) {
        const auto now_time = std::chrono::steady_clock::now();
#ifdef _WIN32
        owner_.host_capture_tick_ = SDL_GetTicks();
#endif
        const bool log_cadence = CaptureMetricsEnabled(now_time);
        uint64_t capture_generation = 0;
        if (log_cadence) {
          bool from_secure_desktop = false;
#ifdef _WIN32
          from_secure_desktop =
              ScreenCapturerWin::CurrentFrameIsFromSecureDesktop();
#endif
          capture_generation =
              RecordCaptureCadence(now_time, fps, from_secure_desktop);
        }
#if !defined(_WIN32) && !defined(__APPLE__)
        // Windows selects its secure helper in the capture backend. macOS
        // supplies the lock UI through the existing screen capture stream.
        if (host_screen_locked_.load(std::memory_order_relaxed)) return;
#endif
        // MiniRTC admits each stream at its negotiated cadence. A second
        // gate here discards short DXGI intervals after a delayed readback,
        // even when the source is already slower than the viewer.
        const bool has_previous_frame =
            last_frame_time_.time_since_epoch().count() != 0;
        const auto duration_ms =
            has_previous_frame
                ? std::chrono::duration_cast<std::chrono::milliseconds>(
                      now_time - last_frame_time_)
                      .count()
                : 0;

#ifdef _WIN32
        // ScreenCapturerWin already resolves aliases. A hotplug must never
        // inherit the last frame's (possibly session-private) stream ID.
        const auto slot = DisplayStreamIndex(display_name ? display_name : "");
        if (!slot || *slot >= registered_display_stream_count_) return;
        const std::string stream_id(display_name);
#else
        const std::string stream_id = ResolveDisplayStreamId(
            display_name, registered_display_stream_count_, -1,
            last_video_frame_stream_id_);
#endif
        if (stream_id.empty()) {
          if (!invalid_video_stream_id_logged_) {
            LOG_ERROR(
                "Drop captured frames with an empty or unregistered video "
                "stream id, reported='{}', registered_streams={}",
                display_name ? display_name : "",
                registered_display_stream_count_);
            invalid_video_stream_id_logged_ = true;
          }
          return;
        }
        invalid_video_stream_id_logged_ = false;
        const bool resumed_after_gap =
            has_previous_frame && duration_ms >= kCaptureResumeKeyFrameGapMs;
        const bool stream_changed = !last_video_frame_stream_id_.empty() &&
                                    last_video_frame_stream_id_ != stream_id;
        // Request one IDR per desktop transition for every connected peer.
        const bool force_keyframe =
            force_keyframe_on_next_frame_.exchange(false, std::memory_order_acq_rel);
        MiniRtcVideoFrame frame{};
        frame.data = reinterpret_cast<const char *>(data);
        frame.size = size;
        frame.width = width;
        frame.height = height;

        frame.native_frame = native_frame;
        std::chrono::steady_clock::time_point send_started;
        if (log_cadence)
          send_started = std::chrono::steady_clock::now();
        const auto send_errors = ForwardDisplayFrame(
            stream_id, frame, resumed_after_gap || stream_changed || force_keyframe, now_time);
        if (log_cadence) {
          const auto send_us =
              std::chrono::duration_cast<std::chrono::microseconds>(
                  std::chrono::steady_clock::now() - send_started)
                  .count();
          std::lock_guard<std::mutex> lock(capture_metrics_mutex_);
          // A callback already forwarding during stop/restart belongs to its
          // original window, not the new capture session.
          if (capture_generation == capture_metrics_generation_) {
            ++capture_forwarded_;
            capture_send_errors_ += send_errors;
            capture_send_us_ += send_us;
            capture_max_send_us_ =
                std::max<int64_t>(capture_max_send_us_, send_us);
          }
        }
        last_video_frame_stream_id_ = stream_id;
        last_frame_time_ = now_time;
      });

  if (init_ret == 0) {
    LOG_INFO("Init screen capturer success");
    auto latest_display_info = screen_capturer_->GetDisplayInfoList();
    registered_display_stream_count_ = latest_display_info.size();
#ifdef __APPLE__
    if (dynamic_cast<ScreenCapturerSck*>(screen_capturer_) && ScreenCapturerSck::SessionVirtualSupported() &&
        !latest_display_info.empty() && latest_display_info.size() < kMaxResolutionDisplays &&
        latest_display_info.front().handle && latest_display_info.front().width > 0) {
      const size_t extra = std::min<size_t>(ScreenCapturerSck::kMaxSessionVirtualDisplays,
          kMaxResolutionDisplays - latest_display_info.size());
      registered_display_stream_count_ += extra;
      session_virtual_slots_ = static_cast<uint8_t>(extra);
    }
#endif
#ifdef _WIN32
    // ScreenCapturerWin reserves up to kMaxSessionVirtualDisplays extra stream
    // slots after the physical outputs so multiple virtual screens can coexist.
    if (dynamic_cast<ScreenCapturerWin*>(screen_capturer_) && SessionVirtualDisplayWin::IsSupported() &&
        !latest_display_info.empty() &&
        latest_display_info.size() < static_cast<size_t>(kMaxResolutionDisplays)) {
      const size_t headroom =
          static_cast<size_t>(kMaxResolutionDisplays) - latest_display_info.size();
      const size_t extra = std::min<size_t>(
          headroom, static_cast<size_t>(SessionVirtualDisplayWin::kMaxSessionVirtualDisplays));
      registered_display_stream_count_ += extra;
      session_virtual_slots_ = static_cast<uint8_t>(extra);
    }
#endif
    if (!latest_display_info.empty()) {
      SetDisplayInfoList(std::move(latest_display_info));
    }
    return 0;
  }

  LOG_ERROR("Init screen capturer failed");
  screen_capturer_->Destroy();
  delete screen_capturer_;
  screen_capturer_ = nullptr;
  return -1;
}

bool SessionDeviceManager::ShouldCaptureCursor() const {
  return cursor_capture_requested_.load(std::memory_order_relaxed);
}

void SessionDeviceManager::SetCaptureCursorRequested(bool requested) {
  if (cursor_capture_requested_.exchange(requested,
                                         std::memory_order_relaxed) == requested)
    return;
  cursor_capture_dirty_.store(true, std::memory_order_relaxed);
}

bool SessionDeviceManager::CaptureCursorEmbedded() {
  return owner_.screen_capturer_is_started_ && screen_capturer_ &&
         screen_capturer_->CaptureCursorEmbedded();
}

const char* SessionDeviceManager::CaptureBackendLabel() const {
  return screen_capturer_ ? screen_capturer_->CaptureBackendLabel() : "";
}

void SessionDeviceManager::OnCaptureSubscriptionChanged() {
#if defined(_WIN32) || defined(__APPLE__)
  capture_chroma_dirty_.store(true, std::memory_order_release);
#endif
}

bool SessionDeviceManager::IsHdrOutputActive() const {
  return screen_capturer_ && screen_capturer_->IsHdrOutputActive();
}

void SessionDeviceManager::SetTrueColorEnabled(bool enabled) {
#if defined(_WIN32) || defined(__APPLE__)
  // A local viewer preference is independent of the format accepted by
  // incoming viewers. Resolve the latter on the device thread.
  (void)enabled;
  capture_chroma_dirty_.store(true, std::memory_order_release);
#else
  if (screen_capturer_) screen_capturer_->SetTrueColorEnabled(enabled);
#endif
}

#if defined(_WIN32) || defined(__APPLE__)
SessionDeviceManager::CaptureFormat SessionDeviceManager::CaptureFormatFor(
    const std::vector<std::string>& controllers) {
  // Capture is shared. A paused file-only peer has no video demand; an
  // SDR or legacy viewer must never be sent PQ values as ordinary BT.709.
  bool planar = false, hdr = true, has_viewer = false;
  int short_edge = 0;
  bool native_size = false;
  bool mobile_hdr = false;
  for (const auto& id : controllers) {
    if (owner_.managed_host_frontend_ && id.rfind("lan/", 0) != 0) continue;
    const auto sub = owner_.preview_subscriptions_.Get(id);
    if (sub && sub->fps == 0) continue;
    has_viewer = true;
#ifdef _WIN32
    mobile_hdr |= sub && sub->hdr_main10;
#endif
    // Only explicit bounds constrain a shared capture. The largest active
    // viewer wins; an original-quality or legacy viewer needs native pixels.
    if (!sub || !sub->width || !sub->height) native_size = true;
    else short_edge = (std::max)(short_edge, (std::min)(sub->width, sub->height));
    const bool main10 = sub && sub->hdr_main10;
    const int mode = owner_.WithController(id, [main10](MiniRtcPeerPtr* peer, const std::string& wire) {
      if (MiniRtcIsVideo444Enabled(peer, wire.c_str())) return 444;
      return main10 && MiniRtcIsHevc420Enabled(peer, wire.c_str()) ? 420 : 0;
    });
    planar |= mode == 444;
    hdr &= sub && sub->hdr.value_or(false) && mode == (main10 ? 420 : 444);
  }
  hdr &= has_viewer;
  return {native_size ? 0 : short_edge, planar || hdr, hdr, !mobile_hdr};
}
#endif

void SessionDeviceManager::ApplyCaptureSleepPreference(bool enabled) {
  screen_sharing_power_.SetSharing(enabled && owner_.screen_capturer_is_started_);
}

int SessionDeviceManager::StartScreenCapturer() {
#ifdef __APPLE__
  if (!owner_.EnsureMacScreenRecordingPermission()) {
    return -1;
  }
#endif

  if (!screen_capturer_) {
    LOG_INFO("Screen capturer instance missing, recreating before start");
    if (InitializeScreenCapturer() != 0) {
      LOG_ERROR("Recreate screen capturer failed");
      return -1;
    }
  }

  // Clear before sampling, so a change arriving after the sample remains pending.
  cursor_capture_dirty_.store(false, std::memory_order_relaxed);
  const bool show_cursor = ShouldCaptureCursor();
  LOG_INFO("Start screen capturer, show cursor: {}", show_cursor);
  screen_sharing_power_.SetSharing(owner_.config_center_->GetFrontendPreferences().capture_prevent_sleep);
  // Start may reuse the initialized backend after a disconnected interval.
  // Begin a new measurement window before it can deliver its first callback.
  ResetCaptureMetrics();
#if defined(_WIN32) || defined(__APPLE__)
  capture_chroma_dirty_.exchange(false, std::memory_order_acquire);
  RefreshCaptureChroma(owner_.ConnectedControllers(GuiRuntime::Demand::video));
#else
  SetTrueColorEnabled(owner_.HostTrueColorReady());
#endif
#ifdef __APPLE__
  // Provision only on a later headless capture start. An active display
  // stays untouched when the local preference changes.
  if (auto mac = dynamic_cast<ScreenCapturerSck*>(screen_capturer_)) {
    const auto& options = MacHeadlessDisplayOptions::Process();
    const bool enabled = options.Enabled(owner_.config_center_ &&
                                         owner_.config_center_->HeadlessVirtualDisplay());
    mac->SetVirtualDisplayEnabled(enabled);
    if (enabled) mac->SetVirtualDisplaySpec(options.spec);
    if (!options.valid_mode) LOG_WARN("Invalid headless virtual display mode; provisioning disabled");
  }
#endif
  const int ret = screen_capturer_->Start(show_cursor);
  if (ret != 0) {
    screen_sharing_power_.SetSharing(false);
    LOG_ERROR("Start screen capturer failed: {}", ret);
  }
  return ret;
}

int SessionDeviceManager::StopScreenCapturer() {
#if defined(_WIN32) || defined(__APPLE__)
  StopAdditionalDisplays();
#endif
  if (screen_capturer_) {
    LOG_INFO("Stop screen capturer");
    const int ret = screen_capturer_->Stop();
    if (ret != 0) {
      LOG_WARN("Screen capturer stop failed: {}", ret);
      return ret;
    }
    LOG_INFO("Screen capturer stopped");
  }
  // Discard the final partial window and callback timestamp after stopping the
  // backend; a late completion cannot contribute to the next generation.
  ResetCaptureMetrics();
  owner_.screen_capturer_is_started_ = false;
  screen_sharing_power_.SetSharing(false);
  last_announced_capture_backend_.clear();
  return 0;
}

bool SessionDeviceManager::ReleaseRemoteMouseButtons() {
  return remote_mouse_buttons_.ReleaseAll(
      [this](unsigned mask) { return ReleaseMouseButtonMask(mask); });
}

bool SessionDeviceManager::ReleaseRemoteMouseButtons(const std::string& remote_id,
                                                     unsigned mask) {
  return remote_mouse_buttons_.ReleaseController(
      remote_id, [this](unsigned buttons) { return ReleaseMouseButtonMask(buttons); }, mask);
}

unsigned SessionDeviceManager::ReleaseMouseButtonMask(unsigned mask) {
  unsigned released = mask;
  {
    std::lock_guard lock(mouse_controller_mutex_);
    if (mouse_controller_) released &= mouse_controller_->ReleasePressedButtons(mask);
  }
#ifdef _WIN32
  std::lock_guard lock(service_mouse_mutex_);
  for (int button = 0; button < kMouseButtonCount; ++button) {
    const unsigned bit = 1u << button;
    if (!(service_mouse_buttons_ & mask & bit)) continue;
    const auto response = SendCrossDeskSecureDesktopMouseInput(
        service_mouse_x_, service_mouse_y_, 0, kMouseButtons[button].up, 1000);
    const auto json = nlohmann::json::parse(response, nullptr, false);
    if (json.is_object() && json.value("ok", false)) {
      service_mouse_buttons_ &= ~bit;
    } else {
      released &= ~bit;
      LOG_WARN("Service mouse button release failed: button={}, response={}",
               button, response);
    }
  }
#endif
  return released;
}

#ifdef _WIN32
std::string SessionDeviceManager::SendServiceMouseCommand(int x, int y,
                                                         int wheel, int flag,
                                                         float dx, float dy) {
  std::lock_guard lock(service_mouse_mutex_);
  if (flag != MouseFlag::move_relative) {
    service_mouse_x_ = x;
    service_mouse_y_ = y;
  }
  if ((flag == 7 || flag == 8) && (dx != 0.0f || dy != 0.0f)) {
    const bool vertical = flag == 7;
    const int wheel_units = service_wheel_accumulator_.AccumulateForTarget(
        vertical, vertical ? dy : dx, WheelNotchTarget({x, y}), wheel);
    if (wheel_units == 0)
      return R"({"ok":true,"injected":"wheel_accumulated"})";
    return SendCrossDeskSecureDesktopMouseInputWithWheelUnits(
        x, y, wheel, flag, wheel_units, 1000);
  }
  const unsigned bit = MouseButtonBit(flag);
  const unsigned previous_buttons = service_mouse_buttons_;
  // A timeout can follow successful injection. Keep downs for disconnect
  // cleanup even if the reply was lost; only clear a confirmed release.
  if (IsMouseButtonDown(flag)) service_mouse_buttons_ |= bit;
  const auto response = SendCrossDeskSecureDesktopMouseInput(x, y, wheel, flag,
                                                           1000);
  if (!bit) return response;
  const auto json = nlohmann::json::parse(response, nullptr, false);
  if (!json.is_object()) return response;
  if (IsMouseButtonDown(flag)) {
    // These pipe failures precede the write. A repeated down must still
    // preserve any earlier press whose release has not been confirmed.
    const auto error = json.value("error", "");
    if (error == "pipe_unavailable" || error == "pipe_connect_failed")
      service_mouse_buttons_ = previous_buttons;
  } else if (json.value("ok", false)) {
    service_mouse_buttons_ &= ~bit;
  }
  return response;
}
#endif

void SessionDeviceManager::StartSpeakerCapturer() {
  if (owner_.unattended_host_) return;
  speaker_capture_desired_ = true;
#ifdef _WIN32
  if (super_screen_transitioning_) return;
#endif
  speaker_capture_.SetEnabled(true);
}

void SessionDeviceManager::StopSpeakerCapturer() {
  speaker_capture_desired_ = false;
  speaker_capture_.SetEnabled(false);
}

bool SessionDeviceManager::SyncDisplayInfo() {
  if (!screen_capturer_) return false;
  // The input and capture ticks may both refresh the list. Serialize the
  // native read as well as publication so an older snapshot cannot win.
  std::unique_lock sync(display_sync_mutex_);
  auto displays = screen_capturer_->GetDisplayInfoList();
  std::vector<std::string> suspended;
  {
    std::lock_guard lock(display_info_mutex_);
    // An entirely blank generation is possible during a CCD transaction.
    // Leave physical-only sessions alone but revoke stale virtual bounds.
    if (displays.empty() && std::none_of(display_info_list_.begin(), display_info_list_.end(),
                                        [](const auto& d) { return d.session_binding; }))
      return false;
    if (std::equal(displays.begin(), displays.end(), display_info_list_.begin(),
                   display_info_list_.end(), [](const auto &a, const auto &b) {
          return a.handle == b.handle && a.name == b.name &&
                 a.session_binding == b.session_binding &&
                 a.is_primary == b.is_primary && a.left == b.left &&
                 a.top == b.top && a.width == b.width && a.height == b.height;
        })) return !displays.empty();
  }
  {
    // Publish input geometry and subscriptions together. No driver work or
    // remote callbacks are allowed between these operations.
#if defined(__APPLE__) || defined(_WIN32)
    std::scoped_lock lock(owner_.connection_status_mutex_, display_info_mutex_,
                          mouse_controller_mutex_);
    suspended = owner_.incoming_sessions_.ReconcileDisplays(displays, &display_info_list_);
    display_routes_dirty_.store(true, std::memory_order_release);
#else
    std::scoped_lock lock(display_info_mutex_, mouse_controller_mutex_);
#endif
    display_info_list_ = displays;
    if (mouse_controller_) mouse_controller_->UpdateDisplayInfoList(displays);
  }
  sync.unlock();
  for (const auto& id : suspended) ReleaseRemoteMouseButtons(id);
  return !displays.empty();
}

void SessionDeviceManager::SetDisplayInfoList(std::vector<DisplayInfo> displays) {
  std::lock_guard<std::mutex> lock(display_info_mutex_);
  display_info_list_ = std::move(displays);
}

int SessionDeviceManager::StartMouseController() {
#ifdef __APPLE__
  if (!owner_.EnsureMacAccessibilityPermission()) {
    return -1;
  }
#endif

  if (!device_controller_factory_) {
    LOG_INFO("Device controller factory is nullptr");
    return -1;
  }

#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  if (IsWaylandSession()) {
    if (!screen_capturer_) {
      return 1;
    }
    const auto latest_display_info = screen_capturer_->GetDisplayInfoList();
    if (latest_display_info.empty() ||
        latest_display_info[0].handle == nullptr) {
      return 1;
    }
  }

#endif

  SyncDisplayInfo();
  std::lock_guard lock(mouse_controller_mutex_);
  mouse_controller_ =
      static_cast<MouseController *>(device_controller_factory_->Create(
          DeviceControllerFactory::Device::Mouse));
  if (!mouse_controller_) {
    LOG_ERROR("Create mouse controller failed");
    return -1;
  }

  const int init_ret = mouse_controller_->Init(display_info_list());
  if (init_ret != 0) {
    LOG_INFO("Destroy mouse controller");
    mouse_controller_->Destroy();
    delete mouse_controller_;
    mouse_controller_ = nullptr;
  }
  return init_ret;
}

int SessionDeviceManager::StopMouseController(bool force) {
  // Retain the native button state across transient cleanup failures. The UI
  // can keep pumping while the input worker retries, including with no peers.
  if (!force && owner_.remote_input_.HasPendingReleases()) return 1;
  // A disconnect has revoked queued input. Finish its running injection and
  // release callback before destroying the native controller.
  owner_.remote_input_.WaitIdle();
  if (!force && owner_.remote_input_.HasPendingReleases()) return 1;
  ReleaseRemoteMouseButtons();
  std::lock_guard lock(mouse_controller_mutex_);
  if (mouse_controller_) {
    mouse_controller_->Destroy();
    delete mouse_controller_;
    mouse_controller_ = nullptr;
  }
  return 0;
}

int SessionDeviceManager::StartKeyboardCapturer() {
  captured_keyboard_inputs_.Clear();
  owner_.keyboard_capturer_uses_window_events_ = false;
#if defined(_WIN32) || defined(__OHOS__) || defined(__APPLE__)
  next_keyboard_capture_retry_ =
      std::chrono::steady_clock::now() + kKeyboardCaptureRetryDelay;
#endif

#ifdef __APPLE__
  if (!owner_.EnsureMacAccessibilityPermission()) {
    owner_.keyboard_capturer_uses_window_events_ = true;
    return 0;
  }
#endif

#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
  if (IsWaylandSession()) {
    owner_.keyboard_capturer_uses_window_events_ = true;
    LOG_INFO("Start keyboard capturer with Slint Wayland backend");
    return 0;
  }
#endif

  if (!keyboard_capturer_) {
    owner_.keyboard_capturer_uses_window_events_ = true;
    LOG_WARN(
        "keyboard capturer is nullptr, falling back to Slint keyboard events");
    return 0;
  }

  keyboard_capturer_->SetShortcutMode(keyboard_shortcut_mode_);

  const int hook_ret = keyboard_capturer_->Hook(
      [](int key_code, bool is_down, uint32_t scan_code, bool extended,
         void *user_ptr) {
        if (user_ptr) {
          auto *devices = static_cast<SessionDeviceManager *>(user_ptr);
          // Native hooks only enqueue; forwarding and logging stay off the
          // hook thread so they cannot trigger LowLevelHooksTimeout.
          devices->captured_keyboard_inputs_.Push(
              {key_code, is_down, scan_code, extended});
        }
      },
      this);
  if (hook_ret != 0) {
    keyboard_capturer_->Unhook();
    owner_.keyboard_capturer_uses_window_events_ = true;
    LOG_WARN(
        "Start keyboard capturer failed, falling back to Slint keyboard events");
  } else {
    // The native backend now owns the physical modifier edges. Its queued
    // presses must follow the release of any Shift inferred from window input.
    owner_.keyboard_.ReleaseInferredWindowShift();
    LOG_INFO("Start keyboard capturer with native input");
  }
  return 0;
}

int SessionDeviceManager::StopKeyboardCapturer() {
  owner_.keyboard_capturer_is_started_ = false;
  if (keyboard_capturer_) keyboard_capturer_->Unhook();
  captured_keyboard_inputs_.Clear();
  if (owner_.keyboard_capturer_uses_window_events_) {
    owner_.keyboard_capturer_uses_window_events_ = false;
    LOG_INFO("Stop keyboard capturer with Slint keyboard backend");
    return 0;
  }

  if (keyboard_capturer_) {
    LOG_INFO("Stop keyboard capturer");
  }
  return 0;
}

void SessionDeviceManager::ForceResetInputCapture() {
#ifdef __APPLE__
  StopMouseCapturer();
#endif
  StopKeyboardCapturer();
  captured_keyboard_inputs_.Clear();
#if defined(_WIN32) || defined(__OHOS__) || defined(__APPLE__)
  next_keyboard_capture_retry_ = {};
#endif
}

void SessionDeviceManager::SetKeyboardShortcutMode(int mode) {
  if (mode < 0 || mode > 1) return;
  if (mode == keyboard_shortcut_mode_) return;
  keyboard_shortcut_mode_ = mode;
  // The native tap/hook bakes the option in (macOS listen-only tap, Windows
  // hook that must release held keys before the swallow policy flips), so a
  // mode change is only effective through re-hooking. Nothing to do while the
  // capturer is not running or while the window-event fallback owns input —
  // the mode is applied the next time StartKeyboardCapturer runs.
  if (!owner_.keyboard_capturer_is_started_ ||
      owner_.keyboard_capturer_uses_window_events_ || !keyboard_capturer_ ||
      !keyboard_capturer_->ShortcutModeRequiresRehook())
    return;
  // Release everything first: keys pressed under the old mode would
  // otherwise stay stuck on the peer across the re-hook.
  owner_.keyboard_.ForceReleasePressedKeys();
  StopKeyboardCapturer();
  if (StartKeyboardCapturer() == 0) {
    owner_.keyboard_capturer_is_started_ = true;
  }
}

static uint32_t OpenPlaybackDevice() {
  uint32_t device = 0;
  SDL_AudioSpec desired_out{};
  desired_out.freq = 48000;
  desired_out.format = SDL_AUDIO_S16;
  // Stereo device output: SDL's per-stream conversion upmixes mono peer
  // audio and passes stereo peer audio through natively.
  desired_out.channels = 2;

  auto open_device = [&]() {
    device = SDL_OpenAudioDevice(
        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &desired_out);
    return device != 0;
  };

  if (!open_device()) {
#if (defined(__linux__) && !defined(__OHOS__)) && !defined(__APPLE__)
    LOG_WARN("Failed to open output stream with driver [{}]: {}",
             getenv("SDL_AUDIODRIVER") ? getenv("SDL_AUDIODRIVER")
                                       : "(default)",
             SDL_GetError());

    setenv("SDL_AUDIODRIVER", "dummy", 1);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
      LOG_ERROR("Failed to reinitialize SDL audio with dummy driver: {}",
                SDL_GetError());
      return 0;
    }
    if (!open_device()) {
      LOG_ERROR("Failed to open output stream with dummy driver: {}",
                SDL_GetError());
      return 0;
    }
    LOG_WARN("Audio output disabled, using SDL dummy audio driver");
#else
    LOG_ERROR("Failed to open output stream: {}", SDL_GetError());
    return 0;
#endif
  }

  if (!SDL_ResumeAudioDevice(device)) {
    LOG_ERROR("Failed to resume output device: {}", SDL_GetError());
    SDL_CloseAudioDevice(device);
    return 0;
  }
  return device;
}

bool SessionDeviceManager::EnsureAudioOutput(const std::string& peer,
                                             const char* pcm, size_t bytes) {
  if (output_device_) return true;
#if defined(__APPLE__) || defined(_WIN32)
  if (audio_start_.pending()) {
    audio_start_.Enqueue(peer, pcm, bytes);
    return false;
  }
#else
  (void)peer;
  (void)pcm;
  (void)bytes;
#endif
  const auto now = std::chrono::steady_clock::now();
  if (now < next_audio_output_retry_) return false;
  next_audio_output_retry_ = now + std::chrono::seconds(1);
#if defined(__APPLE__) || defined(_WIN32)
  // A cold WASAPI/CoreAudio device can take seconds to open. The incoming
  // audio callback shares its ICE event loop with video, control and RTCP.
  if (audio_start_.Start(owner_.audio_delivery_mutex_, OpenPlaybackDevice,
                         [this](uint32_t device, DeferredAudioOpen::Frames frames) {
    if (!device) {
      next_audio_output_retry_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
      return;
    }
    next_audio_output_retry_ = {};
    if (frames.empty()) {
      audio_start_.Retire([device] { SDL_CloseAudioDevice(device); });
      return;
    }
    output_device_ = device;
    for (const auto& [remote, queue] : frames) {
      for (const auto& frame : queue) {
        if (!output_device_) return;
        PutAudio(remote, frame.data(), frame.size());
      }
    }
  })) {
    audio_start_.Enqueue(peer, pcm, bytes);
  } else {
    LOG_WARN("Unable to start the audio output worker");
  }
  return false;
#else
  output_device_ = OpenPlaybackDevice();
  if (output_device_) next_audio_output_retry_ = {};
  return output_device_ != 0;
#endif
}

int SessionDeviceManager::DestroyAudioOutput() {
  for (const auto& [_, stream] : output_streams_)
    SDL_DestroyAudioStream(stream);
  output_streams_.clear();
  output_last_pcm_ms_.clear();
  output_stream_dropped_bytes_.clear();
  output_stream_gains_.clear();
  if (output_device_) {
    SDL_CloseAudioDevice(output_device_);
    output_device_ = 0;
  }
  return 0;
}

void SessionDeviceManager::ClearAudio(const std::string& remote_id) {
#if defined(__APPLE__) || defined(_WIN32)
  audio_start_.Forget(remote_id);
#endif
  // Volume may have been set before the first frame (or a failed open).
  output_last_pcm_ms_.erase(remote_id);
  output_stream_dropped_bytes_.erase(remote_id);
  output_stream_gains_.erase(remote_id);
  const auto found = output_streams_.find(remote_id);
  if (found == output_streams_.end()) return;
  auto* stream = found->second;
  output_streams_.erase(found);
#if defined(__APPLE__) || defined(_WIN32)
  if (output_streams_.empty() && output_device_) {
    // Do not hold up disconnect on a driver close. Stop the queued audio
    // immediately, transfer ownership, and join before the next device open.
    const auto device = std::exchange(output_device_, 0);
    SDL_ClearAudioStream(stream);
    audio_start_.Retire([stream, device] {
      SDL_DestroyAudioStream(stream);
      SDL_CloseAudioDevice(device);
    });
    return;
  }
#endif
  SDL_DestroyAudioStream(stream);
  if (output_streams_.empty()) DestroyAudioOutput();
}

void SessionDeviceManager::SetAudioVolume(const std::string& remote_id,
                                          float gain) {
  const float clamped = std::clamp(gain, 0.0f, 1.0f);
  output_stream_gains_[remote_id] = clamped;
  const auto found = output_streams_.find(remote_id);
  if (found != output_streams_.end() && found->second) {
    SDL_SetAudioStreamGain(found->second, clamped);
  }
}

void SessionDeviceManager::PushAudio(const std::string& remote_id,
                                     const char *data, size_t size) {
  if (!data || size == 0 || owner_.unattended_host_) return;
  // Channel count is self-describing in the frame size: exactly one 10 ms
  // frame per push — 960 bytes mono or 1920 bytes stereo. A peer's
  // negotiated format never changes mid-session, so the stream input format
  // created here stays valid for the session's lifetime.
  const int channels = AudioFrameChannels(size);
  const auto found = output_streams_.find(remote_id);
  if (found != output_streams_.end()) {
    SDL_AudioSpec src{}, dst{};
    if (SDL_GetAudioStreamFormat(found->second, &src, &dst) &&
        src.channels != channels) {
      // Defensive: a session renegotiating channels must not feed the wrong
      // format into its stream. Renegotiation does not happen in the current
      // protocol, so this only guards against memory corruption upstream.
      LOG_WARN("Audio channel count changed for {}; rebuilding stream",
               remote_id);
      ClearAudio(remote_id);
    }
  }
  if (EnsureAudioOutput(remote_id, data, size)) PutAudio(remote_id, data, size);
}

void SessionDeviceManager::PutAudio(const std::string& remote_id,
                                    const char* data, size_t size) {
  const int channels = AudioFrameChannels(size);
  auto found = output_streams_.find(remote_id);
  if (found == output_streams_.end()) {
    SDL_AudioSpec spec{};
    spec.freq = 48000;
    spec.format = SDL_AUDIO_S16;
    spec.channels = channels;
    auto* stream = SDL_CreateAudioStream(&spec, &spec);
    if (!stream) {
      LOG_ERROR("Failed to create output stream: {}", SDL_GetError());
      if (output_streams_.empty()) DestroyAudioOutput();
      return;
    }
    if (!SDL_BindAudioStream(output_device_, stream)) {
      LOG_ERROR("Failed to bind output stream: {}", SDL_GetError());
      SDL_DestroyAudioStream(stream);
      if (output_streams_.empty()) DestroyAudioOutput();
      return;
    }
    found = output_streams_.emplace(remote_id, stream).first;
    const auto gain_it = output_stream_gains_.find(remote_id);
    if (gain_it != output_stream_gains_.end()) {
      SDL_SetAudioStreamGain(stream, gain_it->second);
    }
  }
  SDL_AudioStream* stream = found->second;
  if (!PutRemoteAudio(stream, data, static_cast<int>(size), SDL_GetTicks(),
                      output_last_pcm_ms_[remote_id])) {
    LOG_ERROR("Failed to push audio data: {}", SDL_GetError());
    ClearAudio(remote_id);
    return;
  }

  TrimAudioStreamToCap(stream, channels,
                       output_stream_dropped_bytes_[remote_id]);
}

void SessionDeviceManager::UpdateInteractions() {
  // Restore the previous session's modes and apply the new controller's saved
  // selections before starting capture or allowing an early input return.
  owner_.HandleDisplayResolutionChanges();
  ScreenLockMonitor::Transition lock_transition;
#ifdef __APPLE__
  // A controller has no host capture to guard. Use the background OS sample
  // instead of blocking its input loop on CGSessionCopyCurrentDictionary.
  // Re-check immediately and synchronously when any incoming peer appears.
  bool hosting = true;
  if (owner_.mac_permission_status_initialized_ && !owner_.screen_capturer_is_started_) {
    std::shared_lock lock(owner_.connection_status_mutex_);
    hosting = !owner_.incoming_sessions_.rows().empty();
  }
  if (!hosting) {
    screen_lock_monitor_.ResetThrottle();
    lock_transition = screen_lock_monitor_.Observe(owner_.mac_session_lock_);
  } else
#endif
  {
    lock_transition = screen_lock_monitor_.Poll();
  }
  host_screen_locked_.store(screen_lock_monitor_.IsLocked(), std::memory_order_relaxed);
  if (lock_transition.became_locked || lock_transition.became_unlocked) {
    force_keyframe_on_next_frame_.store(true, std::memory_order_release);
    LOG_INFO("Host screen {}", lock_transition.became_locked ? "locked" : "unlocked");
  }
  if (owner_.screen_capturer_is_started_ && screen_capturer_ &&
      cursor_capture_dirty_.exchange(false, std::memory_order_relaxed)) {
    // Windows applies on its capture-management thread; ScreenCaptureKit
    // applies through an asynchronous reconfiguration. Neither path blocks
    // this tick, and unsupported backends keep their existing behavior.
    screen_capturer_->SetCursorCapture(ShouldCaptureCursor());
  }
  // Decide on the device thread from the current controllers. Never hold
  // the connection lock across Stop(): the last frame callback also takes it.
#if defined(_WIN32) || defined(__APPLE__)
  // Consume before sampling so a concurrent connection change stays pending.
  const bool chroma_changed = capture_chroma_dirty_.exchange(false, std::memory_order_acquire);
#endif
  const bool audio_needed = !owner_.unattended_host_ &&
      !owner_.ConnectedControllers(GuiRuntime::Demand::audio).empty();
  if (audio_needed != speaker_capture_desired_) {
    if (audio_needed) StartSpeakerCapturer();
    else StopSpeakerCapturer();
  }
  auto controllers = owner_.ConnectedControllers(GuiRuntime::Demand::video);
  if (owner_.managed_host_frontend_) {
    // The Windows service owns capture for mirrored (non-LAN) controllers.
    controllers.erase(std::remove_if(controllers.begin(), controllers.end(),
        [](const auto& id) { return id.rfind("lan/", 0) != 0; }), controllers.end());
  }
  bool capture_needed = !controllers.empty();
#if defined(_WIN32) || defined(__APPLE__)
  if (owner_.screen_capturer_is_started_ && capture_needed &&
      (chroma_changed || std::chrono::steady_clock::now() >= next_capture_chroma_probe_))
    RefreshCaptureChroma(controllers);
#endif
#ifdef _WIN32
  const bool allow_auto_start = !super_screen_transitioning_;
#else
  constexpr bool allow_auto_start = true;
#endif
#if defined(__linux__) && !defined(__OHOS__)
  // Preserve a running Wayland portal across reconnects.
  capture_needed = capture_needed || (owner_.screen_capturer_is_started_ && IsWaylandSession());
#endif
  if (capture_needed && !owner_.screen_capturer_is_started_ && allow_auto_start) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= next_capture_start_retry_ &&
        owner_.DisplayResolutionsReadyForCapture()) {
      next_capture_start_retry_ = now + std::chrono::seconds(1);
      if (StartScreenCapturer() == 0) {
        owner_.screen_capturer_is_started_ = true;
        next_capture_start_retry_ = {};
      }
    }
  } else if (!capture_needed && owner_.screen_capturer_is_started_) {
    StopScreenCapturer();
    next_display_info_sync_ = {};
  }
  if (owner_.screen_capturer_is_started_ && capture_needed) {
    const char* active_backend = CaptureBackendLabel();
    if (active_backend && active_backend[0] != '\0' &&
        last_announced_capture_backend_ != active_backend) {
      last_announced_capture_backend_ = active_backend;
      for (const auto& id : controllers) {
        owner_.AnnounceHostCapabilities(id);
      }
    }
  }
  if (!capture_needed) {
    next_capture_start_retry_ = {};
    next_display_info_sync_ = {};
  }

#if defined(__linux__) && !defined(__OHOS__)
  if (owner_.screen_capturer_is_started_) {
    auto* linux_capture = static_cast<ScreenCapturerLinux*>(screen_capturer_);
    linux_capture->SetX11VideoWanted(owner_.preview_subscriptions_.WantsVideo(controllers));
  }
#endif

  const bool mouse_needed = !controllers.empty() && owner_.start_mouse_controller_;
  if (mouse_needed && !owner_.mouse_controller_is_started_) {
    if (StartMouseController() == 0) {
      owner_.mouse_controller_is_started_ = true;
    }
  } else if (!mouse_needed &&
             owner_.mouse_controller_is_started_) {
    if (StopMouseController() == 0) owner_.mouse_controller_is_started_ = false;
  }
  const auto display_sync_now = std::chrono::steady_clock::now();
  if (owner_.screen_capturer_is_started_ &&
      display_sync_now >= next_display_info_sync_) {
    next_display_info_sync_ = display_sync_now + std::chrono::milliseconds(500);
    if (SyncDisplayInfo()) {
#if defined(_WIN32) || defined(__OHOS__)
    const int active_display = screen_capturer_->GetCurrentMonitorIndex();
    const auto displays = display_info_list();
    if (active_display >= 0 &&
        active_display < static_cast<int>(displays.size())) {
      owner_.selected_display_ = active_display;
#ifdef _WIN32
      if (displays[active_display].width <= 0 ||
          displays[active_display].height <= 0)
        ReleaseRemoteMouseButtons();
#endif
    }
#endif
  }
  }

#if defined(__APPLE__) || defined(_WIN32)
  if (owner_.screen_capturer_is_started_ && capture_needed)
    UpdateAdditionalDisplays(controllers);
#endif

  if (owner_.start_keyboard_capturer_ && owner_.focus_on_stream_window_ &&
      !owner_.privacy_.Snapshot().input_blocked) {
#if defined(_WIN32) || defined(__OHOS__) || defined(__APPLE__)
    if (owner_.keyboard_capturer_is_started_ &&
        owner_.keyboard_capturer_uses_window_events_ && keyboard_capturer_ &&
        keyboard_capturer_->ShouldRetryHook() &&
        std::chrono::steady_clock::now() >= next_keyboard_capture_retry_) {
      // A transient installation failure or stalled hook must not leave
      // system shortcuts in the window-event fallback until focus changes.
      StopKeyboardCapturer();
      owner_.keyboard_.ForceReleasePressedKeys();
    }
#endif
    if (!owner_.keyboard_capturer_is_started_ && StartKeyboardCapturer() == 0) {
      owner_.keyboard_capturer_is_started_ = true;
    }
    if (owner_.keyboard_capturer_is_started_) {
      if (!owner_.keyboard_capturer_uses_window_events_ &&
          (!keyboard_capturer_ || !keyboard_capturer_->IsHookActive())) {
        StopKeyboardCapturer();
        owner_.keyboard_.ForceReleasePressedKeys();
        owner_.keyboard_capturer_uses_window_events_ = true;
        owner_.keyboard_capturer_is_started_ = true;
#if defined(_WIN32) || defined(__OHOS__) || defined(__APPLE__)
        next_keyboard_capture_retry_ =
            std::chrono::steady_clock::now() + kKeyboardCaptureRetryDelay;
#endif
        LOG_WARN("Native keyboard capture stopped; using Slint keyboard events");
      }
      DrainCapturedKeyboardInput();
      owner_.keyboard_.SendHeartbeat(false);
    }
  } else if (owner_.keyboard_capturer_is_started_) {
    owner_.keyboard_.ForceReleasePressedKeys();
    StopKeyboardCapturer();
  }
#ifdef __APPLE__
  // Game-mode mouse capture lives and dies independently of the keyboard
  // capturer: focus loss or privacy blocking stops keyboard capture, but
  // the chord exit still owes the UI its state transition, and hiding the
  // service inside the keyboard branch above would leave chord exits
  // unhandled exactly when the keyboard capturer is down.
  if (mouse_capturer_ && mouse_capturer_->active() &&
      !mouse_capturer_->IsTapHealthy()) {
    LOG_WARN("Mouse CGEventTap unhealthy; exiting game mode");
    game_mode_exit_requested_.store(true, std::memory_order_release);
  }
  ServiceGameModeExit();
#endif

  owner_.keyboard_.CheckRemoteTimeouts();
}
#ifdef __APPLE__
int SessionDeviceManager::StartMouseCapturer(double scale_x, double scale_y,
                                              double freeze_x, double freeze_y) {
  // A previous capture that is genuinely live just needs its scale
  // refreshed. Anything else — pass-through after the escape chord, or a
  // capturer whose tap died — is torn down completely first: the sender
  // thread is joinable, so assigning a new one over it would be
  // std::terminate, and Hook must never be skipped for a tap that no
  // longer swallows.
  const bool live = mouse_capturer_ && mouse_capturer_->active() &&
                    !mouse_capturer_->passthrough();
  if (live) {
    mouse_capturer_->SetScale(scale_x, scale_y);
    return 0;
  }
  if (mouse_capturer_ &&
      (mouse_capturer_->active() || game_mode_sender_thread_.joinable())) {
    StopMouseCapturer();
  }
  if (!owner_.EnsureMacAccessibilityPermission()) return -1;
  if (!mouse_capturer_) mouse_capturer_ = std::make_unique<PlatformMouseCapturer>();
  captured_mouse_inputs_.Clear();
  game_mode_exit_requested_.store(false, std::memory_order_release);
  const int ret = mouse_capturer_->Hook(
      [](double dx, double dy, void* user_ptr) {
        static_cast<SessionDeviceManager*>(user_ptr)
            ->captured_mouse_inputs_.PushDelta(dx, dy);
      },
      [](int button, bool down, void* user_ptr) {
        static_cast<SessionDeviceManager*>(user_ptr)
            ->captured_mouse_inputs_.PushButton(button, down);
      },
      [](double line_dx, double line_dy, double point_dx, double point_dy,
         void* user_ptr) {
        static_cast<SessionDeviceManager*>(user_ptr)
            ->captured_mouse_inputs_.PushWheel(line_dx, line_dy, point_dx,
                                               point_dy);
      },
      [](void* user_ptr) {
        // The exit is not input: it must not flow through the single
        // consumer queue, where a batch drain could coalesce or reorder it
        // against real input. An atomic flag carries it to the UI tick.
        static_cast<SessionDeviceManager*>(user_ptr)
            ->game_mode_exit_requested_.store(true,
                                              std::memory_order_release);
      },
      this, scale_x, scale_y, CGPointMake(freeze_x, freeze_y));
  if (ret != 0) {
    mouse_capturer_->Unhook();
    return -1;
  }
  // The sender thread turns queue arrivals into transport sends at wake
  // latency. Draining on the 16 ms UI tick instead would quantise
  // mouse-look to frame time; the tick still handles the exit transition,
  // which is not latency-critical.
  game_mode_sender_stop_.store(false, std::memory_order_release);
  game_mode_sender_thread_ = std::thread([this] { GameModeSenderMain(); });
  // The keyboard tap must stop leaking the escape chord now that capture
  // is live: the G that completes Ctrl+Alt+G, its auto-repeats and its
  // key-up belong to the local release, never to the peer.
  if (auto* mac_keyboard = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_)) {
    mac_keyboard->SetGameModeActive(true);
  }
  LOG_INFO("Start mouse capturer (game mode)");
  return 0;
}

void SessionDeviceManager::GameModeSenderMain() {
  for (;;) {
    // The timeout only bounds shutdown latency; the wakeup that matters is
    // the push notification. There is no exit event in this queue: capture
    // release already happened on the tap thread and the exit transition
    // travels on game_mode_exit_requested_, so input dispatch runs until
    // the manager stops the thread.
    const auto events =
        captured_mouse_inputs_.WaitAndDrain(std::chrono::milliseconds(100));
    for (const auto& event : events) {
      switch (event.kind) {
        case CapturedMouseEvent::Kind::delta:
          owner_.SendRelativeMouseInput(event.dx, event.dy);
          break;
        case CapturedMouseEvent::Kind::button:
          owner_.SendGameModeButtonInput(event.button, event.down);
          break;
        case CapturedMouseEvent::Kind::wheel:
          owner_.SendGameModeWheelInput(event.dx, event.dy, event.point_dx,
                                        event.point_dy);
          break;
      }
    }
    if (game_mode_sender_stop_.load(std::memory_order_acquire)) return;
  }
}

int SessionDeviceManager::StopMouseCapturer() {
  if (!mouse_capturer_) return 0;
  // Unhook first so no new input is produced while the sender drains, then
  // stop and join the sender thread: a joinable thread outliving the
  // manager is std::terminate, and joining before unhooking would let the
  // tap keep feeding a consumer that is already leaving.
  const int ret = mouse_capturer_->Unhook();
  if (game_mode_sender_thread_.joinable()) {
    game_mode_sender_stop_.store(true, std::memory_order_release);
    captured_mouse_inputs_.NotifyShutdown();
    game_mode_sender_thread_.join();
  }
  captured_mouse_inputs_.Clear();
  if (auto* mac_keyboard = dynamic_cast<PlatformKeyboardCapturer*>(keyboard_capturer_)) {
    mac_keyboard->SetGameModeActive(false);
  }
  return ret;
}

bool SessionDeviceManager::MouseCapturerActive() const {
  return mouse_capturer_ && mouse_capturer_->active();
}

void SessionDeviceManager::SetMouseCapturerScale(double scale_x,
                                                 double scale_y) {
  if (mouse_capturer_) mouse_capturer_->SetScale(scale_x, scale_y);
}

void SessionDeviceManager::ServiceGameModeExit() {
  // Input kinds are dispatched by the woken sender thread; the UI tick only
  // consumes the exit request, which is state cleanup rather than input.
  // exchange(false) makes the consumption atomic with the tap thread's
  // store: a chord landing exactly here is serviced on the next tick, never
  // lost.
  if (game_mode_exit_requested_.exchange(false, std::memory_order_acq_rel)) {
    owner_.RequestGameModeExit();
  }
}
#endif

void SessionDeviceManager::DrainCapturedKeyboardInput() {
  const auto inputs = captured_keyboard_inputs_.Drain();
  if (owner_.privacy_.Snapshot().input_blocked) return;
  if (inputs.resync) {
    LOG_WARN("Captured keyboard queue overflow; reconciling pressed keys");
    owner_.keyboard_.RecoverCapturedState(inputs.pressed);
    return;
  }
  for (const KeyboardInput &input : inputs.events) {
    owner_.keyboard_.SendKeyCommand(input.key_code, input.is_down,
                                    input.scan_code, input.extended);
  }
}

bool SessionDeviceManager::SupportsTextInput() const {
  return keyboard_capturer_ && keyboard_capturer_->SupportsTextInput();
}

bool SessionDeviceManager::SendTextCommand(const std::string& text) {
  return keyboard_capturer_ && keyboard_capturer_->SendTextCommand(text) == 0;
}

bool SessionDeviceManager::SendKeyboardCommand(int key_code, bool is_down,
                                               uint32_t scan_code,
                                               bool extended) {
  return keyboard_capturer_ && keyboard_capturer_->SendKeyboardCommand(
                                   key_code, is_down, scan_code, extended) == 0;
}

bool SessionDeviceManager::SendMouseCommand(const RemoteAction &action,
                                            int selected_display) {
  std::lock_guard lock(mouse_controller_mutex_);
  if (mouse_controller_) {
    return mouse_controller_->SendMouseCommand(action, selected_display) == 0;
  }
  return false;
}

size_t SessionDeviceManager::HostVideoStreamCount() const {
  std::lock_guard lock(display_info_mutex_);
  return std::max(registered_display_stream_count_, display_info_list_.size());
}

#ifdef __APPLE__
uint32_t SessionDeviceManager::CreateSessionVirtualDisplay(const std::optional<SessionVirtualMode>& mode) {
  auto* mac = dynamic_cast<ScreenCapturerSck*>(screen_capturer_);
  if (!mac || !SessionVirtualSupported() || !owner_.screen_capturer_is_started_) return 0;
  if (!mode) return mac->CreateSessionVirtualDisplay();
  if (!ValidVirtualMode(*mode)) return 0;
  const auto& [width, height, hz] = *mode;
  return mac->CreateSessionVirtualDisplay(static_cast<uint32_t>(width),
                                          static_cast<uint32_t>(height), hz);
}

bool SessionDeviceManager::BindSessionVirtualDisplay(uint32_t id, std::string& key) {
  auto* mac = dynamic_cast<ScreenCapturerSck*>(screen_capturer_);
  if (!mac || !mac->BindSessionVirtualDisplay(id, key)) return false;
  return SyncDisplayInfo();
}

void SessionDeviceManager::ReleaseSessionVirtualDisplay(uint32_t id) {
  auto* mac = dynamic_cast<ScreenCapturerSck*>(screen_capturer_);
  if (!mac) return;
  if (mac->ReleaseSessionVirtualDisplay(id)) {
    owner_.selected_display_ = 0;
    ReleaseRemoteMouseButtons();
  }
  SyncDisplayInfo();
}

bool SessionDeviceManager::SessionVirtualDisplayGone(uint32_t id) {
  auto* mac = dynamic_cast<ScreenCapturerSck*>(screen_capturer_);
  return mac && mac->SessionDisplayGone(id);
}
#endif

#ifdef _WIN32
void SessionDeviceManager::EnsureSessionVirtualWorkerLocked() {
  if (session_virtual_thread_.joinable()) return;
  session_virtual_worker_stop_ = false;
  session_virtual_thread_ = std::thread([this] { RunSessionVirtualWorker(); });
}

void SessionDeviceManager::RunSessionVirtualWorker() {
  for (;;) {
    SessionVirtualJob job;
    {
      std::unique_lock lock(session_virtual_mutex_);
      session_virtual_cv_.wait(lock, [this] {
        return session_virtual_worker_stop_ || !session_virtual_jobs_.empty();
      });
      if (session_virtual_jobs_.empty()) {
        if (session_virtual_worker_stop_) return;
        continue;
      }
      job = std::move(session_virtual_jobs_.front());
      session_virtual_jobs_.pop_front();
    }

    auto* capturer = dynamic_cast<ScreenCapturerWin*>(screen_capturer_);
    if (job.create) {
      const auto release_requested = [this, id = job.id] {
        std::lock_guard lock(session_virtual_mutex_);
        auto it = session_virtual_items_.find(id);
        return it == session_virtual_items_.end() || it->second.release_requested;
      };
      std::string device, key, error;
      bool ready = false;
      if (!release_requested()) {
        ready = session_virtual_display_.Create(&device, &key, &error, job.mode);
        if (!ready) {
          LOG_WARN("Session virtual display creation failed: {}", error);
        } else if (!release_requested() &&
                   (!capturer || !capturer->BindSessionVirtualDisplay(device, key))) {
          LOG_WARN("Session virtual display is not available to capture");
          ready = false;
        }
      }
      {
        std::lock_guard lock(session_virtual_mutex_);
        auto it = session_virtual_items_.find(job.id);
        if (ready && it != session_virtual_items_.end() && !it->second.release_requested) {
          it->second.key = key;
          it->second.phase = SessionVirtualPhase::ready;
          continue;
        }
      }
      // Keep the ticket in 'creating' until rollback finishes. A disconnect
      // can cancel a queued create before it ever gets a native display key.
      bool removed = true;
      if (!key.empty()) {
        if (capturer && capturer->UnbindSessionVirtualDisplay(key)) {
          session_virtual_capture_reset_ = true;
        }
        std::string rel_err;
        removed = session_virtual_display_.ReleaseKey(key, &rel_err);
        if (!removed) LOG_WARN("Session virtual display rollback failed: {}", rel_err);
      }
      std::lock_guard lock(session_virtual_mutex_);
      auto it = session_virtual_items_.find(job.id);
      if (it == session_virtual_items_.end()) continue;
      if (!removed) {
        it->second.key = key;  // Retry only this output on the release tick.
        it->second.phase = SessionVirtualPhase::stalled;
      } else if (it->second.release_requested) {
        session_virtual_items_.erase(it);
      } else {
        it->second.phase = SessionVirtualPhase::failed;
      }
    } else {
      if (capturer && capturer->UnbindSessionVirtualDisplay(job.key)) {
        session_virtual_capture_reset_ = true;
      }
      std::string error;
      const bool removed = job.key.empty()
          ? session_virtual_display_.Release(&error)
          : session_virtual_display_.ReleaseKey(job.key, &error);
      if (!removed) LOG_WARN("Session virtual display removal failed: {}", error);
      else if (!error.empty()) LOG_WARN("Session display timing recovery: {}", error);
      std::lock_guard lock(session_virtual_mutex_);
      auto it = session_virtual_items_.find(job.id);
      if (it != session_virtual_items_.end()) {
        if (removed) session_virtual_items_.erase(it);
        else it->second.phase = SessionVirtualPhase::stalled;
      }
    }
  }
}

uint32_t SessionDeviceManager::CreateSessionVirtualDisplay(const std::optional<SessionVirtualMode>& mode) {
  const auto [width, height, hz] = mode.value_or(SessionVirtualMode{1920, 1080, 60});
  const super_screen_policy::Mode timing{width, height, hz};
  if (!super_screen_policy::ValidSessionTiming(timing)) return 0;
  auto* windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_);
  if (!windows || !SessionVirtualSupported() || !owner_.screen_capturer_is_started_) return 0;

  std::lock_guard lock(session_virtual_mutex_);
  size_t active_count = 0;
  for (const auto& [_, item] : session_virtual_items_) {
    if (item.phase == SessionVirtualPhase::creating ||
        item.phase == SessionVirtualPhase::ready ||
        item.phase == SessionVirtualPhase::releasing ||
        item.phase == SessionVirtualPhase::stalled) {
      ++active_count;
    }
  }
  if (active_count >= static_cast<size_t>(SessionVirtualDisplayWin::kMaxSessionVirtualDisplays)) {
    return 0;
  }
  if (!++session_virtual_id_) ++session_virtual_id_;
  const uint32_t id = session_virtual_id_;
  session_virtual_items_[id] = SessionVirtualItem{id, SessionVirtualPhase::creating, false, {}};
  try {
    EnsureSessionVirtualWorkerLocked();
  } catch (const std::system_error&) {
    session_virtual_items_.erase(id);
    return 0;
  }
  session_virtual_jobs_.push_back({id, true, {}, timing});
  session_virtual_cv_.notify_one();
  return id;
}

bool SessionDeviceManager::BindSessionVirtualDisplay(uint32_t id, std::string& key) {
  if (!id) return false;
  {
    std::lock_guard lock(session_virtual_mutex_);
    auto it = session_virtual_items_.find(id);
    if (it == session_virtual_items_.end() ||
        it->second.phase != SessionVirtualPhase::ready) return false;
    key = it->second.key;
  }
  return SyncDisplayInfo();
}

bool SessionDeviceManager::SessionVirtualDisplayFailed(uint32_t id) {
  std::lock_guard lock(session_virtual_mutex_);
  auto it = session_virtual_items_.find(id);
  return it != session_virtual_items_.end() &&
         (it->second.phase == SessionVirtualPhase::failed ||
          it->second.phase == SessionVirtualPhase::stalled);
}

void SessionDeviceManager::ReleaseSessionVirtualDisplay(uint32_t id) {
  if (!id) return;
  auto* windows = dynamic_cast<ScreenCapturerWin*>(screen_capturer_);
  std::string key;
  bool enqueue = false;
  {
    std::lock_guard lock(session_virtual_mutex_);
    auto it = session_virtual_items_.find(id);
    if (it == session_virtual_items_.end()) return;
    key = it->second.key;
    switch (it->second.phase) {
      case SessionVirtualPhase::idle:
        session_virtual_items_.erase(it);
        return;
      case SessionVirtualPhase::releasing:
        return;
      case SessionVirtualPhase::creating:
        it->second.release_requested = true;
        return;
      case SessionVirtualPhase::failed:
        session_virtual_items_.erase(it);
        return;
      case SessionVirtualPhase::ready:
      case SessionVirtualPhase::stalled:
        it->second.phase = SessionVirtualPhase::releasing;
        it->second.release_requested = true;
        enqueue = true;
        break;
    }
  }
  if (windows && !key.empty() && windows->UnbindSessionVirtualDisplay(key)) {
    owner_.selected_display_ = 0;
    ReleaseRemoteMouseButtons();
  }
  SyncDisplayInfo();
  if (!enqueue) return;
  std::lock_guard lock(session_virtual_mutex_);
  try {
    EnsureSessionVirtualWorkerLocked();
    session_virtual_jobs_.push_back({id, false, key});
    session_virtual_cv_.notify_one();
  } catch (const std::system_error&) {
    auto it = session_virtual_items_.find(id);
    if (it != session_virtual_items_.end()) it->second.phase = SessionVirtualPhase::stalled;
  }
}

bool SessionDeviceManager::SessionVirtualDisplayGone(uint32_t id) {
  if (session_virtual_capture_reset_.exchange(false)) {
    owner_.selected_display_ = 0;
    ReleaseRemoteMouseButtons();
  }
  {
    std::lock_guard lock(session_virtual_mutex_);
    auto it = session_virtual_items_.find(id);
    if (it != session_virtual_items_.end() && it->second.phase != SessionVirtualPhase::idle) {
      return false;
    }
  }
  SyncDisplayInfo();
  return true;
}

void SessionDeviceManager::ShutdownSessionVirtualDisplay() {
  std::vector<uint32_t> ids;
  {
    std::lock_guard lock(session_virtual_mutex_);
    for (const auto& [id, _] : session_virtual_items_) ids.push_back(id);
  }
  for (uint32_t id : ids) ReleaseSessionVirtualDisplay(id);
  {
    std::lock_guard lock(session_virtual_mutex_);
    session_virtual_worker_stop_ = true;
  }
  session_virtual_cv_.notify_all();
  if (session_virtual_thread_.joinable()) session_virtual_thread_.join();
  std::string err;
  session_virtual_display_.Release(&err);
}
#endif

#if !defined(_WIN32) && !defined(__APPLE__)
int SessionDeviceManager::SwitchDisplay(const std::string&, int display_id,
                                         const std::string* expected) {
  if (!screen_capturer_) return -1;
  const int ret = expected ? screen_capturer_->SwitchToKeyed(display_id, *expected)
                           : screen_capturer_->SwitchTo(display_id);
  if (!ret) {
    owner_.selected_display_ = display_id;
    SyncDisplayInfo();
  }
  return ret;
}
#endif

InputOutcome SessionDeviceManager::ResetToInitialDisplay() {
  if (!screen_capturer_) {
    return InputOutcome::ignored;
  }
  const int ret = screen_capturer_->ResetToInitialMonitor();
  if (ret != 0) {
    LOG_WARN("Reset to initial display failed, ret={}", ret);
    return InputOutcome::failed;
  }
  // Capture backends start at display 0. Reset the input mapping as well so
  // the next connection cannot show that display while controlling another.
  owner_.selected_display_ = 0;
  SyncDisplayInfo();
  return InputOutcome::applied;
}

std::vector<DisplayInfo> SessionDeviceManager::display_info_list() const {
  std::lock_guard<std::mutex> lock(display_info_mutex_);
  return display_info_list_;
}

shell_drag::DisplayBounds SessionDeviceManager::DisplayBoundsAt(int index) const {
  std::lock_guard lock(display_info_mutex_);
  if (index < 0 || static_cast<size_t>(index) >= display_info_list_.size()) return {};
  const auto& d = display_info_list_[index];
  return {d.left, d.top, d.right, d.bottom};
}

std::vector<HostDisplay> SessionDeviceManager::host_display_list() const {
  std::lock_guard<std::mutex> lock(display_info_mutex_);
  std::vector<HostDisplay> displays;
  displays.reserve(display_info_list_.size());
  for (const auto &display : display_info_list_) {
#ifdef _WIN32
    std::string label = GetFriendlyMonitorName(display.name);
    if (label.empty()) label = display.name;
    displays.push_back({std::move(label), display.left, display.top, display.right,
                        display.bottom});
#else
    displays.push_back({display.name, display.left, display.top, display.right,
                        display.bottom});
#endif
  }
  return displays;
}

void SessionDeviceManager::DestroyDevices() {
#if defined(_WIN32) || defined(__APPLE__)
  StopAdditionalDisplays();
#endif
#if defined(__APPLE__) || defined(_WIN32)
  audio_start_.Stop(owner_.audio_delivery_mutex_);
#endif
#ifdef _WIN32
  ShutdownSuperScreen();
  // The worker uses the capturer; let it unplug the output before both go.
  ShutdownSessionVirtualDisplay();
#endif
  session_virtual_slots_ = 0;
  owner_.screen_capturer_is_started_ = false;
  screen_sharing_power_.SetSharing(false);
  speaker_capture_.Shutdown();
  StopMouseController(true);
  if (screen_capturer_) {
    screen_capturer_->Destroy();
    delete screen_capturer_;
    screen_capturer_ = nullptr;
  }
  if (keyboard_capturer_) {
    delete keyboard_capturer_;
    keyboard_capturer_ = nullptr;
  }
}

void SessionDeviceManager::DestroyFactories() {
  delete screen_capturer_factory_;
  screen_capturer_factory_ = nullptr;
  delete device_controller_factory_;
  device_controller_factory_ = nullptr;
}

} // namespace crossdesk

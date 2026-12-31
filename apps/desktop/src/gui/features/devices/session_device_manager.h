/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-09
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SESSION_DEVICE_MANAGER_H_
#define _SESSION_DEVICE_MANAGER_H_

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <remote_action.h>
#include "minirtc.h"

#include "common/screen_lock_monitor.h"
#if defined(__APPLE__) || defined(_WIN32)
#include "deferred_audio_open.h"
#endif
#include "device_controller.h"
#include "display_info.h"
#include "platform/shell_file_drag.h"
#ifdef _WIN32
#include "platform/windows/virtual_display/mttvdd_display.h"
#include "platform/windows/virtual_display/super_screen_manager.h"
#endif
#include "features/input/captured_keyboard_queue.h"
#include "features/input/captured_mouse_queue.h"
#include "features/input/remote_mouse_buttons.h"
#include "features/input/trackpad_scroll_policy.h"
#include "screen_sharing_power.h"
#include "speaker_capture_controller.h"

struct SDL_AudioStream;

namespace crossdesk {

#ifdef __APPLE__
class PlatformMouseCapturer;
#endif

#ifdef _WIN32
class ScreenCapturerWin;
#endif

class GuiRuntime;
class DeviceControllerFactory;
class ScreenCapturerFactory;
class ScreenCapturer;

// Owns media capture/playback and remote input devices for the active GUI
// session. GuiRuntime supplies application intent; this class handles device
// creation, updates and teardown.
class SessionDeviceManager {
public:
  explicit SessionDeviceManager(GuiRuntime &owner);
  ~SessionDeviceManager();

  void Initialize();
  void UpdateInteractions();
  // Call after changing the controller map. UpdateInteractions consumes this
  // notification on the UI thread before reading the map under its mutex.
  void OnControllerConnectionsChanged() {
    cursor_capture_dirty_.store(true, std::memory_order_relaxed);
#if defined(_WIN32) || defined(__APPLE__)
    capture_chroma_dirty_.store(true, std::memory_order_release);
    display_routes_dirty_.store(true, std::memory_order_release);
#endif
  }
  void DestroyDevices();
  void DestroyFactories();

  int InitializeScreenCapturer();
  int EnsureCaptureReady();
  int StartScreenCapturer();
  int StopScreenCapturer();
  CaptureSleepProtection SystemSleepProtection() const {
    return screen_sharing_power_.SystemSleepProtection();
  }
  void ApplyCaptureSleepPreference(bool enabled);
  void SetTrueColorEnabled(bool enabled);
  // UI thread: the shared capture-cursor policy resolved from controller
  // requests and forced-embedded viewers. The next capture start and any live
  // backend switch use this value; repeated identical calls are inert.
  void SetCaptureCursorRequested(bool requested);
  // True only when the running backend's most recently applied configuration
  // embeds the cursor. Asynchronous backends (ScreenCaptureKit) report the
  // last completed configuration, never the requested one.
  bool CaptureCursorEmbedded();
#ifdef __APPLE__
  bool CaptureCursorEmbeddedOn(int slot);
#endif
  const char* CaptureBackendLabel() const;
  void OnCaptureSubscriptionChanged();
  bool IsHdrOutputActive() const;
  bool ReleaseRemoteMouseButtons();
  bool ReleaseRemoteMouseButtons(const std::string& remote_id,
                                 unsigned mask = kAllMouseButtons);
  template <typename Send>
  InputOutcome ApplyRemoteMouse(const std::string& remote_id, MouseFlag flag,
                                 Send send) {
    return remote_mouse_buttons_.Apply(remote_id, flag, std::move(send));
  }
  void ExpireSuperScreenRequests();
#ifdef _WIN32
  void SetSuperScreenRecoveryPath(const std::filesystem::path& path);
  bool SuperScreenSupported() const;
  bool SuperScreenOwnsTopology() const {
    return super_screen_owns_topology_.load(std::memory_order_acquire);
  }
  bool RequestSuperScreen(std::string remote_id,
                          const SuperScreenCommand& command);
  bool SetSuperScreenKeepOnDisconnect(const std::string& remote_id, bool keep);
  void SuperScreenOwnerDisconnected(const std::string& remote_id);
  void UpdateSuperScreen(
      const std::function<bool(const std::string&)>& owner_active);
  std::vector<SuperScreenManager::Completion> TakeSuperScreenCompletions();
  void ShutdownSuperScreen();
  bool OwnsNativeCursor() const;
  void SetNativeCursorPolicy(bool default_enabled, bool current_enabled);
  std::string SendServiceMouseCommand(int x, int y, int wheel, int flag,
                                      float dx = 0.0f, float dy = 0.0f);
#endif
  // Requests are asynchronous; Stop drains/revokes audio delivery before
  // returning so the connection peer can be destroyed safely.
  void StartSpeakerCapturer();
  void StopSpeakerCapturer();
  int StartMouseController();
  // Returns 1 while background releases are pending. force is only used
  // during final destruction after the input dispatcher has been stopped.
  int StopMouseController(bool force = false);
  int StartKeyboardCapturer();
  int StopKeyboardCapturer();
  // Forcefully tears down native keyboard/mouse capture hooks and pending
  // queues so disconnect/reconnect never inherits a dead OS event tap.
  void ForceResetInputCapture();

  // 0 = shortcuts go to the remote session (the native capture swallows them
  // locally), 1 = local shortcuts preferred (copies still reach the peer).
  // Applied at the next hook; when the capturer is already running natively
  // the mode switches immediately by re-hooking, with a forced key release
  // first so the peer never sees stuck modifiers. Inert while the Slint
  // window-event fallback is active. Backends without a shortcut policy
  // ignore the mode.
  void SetKeyboardShortcutMode(int mode);
  int GetKeyboardShortcutMode() const { return keyboard_shortcut_mode_; }

#ifdef __APPLE__
  // Game mode captures raw mouse deltas behind a hidden, frozen cursor.
  // scale_x/scale_y convert device points into the wire unit (fraction of
  // the controlled display per axis) and can be refreshed while active.
  // freeze_x/freeze_y are global Core Graphics display
  // coordinates: the capturer warps the cursor there before freezing it.
  int StartMouseCapturer(double scale_x, double scale_y, double freeze_x,
                         double freeze_y);
  int StopMouseCapturer();
  bool MouseCapturerActive() const;
  void SetMouseCapturerScale(double scale_x, double scale_y);
#endif

  int DestroyAudioOutput();
  // Serialized by GuiRuntime::audio_delivery_mutex_. Each peer has its own
  // stream so SDL mixes simultaneous playback and muting clears only that peer.
  // Open the output on the first frame and close it after the last stream ends.
  void ClearAudio(const std::string& remote_id);
  void PushAudio(const std::string& remote_id, const char *data, size_t size);
  void SetAudioVolume(const std::string& remote_id, float gain);

  bool SupportsTextInput() const;
  bool SendTextCommand(const std::string& text);
  bool SendKeyboardCommand(int key_code, bool is_down, uint32_t scan_code,
                           bool extended);
  bool SendMouseCommand(const RemoteAction &action, int selected_display);
  int SwitchDisplay(const std::string& controller, int display_id,
                    const std::string* expected = nullptr);
  InputOutcome ResetToInitialDisplay();
  size_t HostVideoStreamCount() const;
  uint8_t SessionVirtualLimit() const { return session_virtual_slots_.load(); }
  bool SessionVirtualSupported() const { return SessionVirtualLimit() > 0; }
#if defined(__APPLE__) || defined(_WIN32)
  // One additional output for the session that asked for it. The identity is
  // the macOS display ID or the Windows provisioning ticket, and zero when no
  // output can be created now.
  uint32_t CreateSessionVirtualDisplay(const std::optional<SessionVirtualMode>& mode);
  // True once the output is published on the reserved stream slot.
  bool BindSessionVirtualDisplay(uint32_t id, std::string& key);
  void ReleaseSessionVirtualDisplay(uint32_t id);
  // True once the system has removed the output.
  bool SessionVirtualDisplayGone(uint32_t id);
#endif
#ifdef _WIN32
  // Windows provisions on a worker, which can fail after creation began.
  bool SessionVirtualDisplayFailed(uint32_t id);
#endif

  // Snapshot of the capture displays. The UI thread refreshes the list every
  // tick while transport threads build host information and map mouse input
  // from it, so callers get a copy taken under the lock.
  std::vector<DisplayInfo> display_info_list() const;
  shell_drag::DisplayBounds DisplayBoundsAt(int index) const;
  // The same snapshot in the wire's host information form.
  std::vector<HostDisplay> host_display_list() const;

  // Host lock-screen level for status, automation and protected operations.
  bool IsHostScreenLocked() const {
    return host_screen_locked_.load(std::memory_order_relaxed);
  }

private:
  bool EnsureAudioOutput(const std::string& peer, const char* pcm, size_t bytes);
  void PutAudio(const std::string& peer, const char* pcm, size_t bytes);
  unsigned ReleaseMouseButtonMask(unsigned mask);
  void DrainCapturedKeyboardInput();
#ifdef __APPLE__
  // One consumer on the input queue: the exit transition travels on this
  // atomic flag instead, because a second drainer would steal and discard
  // input — and a lost button-up is a stuck button on the host. Set on the
  // capturer's tap thread, consumed with exchange(false) on the UI tick.
  std::atomic<bool> game_mode_exit_requested_{false};
  void ServiceGameModeExit();
#endif
  bool ShouldCaptureCursor() const;
  bool SyncDisplayInfo();
  void SetDisplayInfoList(std::vector<DisplayInfo> displays);
  void ResetCaptureMetrics();
  uint64_t RecordCaptureCadence(std::chrono::steady_clock::time_point now,
                                int fps, bool from_secure_desktop);

  GuiRuntime &owner_;
#if defined(__APPLE__) || defined(_WIN32)
  DeferredAudioOpen audio_start_;
#endif
  uint32_t output_device_ = 0;
  std::unordered_map<std::string, SDL_AudioStream*> output_streams_;
  // Bookkeeping for the playback queue cap: how many bytes were trimmed from
  // the head of each stream the last time its backlog exceeded the cap.
  std::unordered_map<std::string, uint64_t> output_last_pcm_ms_;
  std::unordered_map<std::string, uint64_t> output_stream_dropped_bytes_;
  std::unordered_map<std::string, float> output_stream_gains_;
  std::chrono::steady_clock::time_point next_audio_output_retry_{};
  ScreenCapturerFactory *screen_capturer_factory_ = nullptr;
  ScreenCapturer *screen_capturer_ = nullptr;
  uint64_t ForwardDisplayFrame(const std::string& stream_id,
                               MiniRtcVideoFrame& frame, bool keyframe,
                               std::chrono::steady_clock::time_point now);

  ScreenSharingPower screen_sharing_power_;
  std::string last_announced_capture_backend_;
  std::atomic<bool> cursor_capture_dirty_{true};
  std::atomic<bool> cursor_capture_requested_{false};
  SpeakerCaptureController speaker_capture_;
  std::atomic<bool> speaker_capture_desired_{false};
  DeviceControllerFactory *device_controller_factory_ = nullptr;
  MouseController *mouse_controller_ = nullptr;
  RemoteMouseButtons remote_mouse_buttons_;
  // Input is executed on a worker while the UI starts/stops this controller.
  std::mutex mouse_controller_mutex_;
  KeyboardCapturer *keyboard_capturer_ = nullptr;
#ifdef __APPLE__
  std::unique_ptr<PlatformMouseCapturer> mouse_capturer_;
  CapturedMouseQueue captured_mouse_inputs_;
  // Sender thread woken by the queue's condition variable: game-mode input
  // reaches the transport at wake latency instead of the 16 ms UI tick.
  std::thread game_mode_sender_thread_;
  std::atomic<bool> game_mode_sender_stop_{false};
  void GameModeSenderMain();
#endif
  int keyboard_shortcut_mode_ = 0;
  // Guards display_info_list_ (UI thread writes, transport threads read).
  mutable std::mutex display_info_mutex_;
  std::mutex display_sync_mutex_;
  std::vector<DisplayInfo> display_info_list_;
  size_t registered_display_stream_count_ = 0;
  std::atomic<uint8_t> session_virtual_slots_{0};
  CapturedKeyboardQueue captured_keyboard_inputs_;
#if defined(_WIN32) || defined(__OHOS__) || defined(__APPLE__)
  std::chrono::steady_clock::time_point next_keyboard_capture_retry_{};
#endif
  // Viewer-side timers live on the device tick. A reconnect or replacement
  // request gets its own deadline even when the remote ID is reused.
  struct SuperScreenDeadline {
    uint64_t binding = 0;
    uint32_t request = 0;
    std::chrono::steady_clock::time_point expires{};
  };
  std::unordered_map<std::string, SuperScreenDeadline> super_screen_deadlines_;
  std::chrono::steady_clock::time_point next_super_screen_timeout_poll_{};
#ifdef _WIN32
  // The driver helper and the topology change block for seconds, so a single
  // worker serializes provisioning and unplugging of up to 4 session outputs.
  enum class SessionVirtualPhase { idle, creating, ready, failed, releasing, stalled };
  struct SessionVirtualItem {
    uint32_t id = 0;
    SessionVirtualPhase phase = SessionVirtualPhase::idle;
    bool release_requested = false;
    std::string key;
  };
  struct SessionVirtualJob {
    uint32_t id = 0;
    bool create = false;
    std::string key;
    super_screen_policy::Mode mode{1920, 1080, 60};
  };
  void EnsureSessionVirtualWorkerLocked();
  void RunSessionVirtualWorker();
  void ShutdownSessionVirtualDisplay();
  SessionVirtualDisplayWin session_virtual_display_;
  std::thread session_virtual_thread_;
  std::mutex session_virtual_mutex_;
  std::condition_variable session_virtual_cv_;
  bool session_virtual_worker_stop_ = false;
  std::deque<SessionVirtualJob> session_virtual_jobs_;
  std::unordered_map<uint32_t, SessionVirtualItem> session_virtual_items_;
  uint32_t session_virtual_id_ = 0;
  // Set by the worker when it withdrew the stream that was being captured.
  std::atomic<bool> session_virtual_capture_reset_{false};
  SuperScreenManager super_screen_manager_;
  std::atomic<bool> super_screen_owns_topology_{false};
  bool super_screen_transitioning_ = false;
  void SetSuperScreenTopologyOwned(bool owned);
  bool RouteSuperScreenCapture(const std::wstring& device,
                               super_screen_policy::Mode mode);
  SuperScreenManager::CaptureHooks SuperScreenCaptureHooks();
  std::mutex service_mouse_mutex_;
  WindowsPixelWheelAccumulator service_wheel_accumulator_;
  unsigned service_mouse_buttons_ = 0;
  int service_mouse_x_ = 0, service_mouse_y_ = 0;
#endif
#if defined(_WIN32) || defined(__APPLE__)
  struct AdditionalDisplay;
  struct CaptureFormat {
    int short_edge = 0;
    bool true_color = false;
    bool hdr = false;
    bool desktop_mapping = true;
  };
  CaptureFormat CaptureFormatFor(const std::vector<std::string>& controllers);
  void ApplyCaptureFormat(ScreenCapturer* capturer, const CaptureFormat& format);
  void RefreshCaptureChroma(const std::vector<std::string>& controllers);
  void UpdateAdditionalDisplays(const std::vector<std::string>& controllers);
  void StopAdditionalDisplays();
  std::unordered_map<int, std::shared_ptr<AdditionalDisplay>> additional_displays_;
  std::atomic<bool> display_routes_dirty_{true};
  std::chrono::steady_clock::time_point next_output_check_{};
  std::mutex display_selection_mutex_;
  std::atomic<bool> capture_chroma_dirty_{true};
  std::chrono::steady_clock::time_point next_capture_chroma_probe_{};
#endif
  std::chrono::steady_clock::time_point last_frame_time_{};
  std::chrono::steady_clock::time_point next_capture_start_retry_{};
  std::chrono::steady_clock::time_point next_display_info_sync_{};
  std::mutex capture_metrics_mutex_;
  uint64_t capture_metrics_generation_ = 0;
  std::chrono::steady_clock::time_point capture_metrics_started_{};
  std::chrono::steady_clock::time_point last_capture_callback_{};
  uint64_t capture_callbacks_ = 0;
  uint64_t capture_secure_callbacks_ = 0;
  uint64_t capture_forwarded_ = 0, capture_send_errors_ = 0;
  int64_t capture_max_gap_us_ = 0;
  int64_t capture_send_us_ = 0, capture_max_send_us_ = 0;
  std::string last_video_frame_stream_id_;
  bool invalid_video_stream_id_logged_ = false;
  // Request an IDR on both lock and unlock so viewers see each desktop promptly.
  ScreenLockMonitor screen_lock_monitor_;
  std::atomic<bool> host_screen_locked_{false};
  std::atomic<bool> force_keyframe_on_next_frame_{false};
};

} // namespace crossdesk

#endif

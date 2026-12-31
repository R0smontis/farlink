/*
 * @Author: DI JUNKUN
 * @Date: 2026-02-27
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_CAPTURER_WIN_H_
#define _SCREEN_CAPTURER_WIN_H_

#include <Windows.h>

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "screen_capturer.h"
#include "screen_capture_method.h"
#include "privacy_controller.h"
// Relative: platform include directories stay private to the capture target.
#include "../virtual_display/virtual_display_provisioner.h"
#include "../virtual_display/super_screen_policy.h"
#include "../service/shared_capture_configuration.h"
#include "headless_recovery.h"
#include "dxgi_capture_gate.h"

namespace crossdesk {

class CapturedNv12FramePool;
class PrivacyCursorGuard;

class ScreenCapturerWin : public ScreenCapturer {
 public:
  ScreenCapturerWin();
  ~ScreenCapturerWin();

 public:
  int Init(const int fps, cb_desktop_data cb) override;
  int Destroy() override;
  int Start(bool show_cursor) override;
  void SetCaptureShortEdge(int pixels);
  void SetTrueColorEnabled(bool enabled) override {
    std::lock_guard<std::mutex> lock(impl_mutex_);
    true_color_ = enabled;
    if (impl_) impl_->SetTrueColorEnabled(enabled);
  }
  int Stop() override;
  // Queues the change for the capture-management thread, which applies it to
  // the current backend (including secure-desktop capture).
  int SetCursorCapture(bool enabled) override {
    show_cursor_.store(enabled, std::memory_order_relaxed);
    cursor_capture_dirty_.store(true, std::memory_order_relaxed);
    return 0;
  }
  // The last successfully applied composition policy. Backends report any
  // cursor already present in the desktop through per-frame metadata.
  bool CaptureCursorEmbedded() override {
    return running_.load(std::memory_order_relaxed) &&
           applied_show_cursor_.load(std::memory_order_relaxed);
  }

  int Pause(int monitor_index) override;
  int Resume(int monitor_index) override;

  int SwitchTo(int monitor_index) override;
  int SwitchToKeyed(int monitor_index, const std::string& key) override;
  int ResetToInitialMonitor() override;

  std::vector<DisplayInfo> GetDisplayInfoList() override;
  int GetCurrentMonitorIndex() const override;
  const char* CaptureBackendLabel() const override;
  void SetHdrEnabled(bool enabled) override {
    hdr_enabled_.store(enabled, std::memory_order_relaxed);
    std::lock_guard lock(impl_mutex_);
    if (impl_) impl_->SetHdrEnabled(enabled);
  }
  void SetDesktopHdrMapping(bool enabled) override {
    std::lock_guard lock(impl_mutex_);
    desktop_hdr_mapping_ = enabled;
    if (impl_) impl_->SetDesktopHdrMapping(enabled);
  }
  bool IsHdrOutputActive() const override {
    std::lock_guard lock(impl_mutex_);
    return impl_ && impl_->IsHdrOutputActive();
  }
  bool OwnsNativeCursor() const { return native_cursor_owned_.load(); }
  void SetNativeCursorPolicy(bool default_enabled, bool current_enabled) {
    native_cursor_default_.store(default_enabled);
    native_cursor_enabled_.store(current_enabled);
  }
  void SetPrivacyController(PrivacyController* privacy) override { privacy_ = privacy; }
  // Set before Init(), while capture is stopped.
  void SetUnattendedHost(bool enabled) { unattended_host_ = enabled; }
  // Pins the existing video stream slot 0 to a confirmed virtual output.
  void SetSuperScreenDisplay(const std::wstring& device_name,
                             super_screen_policy::Mode mode);
  void SetSuperScreenTopologyOwned(bool owned);
  // Only bind a reserved stream to the exact source and target provisioned
  // for this session. Windows can reuse a GDI name after a topology change.
  bool BindSessionVirtualDisplay(const std::string& display_device,
                                 const std::string& expected_key);
  // Returns true if removing the selected session output reset capture to 0.
  bool UnbindSessionVirtualDisplay(const std::string& display_key = {});
  bool HasCapturedCurrentOutput() const { return frame_generation_.Ready(); }
  bool AllowsAdditionalOutput(int slot, void* monitor);
  // Query synchronously inside the frame callback, on the delivering thread.
  // This describes the actual frame, independently of service status polling.
  static bool CurrentFrameIsFromSecureDesktop();

 private:
  std::atomic<bool> hdr_enabled_{false};
  std::unique_ptr<ScreenCapturer> impl_;
  // Serializes backend replacement (secure-desktop recovery runs on the
  // management thread) against the public entry points that dereference it.
  // Lock order: impl_mutex_ before alias_mutex_; never the reverse.
  mutable std::mutex impl_mutex_;
  bool true_color_ = false;
  bool desktop_hdr_mapping_ = false;
  int capture_short_edge_ = 0;
  bool unattended_host_ = false;
  bool PrepareUnattendedDisplay();
  void UpdateNativeCursor(ScreenCapturer* backend);
  void ReleaseNativeCursor();
  std::unique_ptr<PrivacyCursorGuard> native_cursor_guard_;
  std::atomic<bool> native_cursor_owned_{false};
  std::atomic<bool> native_cursor_transition_{false};
  std::atomic<bool> native_cursor_default_{true}, native_cursor_enabled_{true};
  ULONGLONG next_native_cursor_retry_ = 0;
  PrivacyController* privacy_ = nullptr;
  void NotifyPrivacyCapture(bool running);
  int fps_ = 60;
  cb_desktop_data MakeBackendCallback(std::shared_ptr<CaptureStartupGate> startup = {});
  cb_desktop_data cb_orig_;
  CaptureFrameGeneration frame_generation_;
  int RetireBackend();

  // Prepare a complete mapping before starting a candidate. Only a successful
  // start replaces the published display identities and wire slots.
  struct DisplayAliases {
    std::unordered_map<void*, size_t> handles;
    std::unordered_map<std::string, size_t> stream_ids;
    std::vector<DisplayInfo> canonical;
    std::vector<int> backend_to_canonical;

    int BackendIndex(int slot) const;
  };
  std::mutex alias_mutex_;
  DisplayAliases aliases_;
  struct BoundSessionVirtual {
    int slot = -1;
    std::string name;
    std::string key;
    uint64_t binding;
  };
  int session_virtual_slot_index_ = -1;
  int session_virtual_slot_capacity_ = 0;
  std::vector<BoundSessionVirtual> session_virtual_displays_;
  uint64_t session_virtual_generation_ = 0;
  bool IsSessionVirtualSlotLocked(int slot) const {
    return session_virtual_slot_index_ >= 0 && slot >= session_virtual_slot_index_;
  }
  const BoundSessionVirtual* SessionOutputLocked(int slot) const;
  bool SessionOutputCurrentLocked(int slot) const;
  void ClearSessionDisplayLocked(const std::string& display_key = {});
  std::atomic<bool> session_refresh_pending_{false};
  std::condition_variable session_refresh_complete_;
  std::atomic<bool> invalid_stream_id_logged_{false};
  std::atomic<bool> native_output_logged_{false};
  std::atomic<bool> native_output_error_logged_{false};
  std::atomic<bool> running_{false};
  std::atomic<bool> super_screen_requested_{false};
  // Starts before driver provisioning; ends only after restoration and unplug.
  std::atomic<bool> super_screen_topology_owned_{false};
  // Serialize a new owner with any headless operation already past its probe.
  std::mutex headless_transition_mutex_;
  bool SuperScreenOwnsTopology() const {
    return super_screen_topology_owned_.load(std::memory_order_acquire) ||
           super_screen_requested_.load(std::memory_order_acquire);
  }
  std::atomic<int> super_screen_width_{0}, super_screen_height_{0};
  std::wstring super_screen_device_name_;  // updated before Start, under alias_mutex_
  std::atomic<ULONGLONG> last_capture_progress_tick_{0};
  std::atomic<bool> backend_frame_received_{false}, backend_reset_pending_{false};
  std::atomic<bool> display_probe_requested_{false};
  ULONGLONG last_display_probe_tick_ = 0;
  ULONGLONG last_capture_retry_tick_ = 0;
  HeadlessRecovery headless_recovery_;
  std::atomic<bool> paused_{false};
  std::atomic<bool> show_cursor_{true};
  std::atomic<bool> cursor_capture_dirty_{false};
  std::atomic<bool> applied_show_cursor_{true};
  // GUI sessions provision on a worker and release after Stop(). Machine
  // hosts prepare before signaling, revalidate before capture, and retain
  // the monitor until a physical screen returns or Destroy() runs.
  // The management thread adopts the output once virtual_display_ready_ is
  // set, trying the same ordered backends on the replacement target.
  VirtualDisplayProvisioner virtual_display_;
  std::thread virtual_display_thread_;
  std::atomic<bool> virtual_display_ready_{false};
  std::atomic<bool> virtual_display_busy_{false};
  ULONGLONG last_virtual_adoption_tick_ = 0;
  ULONGLONG physical_display_since_ = 0;
  // A phantom desktop can return on the same DISPLAYn without ever acquiring
  // usbmmidd. Remember that transition independently of virtual ownership.
  bool physical_mode_recovery_pending_ = false;
  unsigned physical_mode_restore_attempts_ = 0;
  // Protected by alias_mutex_. The virtual screen and then the returning
  // physical screen replace the same active wire slot explicitly.
  std::string replacement_display_name_;
  int replacement_display_slot_ = -1;
  std::atomic<int> monitor_index_{0};
  std::atomic<bool> secure_desktop_capture_active_{false};
  std::atomic<bool> post_secure_desktop_waiting_for_frame_{false};
  std::atomic<ULONGLONG> post_secure_desktop_started_tick_{0};
  std::thread secure_capture_thread_;
  HANDLE secure_frame_mapping_ = nullptr;
  HANDLE secure_frame_ready_event_ = nullptr;
  uint8_t* secure_frame_view_ = nullptr;
  size_t secure_frame_view_size_ = 0;
  DWORD secure_shared_session_id_ = 0xFFFFFFFF;
  SharedCaptureConfiguration secure_shared_configuration_;
  bool secure_shared_capture_started_ = false;
  bool secure_shared_start_pending_ = false;
  ULONGLONG secure_shared_last_keepalive_ = 0;
  std::shared_ptr<CapturedNv12FramePool> native_frame_pool_;

  DisplayAliases PrepareAliasesLocked(const std::vector<DisplayInfo>& current,
                                      bool stable_slots) const;
  void RebuildAliasesFromImpl();  // Requires impl_mutex_.
  bool TryStartBackend(std::unique_ptr<ScreenCapturer> candidate,
                       int monitor_index);
  bool StartPreferredBackend(int monitor_index,
      ScreenCaptureMethod after = ScreenCaptureMethod::Auto);
  void ResetPostSecureDesktopState(bool secure = false);
  void EmitCapturedFrame(unsigned char* data, int size, int width, int height,
                         const char* stream_id,
                         const MiniRtcNativeVideoFrame* native_frame = nullptr,
                         bool from_secure_desktop = false);
  void StopSecureCaptureThread();
  bool RestartCaptureBackendAfterSecureDesktop();
  void CheckCaptureProgress(ULONGLONG now);
  void UpdateHeadlessDisplay(ULONGLONG now);
  void CheckDisplayPresence(ULONGLONG now);
  int SwitchToImpl(int monitor_index, const std::string* expected);
  void RestorePhysicalDisplay();
  void RestorePhysicalDisplayMode();
  // Virtual display provisioning runs off the caller's thread.
  void JoinVirtualDisplayThread();
  void BeginVirtualDisplayProvisioning();
  void BeginVirtualDisplayRelease();
  // Management thread: once the worker plugged the virtual display, replace
  // the GDI compatibility backend with a GPU backend on that display.
  void MaybeAdoptVirtualDisplay();
  bool ApplyCursorCaptureSetting();
  void SecureDesktopCaptureLoop();
  bool GetCurrentCaptureRegion(int* left, int* top, int* width, int* height,
                               std::string* display_name);
  bool StartSecureDesktopSharedCapture(DWORD session_id, int left, int top,
                                       int width, int height,
                                       const std::string& stage,
                                       const std::string& desktop,
                                       bool show_cursor, int fps,
                                       std::string* error_out);
  void StopSecureDesktopSharedCapture(DWORD session_id);
  bool OpenSecureDesktopSharedFrame(DWORD session_id, size_t min_size,
                                    std::string* error_out);
  bool ReadSecureDesktopSharedFrame(DWORD wait_ms,
                                    std::vector<uint8_t>* nv12_frame_out,
                                    int* width_out, int* height_out,
                                    std::string* error_out);
  void CloseSecureDesktopSharedFrame();
};
}  // namespace crossdesk
#endif

/*
 * @Author: DI JUNKUN
 * @Date: 2024-10-17
 * Copyright (c) 2024 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_CAPTURER_SCK_H_
#define _SCREEN_CAPTURER_SCK_H_

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "screen_capturer.h"

#include "../virtual_display/mac_session_displays.h"
#include "../virtual_display/mac_virtual_display_provisioner.h"

namespace crossdesk {

// Keep the platform-only slot hook off the shared ScreenCapturer plugin ABI.
class MacSessionCapture : public ScreenCapturer {
 public:
  virtual void SetCaptureShortEdge(int pixels) = 0;
  virtual bool BindSessionDisplay(uint32_t id, std::string& key) = 0;
  virtual bool UnbindSessionDisplay(uint32_t id) = 0;
};

class ScreenCapturerSck : public ScreenCapturer {
 public:
  ScreenCapturerSck();
  ~ScreenCapturerSck();

 public:
  int Init(const int fps, cb_desktop_data cb) override;
  void SetPrivacyController(PrivacyController* privacy) override;
  void SetCaptureShortEdge(int pixels);
  void SetTrueColorEnabled(bool enabled) override;
  void SetHdrEnabled(bool enabled) override;
  bool IsHdrOutputActive() const override;
  int Destroy() override;
  int Start(bool show_cursor) override;
  int SetCursorCapture(bool show_cursor) override {
    return screen_capturer_sck_impl_
               ? screen_capturer_sck_impl_->SetCursorCapture(show_cursor)
               : -1;
  }
  bool CaptureCursorEmbedded() override {
    return screen_capturer_sck_impl_ &&
           screen_capturer_sck_impl_->CaptureCursorEmbedded();
  }
  int Stop() override;

  int Pause(int monitor_index) override;
  int Resume(int monitor_index) override;

  int SwitchTo(int monitor_index) override;
  int SwitchToKeyed(int monitor_index, const std::string& key) override;
  int ResetToInitialMonitor() override;

  std::vector<DisplayInfo> GetDisplayInfoList() override;
  const char* CaptureBackendLabel() const override { return "ScreenCaptureKit"; }
  static constexpr int kMaxSessionVirtualDisplays =
      mac_virtual_display_policy::kMaxSessionVirtualDisplays;
  static bool SessionVirtualSupported();
  // Capture management thread only. Poll Bind until the requested desktop
  // is online, and SessionDisplayGone after release before reusing its ID.
  uint32_t CreateSessionVirtualDisplay();
  uint32_t CreateSessionVirtualDisplay(uint32_t width, uint32_t height,
                                       double refresh_hz = 60.0);
  bool BindSessionVirtualDisplay(uint32_t id, std::string& key);
  // True only if the selected stream was reset to the initial monitor.
  bool ReleaseSessionVirtualDisplay(uint32_t id);
  bool SessionDisplayGone(uint32_t id);

  void OnFrame();

 protected:
  void CleanUp();

 private:
  std::unique_ptr<MacSessionCapture> CreateScreenCapturerSck();

 private:
  int _fps;
  cb_desktop_data on_data_;
  unsigned char* nv12_frame_ = nullptr;
  bool inited_ = false;

  // thread
  std::thread capture_thread_;
  std::atomic_bool running_;

 private:
  std::unique_ptr<MacSessionCapture> screen_capturer_sck_impl_;
  PrivacyController* privacy_ = nullptr;
  int capture_short_edge_ = 0;
  bool true_color_enabled_ = false;
  bool hdr_enabled_ = false;

 public:
  // ── Virtual display lifecycle (macOS 11+) ────────────────────────────
  // macOS counterpart of the Windows usbmmidd provisioning path. The
  // capturer does NOT automatically create a virtual display because on
  // macOS 27.x creation is effectively permanent for the user session
  // (see mac_virtual_display.h). Instead the host runtime opts in:
  //
  //   - SetVirtualDisplayEnabled(true) before Init() requests creation of
  //     a virtual display when capture starts on a headless host (zero
  //     active displays); the presence check is repeated at the next
  //     capture start until a virtual display is actually acquired.
  //   - SetVirtualDisplaySpec() configures the desired logical resolution
  //     and HiDPI mode. Ignored once the display has been created (macOS
  //     27.x cannot reconfigure).
  //
  // The provisioner instance is process-lifetime. Even if capture stops,
  // the display is intentionally kept alive — destroying it would not
  // remove it from the system on macOS 27.x anyway, and destroying+
  // recreating would risk further leaks.
  void SetVirtualDisplayEnabled(bool enabled) {
    virtual_display_enabled_ = enabled;
  }
  void SetVirtualDisplaySpec(const MacVirtualDisplaySpec& spec) {
    virtual_display_spec_ = spec;
  }
  // Exposed for diagnostics: the active provisioner, or nullptr if the
  // feature is disabled or the runtime unsupported.
  const MacVirtualDisplayProvisioner* virtual_display() const {
    return virtual_display_enabled_ ? &virtual_display_ : nullptr;
  }

 private:
  // Called from Start() before the capturer begins. Creates the virtual
  // display if policy says we need one. Failure is logged but never
  // blocks capture — physical-display capture is the fallback.
  void MaybeProvisionVirtualDisplay();
  bool virtual_display_enabled_ = false;
  MacVirtualDisplaySpec virtual_display_spec_;
  MacVirtualDisplayProvisioner virtual_display_;
  // Keep the CG handle alive while its output is offline on systems
  // where releasing the object alone may leak a desktop.
  MacSessionDisplays<MacVirtualDisplay> session_displays_;
  size_t session_capacity_ = 0;
};
}  // namespace crossdesk
#endif

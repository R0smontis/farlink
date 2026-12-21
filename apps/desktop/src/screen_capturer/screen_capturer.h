/*
 * @Author: DI JUNKUN
 * @Date: 2023-12-15
 * Copyright (c) 2023 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_CAPTURER_H_
#define _SCREEN_CAPTURER_H_

#include <functional>

#include "display_info.h"
#include "minirtc.h"

namespace crossdesk {

class PrivacyController;

class ScreenCapturer {
 public:
  // Windows backends emit a control-only callback BEFORE automatic recovery.
  // No video buffer accompanies this notification; wrappers must consume it.
  static constexpr int kBackendReset = -1;
  // Display geometry/availability changed; keep the session and privacy intent.
  static constexpr int kDisplayTopologyChanged = -2;
  // |stream_id| is a logical MiniRTC stream ID (DisplayN), not a platform
  // display name or physical handle. |native_frame| is borrowed for the
  // duration of the callback; retain its owner before using it asynchronously.
  typedef std::function<void(unsigned char* data, int size, int width,
                             int height, const char* stream_id,
                             const MiniRtcNativeVideoFrame* native_frame)>
      cb_desktop_data;

 public:
  virtual ~ScreenCapturer() {}

 public:
  virtual int Init(const int fps, cb_desktop_data cb) = 0;
  virtual void SetPrivacyController(PrivacyController*) {}
  virtual int Destroy() = 0;
  virtual int Start(bool show_cursor) = 0;
  virtual int Stop() = 0;
  virtual int Pause(int monitor_index) = 0;
  virtual int Resume(int monitor_index) = 0;

  virtual std::vector<DisplayInfo> GetDisplayInfoList() = 0;
  virtual int SwitchTo(int monitor_index) = 0;
  virtual int ResetToInitialMonitor() = 0;
  // Append virtual methods to preserve existing WGC plugin vtable slots.
  // Backends without index reporting retain the default primary index.
  virtual int GetCurrentMonitorIndex() const { return 0; }
  // True-color capture: request 4:4:4 pixel formats (xf44/444v) instead of
  // the default 4:2:0 NV12 output. Backends without a 4:4:4 path ignore this.
  // Must be safe to call before Start() and while a stream is live; the
  // backend applies it through its normal reconfiguration path.
  virtual void SetTrueColorEnabled(bool enabled) { (void)enabled; }
  // Live capture-cursor switch used by host-side cursor-mode negotiation.
  // |enabled| true embeds the system cursor in captured frames so controllers
  // must not draw their own; false excludes it from capture. Backends without
  // a live path return non-zero and keep their current behavior. Must be safe
  // while a stream is live and when capture is stopped (the next Start uses
  // the value). Append-only virtual: do not reorder existing slots.
  virtual int SetCursorCapture(bool enabled) {
    (void)enabled;
    return -1;
  }
  // True only when the cursor is actually embedded in frames produced by the
  // running backend's most recently applied configuration. Asynchronous
  // backends must report the last completed configuration, not the request.
  virtual bool CaptureCursorEmbedded() { return false; }
  // Unsupported backends must never fall back to an unchecked slot switch.
  virtual int SwitchToKeyed(int, const std::string&) { return -1; }
  virtual const char* CaptureBackendLabel() const { return ""; }
  virtual void SetHdrEnabled(bool enabled) { (void)enabled; }
  virtual bool IsHdrOutputActive() const { return false; }
  // Appended after existing plugin slots. Main10 surfaces own their display
  // mapping, whereas desktop PQ output targets 203-nit diffuse white.
  virtual void SetDesktopHdrMapping(bool enabled) { (void)enabled; }
};
}  // namespace crossdesk
#endif

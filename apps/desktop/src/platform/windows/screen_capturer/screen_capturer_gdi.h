/*
 * @Author: DI JUNKUN
 * @Date: 2026-02-27
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_CAPTURER_GDI_H_
#define _SCREEN_CAPTURER_GDI_H_

#include <Windows.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "captured_nv12_frame.h"
#include "rd_log.h"
#include "screen_capturer.h"
#include "i444_frame.h"

namespace crossdesk {

class ScreenCapturerGdi : public ScreenCapturer {
 public:
  ScreenCapturerGdi();
  ~ScreenCapturerGdi();

 public:
  int Init(const int fps, cb_desktop_data cb) override;
  int Destroy() override;
  int Start(bool show_cursor) override;
  void SetTrueColorEnabled(bool enabled) override { true_color_.store(enabled); }
  int Stop() override;
  int SetCursorCapture(bool enabled) override {
    show_cursor_.store(enabled, std::memory_order_relaxed);
    return 0;
  }

  int Pause(int monitor_index) override;
  int Resume(int monitor_index) override;

  int SwitchTo(int monitor_index) override;
  int SwitchToKeyed(int slot, const std::string& key) override;
  int ResetToInitialMonitor() override;

  std::vector<DisplayInfo> GetDisplayInfoList() override {
    return display_info_list_;
  }
  int GetCurrentMonitorIndex() const override {
    return monitor_index_.load(std::memory_order_relaxed);
  }

 private:
  static BOOL CALLBACK EnumMonitorProc(HMONITOR hMonitor, HDC, LPRECT,
                                       LPARAM data);
  void EnumerateDisplays();
  void CaptureLoop();

 private:
  std::vector<DisplayInfo> display_info_list_;
  std::atomic<bool> running_{false};
  std::atomic<bool> paused_{false};
  std::atomic<int> monitor_index_{0};
  int initial_monitor_index_ = 0;
  std::atomic<bool> show_cursor_{true};
  std::thread thread_;
  std::atomic<bool> true_color_{false};
  minirtc::I444FramePool planar_frames_;
  int fps_ = 60;
  cb_desktop_data callback_ = nullptr;

  std::shared_ptr<CapturedNv12FramePool> cpu_frames_;
};
}  // namespace crossdesk

#endif

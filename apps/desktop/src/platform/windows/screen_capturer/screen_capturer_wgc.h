#ifndef _SCREEN_CAPTURER_WGC_H_
#define _SCREEN_CAPTURER_WGC_H_

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "screen_capturer.h"
#include "i444_frame.h"
#include "wgc_session.h"
#include "wgc_session_impl.h"

namespace crossdesk {

class ScreenCapturerWgc : public ScreenCapturer,
                          public WgcSession::wgc_session_observer {
 public:
  ScreenCapturerWgc();
  ~ScreenCapturerWgc();

 public:
  bool IsWgcSupported();

  int Init(const int fps, cb_desktop_data cb) override;
  int Destroy() override;
  int Start(bool show_cursor) override;
  void SetTrueColorEnabled(bool enabled) override { true_color_.store(enabled); }
  void SetHdrEnabled(bool enabled) override { hdr_enabled_.store(enabled); }
  bool WantsHdr10() const override { return hdr_enabled_.load() && true_color_.load(); }
  void SetDesktopHdrMapping(bool enabled) override { desktop_hdr_mapping_.store(enabled); }
  bool DesktopHdrMapping() const override { return desktop_hdr_mapping_.load(); }
  bool IsHdrOutputActive() const override { return hdr_source_.load(); }
  int Stop() override;
  int SetCursorCapture(bool enabled) override;

  int Pause(int monitor_index) override;
  int Resume(int monitor_index) override;

  std::vector<DisplayInfo> GetDisplayInfoList() { return display_info_list_; }

  int SwitchTo(int monitor_index);
  int SwitchToKeyed(int slot, const std::string& key) override;
  int ResetToInitialMonitor() override;

  void OnFrame(const WgcSession::wgc_session_frame& frame, int id);

 protected:
  void CleanUp();
  int RebuildSessions(int preferred_monitor_index);
  int StartSessions(bool show_cursor);

 private:
  std::vector<DisplayInfo> display_info_list_;
  int monitor_index_ = 0;
  int initial_monitor_index_ = 0;

 private:
  class WgcSessionInfo {
   public:
    std::shared_ptr<WgcSession> session_;
    bool inited_ = false;
    bool running_ = false;
    bool paused_ = false;
  };

  std::vector<WgcSessionInfo> sessions_;

  std::atomic_bool running_{false};
  std::atomic_bool inited_{false};

  std::atomic<bool> true_color_{false};
  std::atomic<bool> hdr_enabled_{false};
  std::atomic<bool> desktop_hdr_mapping_{false};
  std::atomic<bool> hdr_source_{false};
  minirtc::I444FramePool planar_frames_;
  int fps_ = 60;

  cb_desktop_data on_data_ = nullptr;

  unsigned char* nv12_frame_ = nullptr;
  unsigned char* nv12_frame_scaled_ = nullptr;
  int nv12_width_ = 0;
  int nv12_height_ = 0;

  std::mutex frame_mutex_;
};
}  // namespace crossdesk
#endif

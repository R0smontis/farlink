/*
 * @Author: DI JUNKUN
 * @Date: 2026-02-27
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_CAPTURER_DXGI_H_
#define _SCREEN_CAPTURER_DXGI_H_

#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "display_color_state.h"
#include "dxgi_cursor_state.h"
#include "dxgi_color_probe.h"
#include "dxgi_capture_gate.h"
#include "captured_nv12_frame.h"
#include "rd_log.h"
#include "screen_capturer.h"
#include "i444_frame.h"
#include "stable_display_slots.h"

namespace crossdesk {

class CursorFrameCompositor;
class DxgiNv12Frames;
class ScRgbNormalizer;

class ScreenCapturerDxgi : public ScreenCapturer {
 public:
  ScreenCapturerDxgi();
  ~ScreenCapturerDxgi();

 public:
  int Init(const int fps, cb_desktop_data cb) override;
  int Destroy() override;
  int Start(bool show_cursor) override;
  // Additional outputs must not reset the primary duplication's pointer
  // visibility evidence when they start, change mode or retire.
  void UseIndependentPointerPlane() { cursor_state_ = &local_cursor_state_; }
  void SetTrueColorEnabled(bool enabled) override { true_color_.store(enabled); }
  void SetCaptureShortEdge(int pixels) { capture_short_edge_.store(pixels); }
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

  // Rebuild the selected output on the capture thread, never on the caller.
  void RequestTopologyRefresh() { topology_refresh_requested_.store(true); }

  // Session binding needs the new slot before the next periodic topology poll.
  // Recreate the duplication on the capture thread if its topology changed.
  std::vector<DisplayInfo> RefreshDisplayInfoList() {
    auto lock = capture_gate_.LockForControl();
    if (EnumerateDisplays()) RequestTopologyRefresh();
    return display_info_list_;
  }

  std::vector<DisplayInfo> GetDisplayInfoList() override {
    auto lock = capture_gate_.LockForControl();
    return display_info_list_;
  }
  int GetCurrentMonitorIndex() const override {
    return monitor_index_.load(std::memory_order_relaxed);
  }
  void SetHdrEnabled(bool enabled) override {
    hdr_enabled_.store(enabled, std::memory_order_relaxed);
  }
  bool IsHdrOutputActive() const override { return hdr_source_.load(); }
  void SetDesktopHdrMapping(bool enabled) override { desktop_hdr_mapping_.store(enabled); }

 private:
  int SwitchToLocked(int monitor_index);
  struct FrameCursor;
  bool EnumerateDisplays();
  bool TopologyCurrent() const;
  bool CreateDuplicationForMonitor(int monitor_index);
  void CaptureLoop();
  bool StageTexture(ID3D11Texture2D* texture);
  bool StageTexture(ID3D11Texture2D* texture,
                    const D3D11_TEXTURE2D_DESC& source_desc);
  ID3D11Texture2D* NormalizeScRgbFrame(int monitor_index,
                                       ID3D11Texture2D* source, bool request_pq,
                                       int short_edge);
  void RefreshDisplayColorState(int monitor_index);
  OwnedCapturedNv12Frame ConvertFrame(int frame_monitor, const FrameCursor& cursor,
                                      bool* cursor_embedded,
                                      CursorFrameCompositor& compositor, bool true_color,
                                      const MiniRtcNativeVideoFrame*& planar,
                                      bool* still_drawing = nullptr);
  void ReleaseDuplication();
  HRESULT ReleaseAcquiredFrame();

 private:
  DxgiCursorState local_cursor_state_;
  DxgiCursorState* cursor_state_ = &SharedDxgiCursorState();
  std::vector<DisplayInfo> display_info_list_;
  std::vector<Microsoft::WRL::ComPtr<IDXGIOutput>> outputs_;
  Microsoft::WRL::ComPtr<IDXGIFactory1> topology_factory_;
  StableDisplaySlots display_slots_;
  std::atomic<bool> topology_refresh_requested_{false};

  Microsoft::WRL::ComPtr<ID3D11Device> d3d_device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3d_context_;
  Microsoft::WRL::ComPtr<IDXGIOutputDuplication> duplication_;
  bool frame_acquired_ = false;  // Guarded by capture_gate_ while capturing.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
  // A texture's description is fixed at creation; valid whenever staging_ is set.
  D3D11_TEXTURE2D_DESC staging_desc_{};
  std::unique_ptr<DxgiNv12Frames> gpu_frames_;
  // The capture device owns this pass; reset it whenever that device changes.
  std::unique_ptr<ScRgbNormalizer> scrgb_normalizer_;
  // Per-output active color mode. HDR can change while the output stays
  // selected, so this is refreshed while FP16 frames arrive.
  DisplayColorState color_state_;
  DxgiColorProbe color_probe_;
  DxgiColorProbe::Device color_device_{};
  ULONGLONG next_color_query_tick_ = 0;
  // Once the FP16 path fails, ask DXGI for its 8-bit conversion instead of
  // corrupting or dropping every frame. A new capturer instance retries.
  bool fp16_duplication_disabled_ = false;
  bool logged_unexpected_format_ = false;
  bool logged_fp16_failure_ = false;
  DXGI_MODE_ROTATION rotation_ = DXGI_MODE_ROTATION_IDENTITY;
  uint64_t duplication_generation_ = 0;
  bool software_cursor_output_ = false;
  int last_logged_cursor_embedding_ = -1;

  std::atomic<bool> running_{false};
  std::atomic<bool> paused_{false};
  std::atomic<int> monitor_index_{0};
  std::atomic<bool> show_cursor_{true};
  std::thread thread_;
  std::atomic<bool> true_color_{false};
  std::atomic<int> capture_short_edge_{0};
  std::atomic<bool> hdr_enabled_{false};
  std::atomic<bool> desktop_hdr_mapping_{false};
  std::atomic<bool> hdr_source_{false};
  minirtc::I444FramePool planar_frames_;
  int fps_ = 60;
  cb_desktop_data callback_ = nullptr;
  DxgiCaptureGate capture_gate_;

  std::shared_ptr<CapturedNv12FramePool> cpu_frames_;
  std::vector<uint8_t> rotated_frame_;
};
}  // namespace crossdesk

#endif

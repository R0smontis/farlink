#include "screen_capturer_sck.h"

#include <CoreGraphics/CoreGraphics.h>

#include <optional>

#include "../virtual_display/mac_virtual_display_policy.h"
#include "rd_log.h"

namespace crossdesk {

ScreenCapturerSck::ScreenCapturerSck() {}
ScreenCapturerSck::~ScreenCapturerSck() {}

void ScreenCapturerSck::SetPrivacyController(PrivacyController* privacy) {
  privacy_ = privacy;
  if (screen_capturer_sck_impl_)
    screen_capturer_sck_impl_->SetPrivacyController(privacy);
}

void ScreenCapturerSck::SetTrueColorEnabled(bool enabled) {
  true_color_enabled_ = enabled;
  if (screen_capturer_sck_impl_)
    screen_capturer_sck_impl_->SetTrueColorEnabled(enabled);
}

int ScreenCapturerSck::Init(const int fps, cb_desktop_data cb) {
  if (cb) {
    on_data_ = cb;
  } else {
    LOG_ERROR("cb is null");
    return -1;
  }

  screen_capturer_sck_impl_ = CreateScreenCapturerSck();
  screen_capturer_sck_impl_->SetPrivacyController(privacy_);
  screen_capturer_sck_impl_->SetTrueColorEnabled(true_color_enabled_);
  const int ret = screen_capturer_sck_impl_->Init(fps, on_data_);
  if (ret != 0) {
    screen_capturer_sck_impl_.reset();
    return ret;
  }

  return 0;
}

int ScreenCapturerSck::Destroy() {
  if (screen_capturer_sck_impl_) {
    screen_capturer_sck_impl_->Destroy();
  }
  return 0;
}

int ScreenCapturerSck::Start(bool show_cursor) {
  if (!screen_capturer_sck_impl_) {
    return -1;
  }

  // Provision the virtual display before capture starts. This is a no-op
  // when the feature is disabled, the runtime unsupported, or physical
  // displays are present. Failure is logged but never blocks capture.
  MaybeProvisionVirtualDisplay();

  return screen_capturer_sck_impl_->Start(show_cursor);
}

int ScreenCapturerSck::Stop() {
  if (screen_capturer_sck_impl_) {
    screen_capturer_sck_impl_->Stop();
  }
  return 0;
}

int ScreenCapturerSck::Pause(int monitor_index) {
  if (screen_capturer_sck_impl_) {
    return screen_capturer_sck_impl_->Pause(monitor_index);
  }
  return 0;
}

int ScreenCapturerSck::Resume(int monitor_index) {
  if (screen_capturer_sck_impl_) {
    return screen_capturer_sck_impl_->Resume(monitor_index);
  }
  return 0;
}

int ScreenCapturerSck::SwitchToKeyed(int index, const std::string& key) {
  return screen_capturer_sck_impl_ ? screen_capturer_sck_impl_->SwitchToKeyed(index, key) : -1;
}

int ScreenCapturerSck::SwitchTo(int monitor_index) {
  if (screen_capturer_sck_impl_) {
    return screen_capturer_sck_impl_->SwitchTo(monitor_index);
  }

  return -1;
}

int ScreenCapturerSck::ResetToInitialMonitor() {
  if (screen_capturer_sck_impl_) {
    return screen_capturer_sck_impl_->ResetToInitialMonitor();
  }
  return -1;
}

std::vector<DisplayInfo> ScreenCapturerSck::GetDisplayInfoList() {
  if (screen_capturer_sck_impl_) {
    return screen_capturer_sck_impl_->GetDisplayInfoList();
  }

  return std::vector<DisplayInfo>();
}

void ScreenCapturerSck::OnFrame() {}

void ScreenCapturerSck::CleanUp() {}

// ── Virtual display lifecycle ───────────────────────────────────────────

void ScreenCapturerSck::MaybeProvisionVirtualDisplay() {
  const auto count_active_displays = []() -> std::optional<uint32_t> {
    uint32_t count = 0;
    const auto status = CGGetActiveDisplayList(0, nullptr, &count);
    if (status != kCGErrorSuccess) {
      LOG_WARN("macOS virtual display: cannot determine active display count "
               "(CGError {}), skipping creation", static_cast<int>(status));
      return std::nullopt;
    }
    return count;
  };
  if (!mac_virtual_display_policy::ShouldAcquireOnCaptureStart(
          virtual_display_enabled_, virtual_display_.active(),
          count_active_displays)) {
    return;
  }
  if (!MacVirtualDisplay::IsRuntimeSupported()) {
    LOG_WARN(
        "macOS virtual display: CGVirtualDisplay runtime unavailable on "
        "this macOS build — feature disabled");
    return;
  }

  // Headless — create the virtual display. The spec is whatever the host
  // configured; the provisioner handles clamping internally.
  std::string error;
  if (!virtual_display_.Acquire(virtual_display_spec_, &error)) {
    LOG_WARN("macOS virtual display: acquire failed — {}", error);
    return;
  }
  LOG_INFO(
      "macOS virtual display: provisioned id=0x{:x} logical={}x{}@{}Hz "
      "hi_dpi={}",
      virtual_display_.display_id(), virtual_display_.spec().width,
      virtual_display_.spec().height, virtual_display_.spec().refresh_rate,
      virtual_display_.spec().hi_dpi);
}

}  // namespace crossdesk

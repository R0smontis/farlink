#include "screen_capturer_sck.h"

#include <CoreGraphics/CoreGraphics.h>

#include <array>
#include <algorithm>
#include <cstdlib>
#include <string_view>
#include "screen_lock.h"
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

void ScreenCapturerSck::SetCaptureShortEdge(int pixels) {
  capture_short_edge_ = pixels;
  if (screen_capturer_sck_impl_) screen_capturer_sck_impl_->SetCaptureShortEdge(pixels);
}

void ScreenCapturerSck::SetTrueColorEnabled(bool enabled) {
  true_color_enabled_ = enabled;
  if (screen_capturer_sck_impl_)
    screen_capturer_sck_impl_->SetTrueColorEnabled(enabled);
}

void ScreenCapturerSck::SetHdrEnabled(bool enabled) {
  hdr_enabled_ = enabled;
  if (screen_capturer_sck_impl_) screen_capturer_sck_impl_->SetHdrEnabled(enabled);
}

bool ScreenCapturerSck::IsHdrOutputActive() const {
  return screen_capturer_sck_impl_ && screen_capturer_sck_impl_->IsHdrOutputActive();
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
  screen_capturer_sck_impl_->SetCaptureShortEdge(capture_short_edge_);
  screen_capturer_sck_impl_->SetTrueColorEnabled(true_color_enabled_);
  screen_capturer_sck_impl_->SetHdrEnabled(hdr_enabled_);
  const int ret = screen_capturer_sck_impl_->Init(fps, on_data_);
  if (ret != 0) {
    screen_capturer_sck_impl_.reset();
    return ret;
  }

  return 0;
}

int ScreenCapturerSck::Destroy() {
  if (session_virtual_display_.active())
    ReleaseSessionVirtualDisplay(session_virtual_display_.display_id());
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

bool ScreenCapturerSck::SessionVirtualSupported() {
  static const bool supported = [] {
    const char* setting = std::getenv("FARLINK_SESSION_VIRTUAL_DISPLAY");
    const std::string_view override_value = setting ? setting : "";
    return mac_virtual_display_policy::SessionOutputSupported(
        override_value, MacVirtualDisplay::IsRuntimeSupported(),
        MacVirtualDisplay::TeardownReliable(), MacVirtualDisplay::CanToggleSessionOutput());
  }();
  return supported;
}

uint32_t ScreenCapturerSck::CreateSessionVirtualDisplay() {
  if (!SessionVirtualSupported() || !screen_capturer_sck_impl_ || virtual_display_.active() ||
      (session_virtual_display_.active() && !session_output_parked_) || !CGPreflightScreenCaptureAccess() ||
      QueryScreenLock() != ScreenLockState::unlocked)
    return 0;
  // Never adopt or reconfigure an existing display. In particular, keep a
  // local headless screen (including one created by another process) alone.
  std::array<CGDirectDisplayID, 64> online{};
  uint32_t count = 0;
  if (CGGetOnlineDisplayList(online.size(), online.data(), &count) != kCGErrorSuccess ||
      !count || count == online.size()) return 0;
  for (size_t i = 0; i < count; ++i)
    if (CGDisplayVendorNumber(online[i]) == mac_virtual_display_policy::kFarlinkVendorID &&
        CGDisplayModelNumber(online[i]) == mac_virtual_display_policy::kFarlinkProductID) return 0;
  if (session_output_parked_) {
    // Only reuse the exact retained handle. Never attach by name, guessed
    // slot, or a system display ID left over from a previous application.
    if (!session_virtual_display_.SetSessionOutputEnabled(true)) return 0;
    session_output_parked_ = false;
    return session_virtual_display_.display_id();
  }
  std::string error;
  if (!session_virtual_display_.Acquire(MacVirtualDisplaySpec{}, &error)) {
    LOG_WARN("Session virtual display could not be created: {}", error);
    return 0;
  }
  return session_virtual_display_.display_id();
}

bool ScreenCapturerSck::BindSessionVirtualDisplay(uint32_t id, std::string& key) {
  return id && !session_output_parked_ && session_virtual_display_.display_id() == id &&
         screen_capturer_sck_impl_ &&
         screen_capturer_sck_impl_->BindSessionDisplay(id, key);
}

bool ScreenCapturerSck::ReleaseSessionVirtualDisplay(uint32_t id) {
  if (!id || session_virtual_display_.display_id() != id) return false;
  const bool park = !MacVirtualDisplay::TeardownReliable() && MacVirtualDisplay::CanToggleSessionOutput();
  if (session_output_parked_ && SessionDisplayGone(id)) return false;
  if (park && !session_virtual_display_.SetSessionOutputEnabled(false)) {
    LOG_WARN("Could not disable session virtual display {}, keeping its lease for retry", id);
    return false;
  }
  session_output_parked_ = park;
  const bool reset = screen_capturer_sck_impl_ && screen_capturer_sck_impl_->UnbindSessionDisplay(id);
  if (!park) session_virtual_display_.Release();
  // The runtime confirms removal only after WindowServer drops this ID
  // from the online list. A successful configuration is asynchronous.
  return reset;
}

bool ScreenCapturerSck::SessionDisplayGone(uint32_t id) {
  std::array<CGDirectDisplayID, 64> online{};
  uint32_t count = 0;
  return CGGetOnlineDisplayList(online.size(), online.data(), &count) == kCGErrorSuccess &&
         count < online.size() && std::find(online.begin(), online.begin() + count, id) == online.begin() + count;
}

void ScreenCapturerSck::MaybeProvisionVirtualDisplay() {
  const auto count_active_displays = []() -> std::optional<uint32_t> {
    uint32_t count = 0;
    const auto status = CGGetActiveDisplayList(0, nullptr, &count);
    if (status != kCGErrorSuccess) {
      LOG_WARN("macOS virtual display: cannot determine active display count "
               "(CGError {}), skipping creation", static_cast<int>(status));
      return std::nullopt;
    }
    // WindowServer can briefly report no active displays before the wake
    // request lands. Avoid provisioning a persistent virtual display then.
    if (count == 0) {
      const auto main = CGMainDisplayID();
      if (main && CGDisplayIsAsleep(main)) return std::nullopt;
    }
    return count;
  };
  if (!mac_virtual_display_policy::ShouldAcquireOnCaptureStart(
          virtual_display_enabled_, virtual_display_.active() || session_virtual_display_.active(),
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

#include "runtime/gui_runtime.h"

#include <SDL3/SDL_timer.h>

#include "rd_log.h"

#include <ApplicationServices/ApplicationServices.h>
#include <CoreGraphics/CoreGraphics.h>
#import <AVFoundation/AVFoundation.h>
#import <AppKit/NSRunningApplication.h>
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>
#include <cstdlib>
#include <string>
#include <utility>

namespace crossdesk {

bool MacMicrophoneForeground() {
  return NSRunningApplication.currentApplication.active;
}

bool MacMicrophoneAuthorized(bool may_request) {
  const auto status = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
  return status == AVAuthorizationStatusAuthorized || (may_request && status == AVAuthorizationStatusNotDetermined);
}

namespace {
constexpr uint32_t kPermissionRefreshIntervalVisibleMs = 500;

void OpenPrivacyPreferences(const char *pane) {
  if (pane == nullptr || pane[0] == '\0') {
    return;
  }

  std::string command =
      "open \"x-apple.systempreferences:com.apple.preference.security?";
  command += pane;
  command += "\"";
  system(command.c_str());
}
} // namespace

void GuiRuntime::StartMacPermissionMigration(bool retry) {
  if (mac_permission_migration_task_.valid()) return;
  mac_permission_migration_failed_ = false;
  try {
    mac_permission_migration_task_ = std::async(
        std::launch::async, [retry] { return MigrateMacPermissions(retry); });
  } catch (const std::exception& error) {
    mac_permission_migration_failed_ = true;
    LOG_ERROR("Could not start macOS permission migration: {}", error.what());
  }
}

bool GuiRuntime::CheckScreenRecordingPermission() {
  // CGPreflightScreenCaptureAccess is available on macOS 10.15+
  if (@available(macOS 10.15, *)) {
    bool granted = CGPreflightScreenCaptureAccess();
    return granted;
  }
  // for older macOS versions, assume permission is granted
  return true;
}

bool GuiRuntime::CheckAccessibilityPermission() {
  NSDictionary *options = @{(__bridge id)kAXTrustedCheckOptionPrompt : @NO};
  bool trusted =
      AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)options);
  return trusted;
}

void GuiRuntime::OpenAccessibilityPreferences() {
  if (mac_permission_migration_task_.valid()) return;
  if (CheckAccessibilityPermission()) {
    mac_accessibility_permission_granted_ = true;
    mac_permission_dialog_requested_ = false;
    return;
  }
  if (!mac_accessibility_permission_requested_) {
    mac_accessibility_permission_requested_ = true;
    NSDictionary *options = @{(__bridge id)kAXTrustedCheckOptionPrompt : @YES};
    AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)options);
  } else {
    OpenPrivacyPreferences("Privacy_Accessibility");
  }
}

void GuiRuntime::OpenScreenRecordingPreferences() {
  if (mac_permission_migration_task_.valid()) return;
  if (CheckScreenRecordingPermission()) {
    mac_screen_recording_permission_granted_ = true;
    mac_permission_dialog_requested_ = false;
    return;
  }
  if (@available(macOS 10.15, *)) {
    if (!mac_screen_recording_permission_requested_) {
      mac_screen_recording_permission_requested_ = true;
      CGRequestScreenCaptureAccess();
    } else {
      OpenPrivacyPreferences("Privacy_ScreenCapture");
    }
  } else {
    OpenPrivacyPreferences("Privacy_ScreenCapture");
  }
}

GuiRuntime::MacPermissionSample GuiRuntime::ReadMacPermissions(bool microphone) {
  @autoreleasepool {
    MacPermissionSample result{CheckScreenRecordingPermission(),
                               CheckAccessibilityPermission(), std::nullopt,
                               QueryScreenLock()};
    if (microphone) result.microphone = MacMicrophoneAuthorized(true);
    return result;
  }
}

void GuiRuntime::RefreshMacPermissionStatus(bool force) {
  if (mac_permission_migration_task_.valid() &&
      mac_permission_migration_task_.wait_for(std::chrono::seconds(0)) ==
          std::future_status::ready) {
    try {
      const auto result = mac_permission_migration_task_.get();
      mac_permission_migration_failed_ = result.needs_repair;
      if (result.needs_repair) LOG_WARN("macOS permission migration: {}", result.detail);
    } catch (const std::exception& error) {
      mac_permission_migration_failed_ = true;
      LOG_ERROR("macOS permission migration failed: {}", error.what());
    }
    force = true;
  }
  const uint32_t now = static_cast<uint32_t>(SDL_GetTicks());
  MacPermissionSample sample{};
  if (force || !mac_permission_status_initialized_) {
    // Launch, manual refresh and permission changes supersede pending results.
    // A promise-backed future never joins an outstanding TCC query here.
    mac_permission_probe_ = {};
    sample = ReadMacPermissions(true);
    mac_permission_last_check_tick_ = now;
  } else if (mac_permission_probe_.valid()) {
    if (mac_permission_probe_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
      return;
    sample = mac_permission_probe_.get();
  } else {
    if (now - mac_permission_last_check_tick_ < kPermissionRefreshIntervalVisibleMs) return;
    mac_permission_last_check_tick_ = now;
    // Never block playback or mouse dispatch on permission IPC. The worker
    // owns only the result promise, not the runtime or any AppKit object.
    const bool microphone = std::exchange(mac_microphone_probe_requested_, false);
    auto result = std::make_shared<std::promise<MacPermissionSample>>();
    mac_permission_probe_ = result->get_future();
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      result->set_value(ReadMacPermissions(microphone));
    });
    return;
  }

  const bool old_screen_recording_granted =
      mac_screen_recording_permission_granted_;
  const bool old_accessibility_granted = mac_accessibility_permission_granted_;
  const bool had_permission_status = mac_permission_status_initialized_;

  mac_session_lock_ = sample.lock;
  mac_screen_recording_permission_granted_ = sample.screen_recording;
  mac_accessibility_permission_granted_ = sample.accessibility;
  if (sample.microphone) mac_microphone_can_request_ = *sample.microphone;
  mac_permission_status_initialized_ = true;

  const bool permission_revoked = had_permission_status &&
      ((old_screen_recording_granted &&
        !mac_screen_recording_permission_granted_) ||
       (old_accessibility_granted &&
        !mac_accessibility_permission_granted_));
  if (permission_revoked) {
    mac_permission_dialog_dismissed_ = false;
    mac_permission_dialog_requested_ = false;
  } else if (mac_screen_recording_permission_granted_ &&
             mac_accessibility_permission_granted_) {
    mac_permission_dialog_requested_ = false;
    show_request_permission_window_ = false;
  }

  if (old_screen_recording_granted !=
          mac_screen_recording_permission_granted_ ||
      old_accessibility_granted != mac_accessibility_permission_granted_) {
    LOG_INFO("macOS permission status: screen_recording={}, accessibility={}",
             mac_screen_recording_permission_granted_,
             mac_accessibility_permission_granted_);
  }
}

bool GuiRuntime::EnsureMacScreenRecordingPermission() {
  RefreshMacPermissionStatus(true);
  if (mac_screen_recording_permission_granted_) {
    return true;
  }

  show_request_permission_window_ = !mac_permission_dialog_dismissed_;
  return false;
}

bool GuiRuntime::EnsureMacAccessibilityPermission() {
  RefreshMacPermissionStatus(true);
  if (mac_accessibility_permission_granted_) {
    return true;
  }

  show_request_permission_window_ = !mac_permission_dialog_dismissed_;
  return false;
}

} // namespace crossdesk

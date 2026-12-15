/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-24
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _SCREEN_SHARING_POWER_H_
#define _SCREEN_SHARING_POWER_H_

#include <atomic>
#include <memory>

namespace crossdesk {

// This process's latest request, not whether the OS will actually sleep or
// whether another process holds a different inhibition. No polling is needed.
enum class CaptureSleepProtection {
  unsupported,
  not_requested,
  request_accepted,
  request_unconfirmed,
};

constexpr CaptureSleepProtection ClassifyCaptureSleepProtection(
    bool system_request_supported, bool sharing, bool system_request_accepted) {
  if (!system_request_supported) return CaptureSleepProtection::unsupported;
  if (!sharing) return CaptureSleepProtection::not_requested;
  return system_request_accepted ? CaptureSleepProtection::request_accepted
                                  : CaptureSleepProtection::request_unconfirmed;
}

// freedesktop.ScreenSaver on its own is a display inhibitor, not proof that a
// system suspend/idle request was accepted.
constexpr bool LinuxSystemSleepRequestAccepted(bool desktop_inhibited, bool gnome,
                                               bool sleep_reply, int sleep_fd) {
  return (desktop_inhibited && gnome) || (sleep_reply && sleep_fd >= 0);
}

constexpr const char* CaptureSleepProtectionCode(CaptureSleepProtection status) {
  switch (status) {
    case CaptureSleepProtection::not_requested: return "not_requested";
    case CaptureSleepProtection::request_accepted: return "request_accepted";
    case CaptureSleepProtection::request_unconfirmed: return "request_unconfirmed";
    case CaptureSleepProtection::unsupported: return "unsupported";
  }
  return "unsupported";
}

// Owns temporary display/system idle-sleep inhibitors for the shared capture
// source. Call on the UI thread; repeated updates do not acquire extra requests.
class ScreenSharingPower {
 public:
  ScreenSharingPower();
  ~ScreenSharingPower();
  ScreenSharingPower(const ScreenSharingPower&) = delete;
  ScreenSharingPower& operator=(const ScreenSharingPower&) = delete;

  void SetSharing(bool sharing);
  CaptureSleepProtection SystemSleepProtection() const {
    return system_sleep_protection_.load(std::memory_order_relaxed);
  }

 private:
#ifdef __APPLE__
  // The embedded host also needs to receive connections while in the tray,
  // even when the separate crash watcher is disabled.
  class MacHostActivity {
   public:
    MacHostActivity();
    ~MacHostActivity();

   private:
    const void* token_ = nullptr;
  } host_activity_;
#endif
  struct Impl;
  std::unique_ptr<Impl> impl_;
  bool sharing_ = false;
  std::atomic<CaptureSleepProtection> system_sleep_protection_{
      CaptureSleepProtection::unsupported};
};

}  // namespace crossdesk

#endif

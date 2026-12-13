/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DESKTOP_TRANSITION_POLICY_H_
#define _DESKTOP_TRANSITION_POLICY_H_

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "rd_log.h"

namespace crossdesk {

inline bool PreferUserDesktopInput(bool user_desktop_active,
                                   bool consent_ui_visible) {
  // Windows can display an elevated UAC dialog on Default when secure-desktop
  // prompting is disabled. Preserve its authorized SYSTEM input path.
  return user_desktop_active && !consent_ui_visible;
}

inline std::optional<DWORD> ProcessIntegrityLevel(HANDLE process) {
  HANDLE token = nullptr;
  if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return std::nullopt;
  DWORD size = 0;
  GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &size);
  if (size == 0) {
    CloseHandle(token);
    return std::nullopt;
  }
  std::vector<uint8_t> buffer(size);
  const bool queried = GetTokenInformation(
      token, TokenIntegrityLevel, buffer.data(), size, &size) != FALSE;
  CloseHandle(token);
  if (!queried) return std::nullopt;
  const auto* label =
      reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer.data());
  if (!IsValidSid(label->Label.Sid)) return std::nullopt;
  const UCHAR count = *GetSidSubAuthorityCount(label->Label.Sid);
  if (count == 0) return std::nullopt;
  return *GetSidSubAuthority(label->Label.Sid, count - 1);
}

inline bool ForegroundWindowNeedsElevatedInput() {
  struct Cache {
    std::mutex mutex;
    HWND window = nullptr;
    bool needs_elevated_input = false;
  };
  static Cache cache;
  const HWND foreground = GetForegroundWindow();
  if (!foreground) return false;
  std::lock_guard lock(cache.mutex);
  if (cache.window == foreground) return cache.needs_elevated_input;

  cache.window = foreground;
  cache.needs_elevated_input = false;
  DWORD foreground_pid = 0;
  GetWindowThreadProcessId(foreground, &foreground_pid);
  if (foreground_pid == 0 || foreground_pid == GetCurrentProcessId())
    return false;

  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                               foreground_pid);
  if (!process) {
    cache.needs_elevated_input = GetLastError() == ERROR_ACCESS_DENIED;
    return cache.needs_elevated_input;
  }
  const auto foreground_integrity = ProcessIntegrityLevel(process);
  CloseHandle(process);
  static const auto host_integrity = ProcessIntegrityLevel(GetCurrentProcess());
  cache.needs_elevated_input =
      foreground_integrity && host_integrity &&
      *foreground_integrity > *host_integrity;
  return cache.needs_elevated_input;
}

inline void WarnUipiServiceUnavailable() {
  static std::atomic<ULONGLONG> last_warning_tick{0};
  const ULONGLONG now = GetTickCount64();
  ULONGLONG previous = last_warning_tick.load(std::memory_order_relaxed);
  if (previous != 0 && now - previous < 2000) return;
  if (!last_warning_tick.compare_exchange_strong(
          previous, now, std::memory_order_relaxed))
    return;
  LOG_WARN("UIPI blocked: foreground window is elevated and Farlink service "
           "is unavailable");
}

inline bool PreferUserDesktopInput(bool user_desktop_active,
                                   bool consent_ui_visible,
                                   bool service_available,
                                   bool process_elevated,
                                   bool foreground_elevated) {
  if (!PreferUserDesktopInput(user_desktop_active, consent_ui_visible))
    return false;
  if (foreground_elevated && service_available) return false;
  return process_elevated || !service_available;
}

inline bool PreferUserDesktopInput(bool user_desktop_active,
                                   bool consent_ui_visible,
                                   bool service_available,
                                   bool process_elevated) {
  const bool foreground_elevated =
      user_desktop_active && !consent_ui_visible &&
      ForegroundWindowNeedsElevatedInput();
  if (foreground_elevated && !service_available) WarnUipiServiceUnavailable();
  return PreferUserDesktopInput(user_desktop_active, consent_ui_visible,
                                service_available, process_elevated,
                                foreground_elevated);
}

inline bool IsDesktopInputSetupPending(const std::string& error) {
  // These failures explicitly precede injection; timeouts remain ambiguous.
  return error == "secure_input_helper_not_ready" ||
         error == "secure_input_not_active";
}

inline bool IsCurrentDesktopSample(uint64_t sample_started, uint64_t event_tick,
                                   bool lock_known, bool session_locked,
                                   bool sample_locked) {
  // A reply received after a notification can still contain a pre-event sample.
  return (event_tick == 0 || sample_started > event_tick) &&
         (!lock_known || session_locked == sample_locked);
}

struct DesktopInputResult {
  bool delivered = false;
  // True only when the path explicitly refused the input before injection.
  // A pipe timeout may have happened after a click/key was applied: never
  // replay it.
  bool not_injected = false;
  // The ordinary desktop injector rejected its single input event (for
  // example UIPI). The authorized service can retry even on the same desktop.
  bool retry_with_service = false;
};

template <typename ProbeUserDesktop, typename SendUser, typename SendSecure>
bool DispatchDesktopInput(ProbeUserDesktop probe_user, SendUser send_user,
                          SendSecure send_secure) {
  const bool user = probe_user();
  const auto result = user ? send_user() : send_secure();
  if (result.delivered) return true;
  if (!result.not_injected) return false;
  if (user && result.retry_with_service) {
    // Do not replay a failed/ambiguous service request through another path.
    return send_secure().delivered;
  }
  const bool current_user = probe_user();
  if (current_user == user) return false;
  // Handle a switch between the probe and injection exactly once. Ordering is
  // synchronous, so button/key releases cannot overtake their corresponding
  // downs.
  return (current_user ? send_user() : send_secure()).delivered;
}

}  // namespace crossdesk
#endif  // _DESKTOP_TRANSITION_POLICY_H_

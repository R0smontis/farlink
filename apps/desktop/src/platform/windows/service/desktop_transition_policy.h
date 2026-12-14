/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DESKTOP_TRANSITION_POLICY_H_
#define _DESKTOP_TRANSITION_POLICY_H_

#include <Windows.h>

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "../input/windows_input_injector.h"
#include "input_routing.h"
#include "interactive_desktop.h"

namespace crossdesk {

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
    DWORD pid = 0;
    bool needs_elevated_input = false;
  };
  static Cache cache;
  const HWND foreground = GetForegroundWindow();
  if (!foreground) return false;
  DWORD foreground_pid = 0;
  GetWindowThreadProcessId(foreground, &foreground_pid);
  if (foreground_pid == 0 || foreground_pid == GetCurrentProcessId())
    return false;
  std::lock_guard lock(cache.mutex);
  if (cache.window == foreground && cache.pid == foreground_pid)
    return cache.needs_elevated_input;
  cache.window = foreground;
  cache.pid = foreground_pid;

  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                               foreground_pid);
  // An inaccessible token does not establish a higher integrity level. Try
  // the ordinary desktop first and let a zero insertion select the relay.
  if (!process) return cache.needs_elevated_input = false;
  const auto foreground_integrity = ProcessIntegrityLevel(process);
  CloseHandle(process);
  static const auto host_integrity = ProcessIntegrityLevel(GetCurrentProcess());
  cache.needs_elevated_input =
      foreground_integrity && host_integrity &&
      *foreground_integrity > *host_integrity;
  return cache.needs_elevated_input;
}

inline bool PreferUserDesktopInput(bool consent_ui_visible) {
  const bool active = IsCurrentSessionUserDesktopActive();
  return PreferUserDesktopInput(active, consent_ui_visible,
      active && !consent_ui_visible && ForegroundWindowNeedsElevatedInput());
}

template <typename Sender>
DesktopInputResult SendUserDesktopEvent(Sender send) {
  user_input_zero_insertions = false;
  SetLastError(ERROR_SUCCESS);
  const bool delivered = send();
  const DWORD error = GetLastError();
  return UserDesktopResult(delivered, !delivered && user_input_zero_insertions,
                            !delivered && IsDesktopTransitionInputError(error));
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

}  // namespace crossdesk
#endif  // _DESKTOP_TRANSITION_POLICY_H_

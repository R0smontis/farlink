/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-08
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DESKTOP_TRANSITION_POLICY_H_
#define _DESKTOP_TRANSITION_POLICY_H_

#include <Windows.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>

#include "../input/windows_input_injector.h"
#include "input_routing.h"
#include "interactive_desktop.h"

namespace crossdesk {

static_assert(kInputAccessDenied == ERROR_ACCESS_DENIED);

inline InputIntegrity ProcessIntegrityLevel(HANDLE process) {
  HANDLE token = nullptr;
  if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return {0, GetLastError()};
  alignas(TOKEN_MANDATORY_LABEL) BYTE buffer[sizeof(TOKEN_MANDATORY_LABEL) +
                                              SECURITY_MAX_SID_SIZE];
  DWORD size = 0;
  const DWORD error = GetTokenInformation(token, TokenIntegrityLevel, buffer,
                                          sizeof(buffer), &size)
                          ? ERROR_SUCCESS : GetLastError();
  CloseHandle(token);
  if (error) return {0, error};
  const auto sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer)->Label.Sid;
  if (!IsValidSid(sid)) return {0, ERROR_INVALID_SID};
  const UCHAR count = *GetSidSubAuthorityCount(sid);
  if (!count) return {0, ERROR_INVALID_SID};
  return {*GetSidSubAuthority(sid, count - 1), ERROR_SUCCESS};
}

inline bool WindowNeedsElevatedInput(HWND hwnd) {
  DWORD pid = 0;
  if (!hwnd || !GetWindowThreadProcessId(hwnd, &pid) || !pid ||
      pid == GetCurrentProcessId()) return false;

  // Foreground, child and root often belong to different processes. Keep all
  // three hot during a drag, and bound staleness when Windows reuses a PID.
  struct Entry {
    DWORD pid;
    ULONGLONG expires;
    bool elevated;
  };
  static thread_local std::array<Entry, 3> cache{};
  static thread_local size_t next = 0;
  const auto now = GetTickCount64();
  for (const auto& entry : cache)
    if (entry.pid == pid && now < entry.expires) return entry.elevated;

  const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  const InputIntegrity target = process ? ProcessIntegrityLevel(process)
                                        : InputIntegrity{0, GetLastError()};
  if (process) CloseHandle(process);
  static const auto host = ProcessIntegrityLevel(GetCurrentProcess());
  const bool elevated = IntegrityNeedsElevatedInput(target, host);
  if (!target.error || target.error == ERROR_ACCESS_DENIED) {
    cache[next] = {pid, now + 1000, elevated};
    next = (next + 1) % cache.size();
  }
  return elevated;
}

inline bool ForegroundWindowNeedsElevatedInput() {
  return WindowNeedsElevatedInput(GetForegroundWindow());
}

// Call with per-monitor DPI awareness so the hit test uses physical pixels.
inline bool MouseTargetNeedsElevatedInput(std::optional<POINT> screen_pt) {
  POINT point{};
  if (screen_pt) point = *screen_pt;
  else if (!GetCursorPos(&point)) return ForegroundWindowNeedsElevatedInput();
  return MouseWindowsNeedElevatedInput(GetForegroundWindow(), WindowFromPoint(point),
      [](HWND window) { return GetAncestor(window, GA_ROOT); }, WindowNeedsElevatedInput);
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

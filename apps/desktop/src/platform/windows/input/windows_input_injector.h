/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-19
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOWS_INPUT_INJECTOR_H_
#define _WINDOWS_INPUT_INJECTOR_H_

#include <Windows.h>

namespace crossdesk {

// Opt in only on the remote input worker. UI/hook callers keep using the
// fallback worker. Desktop attachment is still checked for each injection.
class ScopedUserDesktopInputThread {
 public:
  ScopedUserDesktopInputThread() { ++depth_; }
  ~ScopedUserDesktopInputThread() { --depth_; }
  ScopedUserDesktopInputThread(const ScopedUserDesktopInputThread&) = delete;
  ScopedUserDesktopInputThread& operator=(const ScopedUserDesktopInputThread&) =
      delete;
  static bool IsCurrent() { return depth_ != 0; }
 private:
  inline static thread_local unsigned depth_ = 0;
};

// Only an actual SendInput call returning zero is safe to retry regardless of
// GetLastError (UIPI has no specific code). Validation errors never set this.
inline thread_local bool user_input_zero_insertions = false;

// Query only on failure. A protected process may deny token access, in which
// case the diagnostic must not label the foreground as unelevated.
inline const char* ForegroundElevationForInputLog() {
  const HWND window = GetForegroundWindow();
  DWORD pid = 0;
  if (!window || !GetWindowThreadProcessId(window, &pid)) return "unknown";
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process) return "unknown";
  HANDLE token = nullptr;
  const BOOL opened = OpenProcessToken(process, TOKEN_QUERY, &token);
  CloseHandle(process);
  if (!opened) return "unknown";
  TOKEN_ELEVATION elevation{};
  DWORD bytes = 0;
  const BOOL queried = GetTokenInformation(token, TokenElevation, &elevation,
                                          sizeof(elevation), &bytes);
  CloseHandle(token);
  if (!queried) return "unknown";
  return elevation.TokenIsElevated ? "true" : "false";
}

// Executes directly on an opted-in worker, or on the fallback input worker,
// attached to this process's current user input desktop. Returns a SendInput
// count and preserves the failure code in the calling thread's last-error value.
UINT SendInputOnUserDesktop(const INPUT& input);

// Compatibility path for hosts without a precision touchpad (two-finger analog
// pinch via InjectTouchInput, or atomic 2D sub-notch smooth scroll) on the
// active Default user desktop. phase: 0=begin, 1=update, 2=end.
bool InjectTrackpadGestureOnUserDesktop(int screen_x, int screen_y,
                                        bool is_pinch, int phase,
                                        double delta, double dx, double dy);

// Synchronously injects one ordered batch. The caller owns the buffer until
// this function returns, including while the worker is using it.
UINT SendInputOnUserDesktop(INPUT* inputs, UINT count);

}  // namespace crossdesk

#endif

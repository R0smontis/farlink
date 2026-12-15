/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "screen_lock.h"
#include "service/interactive_desktop.h"

#include <windows.h>
#include <reason.h>

#include "rd_log.h"

namespace crossdesk {
namespace {

bool RequestSystemPower(bool reboot, std::string* error) {
  if (error) error->clear();
  const auto fail = [error](const char* operation, DWORD code) {
    if (error) *error = std::string(operation) + " failed: " + std::to_string(code);
    LOG_WARN("{} failed: {}", operation, code);
    return false;
  };

  TOKEN_PRIVILEGES privilege{};
  privilege.PrivilegeCount = 1;
  privilege.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  if (!LookupPrivilegeValue(nullptr, SE_SHUTDOWN_NAME, &privilege.Privileges[0].Luid))
    return fail("LookupPrivilegeValue", GetLastError());
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
    return fail("OpenProcessToken", GetLastError());

  TOKEN_PRIVILEGES previous{};
  DWORD size = 0;
  const BOOL adjusted = AdjustTokenPrivileges(token, FALSE, &privilege,
                                               sizeof(previous), &previous, &size);
  const DWORD result = GetLastError();  // TRUE also covers ERROR_NOT_ALL_ASSIGNED.
  if (!adjusted || result != ERROR_SUCCESS) {
    CloseHandle(token);
    return fail("AdjustTokenPrivileges", result);
  }

  const BOOL accepted = InitiateSystemShutdownExW(
      nullptr, nullptr, 0, FALSE, reboot ? TRUE : FALSE,
      SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_FLAG_PLANNED);
  const DWORD status = GetLastError();
  if (previous.PrivilegeCount &&
      !AdjustTokenPrivileges(token, FALSE, &previous, 0, nullptr, nullptr))
    LOG_WARN("Cannot restore shutdown privilege: {}", GetLastError());
  CloseHandle(token);
  return accepted || fail("InitiateSystemShutdownExW", status);
}

}  // namespace

bool ShutdownSystem(std::string* error) { return RequestSystemPower(false, error); }
bool RebootSystem(std::string* error) { return RequestSystemPower(true, error); }

ScreenLockState QueryScreenLock() {
  std::string reason;
  if (IsCurrentSessionUnlocked(&reason)) return ScreenLockState::unlocked;
  return reason.rfind("session_not_unlocked", 0) == 0 ? ScreenLockState::locked
                                                     : ScreenLockState::unknown;
}

bool LockScreen() {
  if (LockWorkStation()) return true;
  LOG_WARN("LockWorkStation failed: {}", GetLastError());
  return false;
}

}  // namespace crossdesk

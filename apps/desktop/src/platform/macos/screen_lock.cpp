/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "screen_lock.h"

#include <ApplicationServices/ApplicationServices.h>
#include <CoreServices/CoreServices.h>
#include <crt_externs.h>
#include <dlfcn.h>
#include <spawn.h>
#include <sys/wait.h>

#include <cerrno>
#include <cstring>

#include "rd_log.h"

namespace crossdesk {
namespace {

OSStatus SendLoginWindowEvent(AEEventID command) {
  constexpr char bundle[] = "com.apple.loginwindow";
  AEAddressDesc target{};
  OSStatus status = AECreateDesc(typeApplicationBundleID, bundle, sizeof(bundle) - 1, &target);
  if (status != noErr) return status;
  AppleEvent event{};
  status = AECreateAppleEvent(kCoreEventClass, command, &target, kAutoGenerateReturnID,
                              kAnyTransactionID, &event);
  AEDisposeDesc(&target);
  if (status != noErr) return status;
  status = AESendMessage(&event, nullptr, kAENoReply, kAEDefaultTimeout);
  AEDisposeDesc(&event);
  return status;
}

bool RequestSystemPower(bool reboot, std::string* error) {
  if (error) error->clear();
  const OSStatus status = SendLoginWindowEvent(reboot ? kAERestart : kAEShutDown);
  if (status == noErr) return true;

  // Use the logged-in user's normal System Events permissions. Neither path
  // invokes a privileged helper or asks the shell to interpret input.
  char program[] = "/usr/bin/osascript";
  char option[] = "-e";
  char restart[] = "tell application \"System Events\" to restart";
  char shutdown[] = "tell application \"System Events\" to shut down";
  char* args[] = {program, option, reboot ? restart : shutdown, nullptr};
  pid_t child = 0;
  int result = posix_spawn(&child, program, nullptr, nullptr, args, *_NSGetEnviron());
  int exit_status = 0;
  if (result == 0) {
    while (waitpid(child, &exit_status, 0) < 0) {
      if (errno == EINTR) continue;
      result = errno;
      break;
    }
    if (result == 0 && WIFEXITED(exit_status) && WEXITSTATUS(exit_status) == 0)
      return true;
  }
  const std::string detail = result ? std::strerror(result) :
      WIFEXITED(exit_status) ? "exit code " + std::to_string(WEXITSTATUS(exit_status)) :
                               "terminated by signal " + std::to_string(WTERMSIG(exit_status));
  if (error) *error = "loginwindow error " + std::to_string(status) + ", osascript: " + detail;
  LOG_WARN("loginwindow power request failed: {}, osascript: {}", status, detail);
  return false;
}

}  // namespace

bool ShutdownSystem(std::string* error) { return RequestSystemPower(false, error); }
bool RebootSystem(std::string* error) { return RequestSystemPower(true, error); }

ScreenLockState QueryScreenLock() {
  const auto session = CGSessionCopyCurrentDictionary();
  if (!session) return ScreenLockState::unknown;
  const auto console = CFDictionaryGetValue(session, kCGSessionOnConsoleKey);
  const auto locked = CFDictionaryGetValue(session, CFSTR("CGSSessionScreenIsLocked"));
  const auto state = locked == kCFBooleanTrue ? ScreenLockState::locked
      : console == kCFBooleanTrue ? ScreenLockState::unlocked : ScreenLockState::unknown;
  CFRelease(session);
  return state;
}

bool LockScreen() {
  // macOS has no public immediate-lock API. Resolve login.framework at
  // runtime so an OS without this private entry point fails gracefully.
  static void* framework = dlopen(
      "/System/Library/PrivateFrameworks/login.framework/login",
      RTLD_LAZY | RTLD_LOCAL);
  using LockScreenFunction = int (*)();
  static const auto lock = framework
      ? reinterpret_cast<LockScreenFunction>(
            dlsym(framework, "SACLockScreenImmediate"))
      : nullptr;
  if (!lock) {
    LOG_WARN("macOS screen lock API is unavailable");
    return false;
  }
  const int result = lock();
  if (result != 0) LOG_WARN("macOS screen lock request failed: {}", result);
  return result == 0;
}

}  // namespace crossdesk

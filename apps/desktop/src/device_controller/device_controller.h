/*
 * @Author: DI JUNKUN
 * @Date: 2023-12-14
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DEVICE_CONTROLLER_H_
#define _DEVICE_CONTROLLER_H_

#include <cstdint>
#include <vector>

#include <remote_action.h>

#include "display_info.h"

namespace crossdesk {

// int key_code, bool is_down, uint32_t scan_code, bool extended
using OnKeyAction = void (*)(int, bool, uint32_t, bool, void*);

class DeviceController {
 public:
  virtual ~DeviceController() = default;
};

class MouseController : public DeviceController {
 public:
  ~MouseController() override = default;

  virtual int Init(std::vector<DisplayInfo> display_info_list) = 0;
  virtual int Destroy() = 0;
  virtual int SendMouseCommand(RemoteAction remote_action,
                               int display_index) = 0;
  // Bits 0..4 are left/right/middle/back/forward. Return the subset confirmed released,
  // including buttons already up. Must not require valid display geometry.
  virtual unsigned ReleasePressedButtons(unsigned mask = kAllMouseButtons) = 0;
  virtual void UpdateDisplayInfoList(
      const std::vector<DisplayInfo>&) {}
};

class KeyboardCapturer : public DeviceController {
 public:
  ~KeyboardCapturer() override = default;

  virtual int Hook(OnKeyAction on_key_action, void* user_ptr) = 0;
  virtual int Unhook() = 0;
  // Backends with an asynchronous capture loop override this so the UI can
  // fall back to window events if that loop stops unexpectedly.
  virtual bool IsHookActive() const { return true; }
  // Permission-denied backends can wait for an OS grant notification rather
  // than repeatedly releasing held fallback keys to retry an impossible hook.
  virtual bool ShouldRetryHook() const { return true; }
  // 0 = system shortcuts go to the remote session (the controller swallows
  // them locally), 1 = local shortcuts keep working while copies still reach
  // the peer. Backends without a shortcut policy ignore the preference; the
  // UI only offers it for a Windows<->macOS pair.
  virtual void SetShortcutMode(int mode) { (void)mode; }
  // True when the mode is baked into the native hook and a change needs a
  // re-hook to take effect.
  virtual bool ShortcutModeRequiresRehook() const { return false; }
  virtual bool SupportsTextInput() const { return false; }
  virtual int SendTextCommand(const std::string&) { return -1; }
  virtual int SendKeyboardCommand(int key_code, bool is_down,
                                  uint32_t scan_code = 0,
                                  bool extended = false) = 0;
};

}  // namespace crossdesk

#endif

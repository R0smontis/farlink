/*
 * @Author: DI JUNKUN
 * @Date: 2024-11-22
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _KEYBOARD_CAPTURER_H_
#define _KEYBOARD_CAPTURER_H_

#include <Windows.h>

#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "device_controller.h"
#include "keyboard_state.h"
#include "windows_raw_keyboard_guard.h"

namespace crossdesk {

class PlatformKeyboardCapturer final : public KeyboardCapturer {
 public:
  PlatformKeyboardCapturer() = default;
  ~PlatformKeyboardCapturer() override;

  // Local-shortcut policy of the hook. SendToRemote swallows keys into the
  // remote session (the historical behaviour); PreferLocal still forwards a
  // copy to the peer but lets Windows process the key, so local system
  // chords keep working on the controller. Unlike the macOS tap the option
  // is read per event, but changing it mid-capture still re-hooks so held
  // keys are released to the peer and cannot stick on either side.
  enum class ShortcutMode { kSendToRemote, kPreferLocal };

  int Hook(OnKeyAction on_key_action, void* user_ptr) override;
  int Unhook() override;
  bool IsHookActive() const override;
  void SetShortcutMode(int mode) override {
    shortcut_mode_ =
        mode == 1 ? ShortcutMode::kPreferLocal : ShortcutMode::kSendToRemote;
  }
  bool ShortcutModeRequiresRehook() const override { return true; }
  bool SupportsTextInput() const override { return true; }
  int SendTextCommand(const std::string& text) override;
  int SendKeyboardCommand(int key_code, bool is_down, uint32_t scan_code = 0,
                          bool extended = false) override;

 private:
  static LRESULT CALLBACK KeyboardHookProc(int code, WPARAM message,
                                           LPARAM data);
  static thread_local PlatformKeyboardCapturer* active_capturer_;

  void CaptureThreadMain();
  bool RenewKeyboardHook();
  void RemoveKeyboardHook();
  void SnapshotLocalKeys();
  void ForwardLocalModifiers();
  void ReleaseCapturedKeys();
  void ForwardKey(int code, bool down, uint32_t scan_code, bool extended);
  bool HandleKeyboardInput(WPARAM message, const KBDLLHOOKSTRUCT& keyboard,
                           HWND foreground_window);

  OnKeyAction on_key_action_ = nullptr;
  void* user_ptr_ = nullptr;
  ShortcutMode shortcut_mode_ = ShortcutMode::kSendToRemote;
  HWND capture_window_ = nullptr;
  std::atomic<bool> hook_active_{false};
  std::atomic<bool> stop_requested_{false};
  std::atomic<ULONGLONG> last_hook_pump_tick_{0};
  HHOOK keyboard_hook_ = nullptr;
  WindowsRawKeyboardGuard raw_keyboard_guard_;
  HHOOK retired_hook_ = nullptr;
  std::array<bool, 256> local_keys_down_{};
  std::array<KeyboardKey, 256> captured_keys_{};
  std::thread capture_thread_;
  DWORD capture_thread_id_ = 0;
  bool capture_start_complete_ = false;
  bool capture_start_succeeded_ = false;
  std::mutex capture_state_mutex_;
  std::condition_variable capture_start_condition_;
};
}  // namespace crossdesk

#endif

#pragma once

#include <Windows.h>

#include "windows_input_marker.h"
#include "windows_keyboard_policy.h"

namespace crossdesk {

inline HKL ForegroundKeyboardLayout() {
  const HWND window = GetForegroundWindow();
  DWORD pid = 0;
  const DWORD thread = window ? GetWindowThreadProcessId(window, &pid) : 0;
  return GetKeyboardLayout(thread);
}

inline windows_keyboard::Key ResolveWindowsKey(int vk, uint32_t scan,
                                               bool extended, HKL layout) {
  return windows_keyboard::ResolveKey(vk, scan, extended, [layout](int code) {
    return MapVirtualKeyExW(static_cast<UINT>(code), MAPVK_VK_TO_VSC_EX, layout);
  });
}

inline INPUT WindowsKeyInput(windows_keyboard::Key key, bool down) {
  INPUT input{};
  input.type = INPUT_KEYBOARD;
  input.ki.wVk = key.vk;
  input.ki.wScan = key.scan;
  // Windows ignores wVk in scan-code mode. Preserve VK identity whenever
  // available, including side-specific modifiers and keypad keys.
  if (!key.vk) input.ki.dwFlags |= KEYEVENTF_SCANCODE;
  if (key.extended) input.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
  if (!down) input.ki.dwFlags |= KEYEVENTF_KEYUP;
  // The privacy guard can be active in a different process from the injector.
  input.ki.dwExtraInfo = kInjectedKeyboardInputMarker;
  return input;
}

inline bool BuildWindowsKeyboardInput(int vk, bool down, uint32_t scan,
                                      bool extended, INPUT& input) {
  const auto key = ResolveWindowsKey(vk, scan, extended,
                                     scan ? nullptr : ForegroundKeyboardLayout());
  if (!key.vk && !key.scan) return false;
  input = WindowsKeyInput(key, down);
  return true;
}

}  // namespace crossdesk

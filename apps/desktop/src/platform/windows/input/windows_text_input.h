/*
 * @Author: DI JUNKUN
 * @Date: 2026-10-26
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOWS_TEXT_INPUT_H_
#define _WINDOWS_TEXT_INPUT_H_

#include <Windows.h>

#include <string>
#include <vector>

#include "remote_action.h"
#include "windows_keyboard_input.h"

namespace crossdesk {

inline bool BuildWindowsTextInputs(const std::string& text,
                                   std::vector<INPUT>& inputs) {
  inputs.clear();
  if (text.empty() || text.size() > kMaxTextInputBytes ||
      text.find('\0') != std::string::npos) return false;
  // Validate the entire commit before injecting any characters.
  const int bytes = static_cast<int>(text.size());
  const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                        text.data(), bytes, nullptr, 0);
  if (length == 0) return false;
  std::wstring characters(length, L'\0');
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes,
                          characters.data(), length) != length) return false;

  const HKL layout = ForegroundKeyboardLayout();
  const auto resolve = [layout](int vk) {
    return ResolveWindowsKey(vk, 0, false, layout);
  };
  const auto held = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
  const bool shift_held = held(VK_SHIFT);
  const bool shortcuts = held(VK_CONTROL) || held(VK_MENU) ||
                         held(VK_LWIN) || held(VK_RWIN);
  const bool caps_lock = (GetKeyState(VK_CAPITAL) & 1) != 0;
  const auto shift = resolve(VK_LSHIFT);
  BYTE state[256]{};
  state[VK_CAPITAL] = caps_lock ? 1 : 0;
  inputs.reserve(characters.size() * 2);
  for (size_t index = 0; index < characters.size(); ++index) {
    const wchar_t character = characters[index];
    windows_keyboard::TextKey stroke;
    if (character == L'\r' || character == L'\n' || character == L'\t') {
      const int control = windows_keyboard::TextControlVk(
          character, shift_held, shortcuts);
      if (control) stroke.key = resolve(control);
      if (character == L'\r' && index + 1 < characters.size() &&
          characters[index + 1] == L'\n') ++index;
    } else if (!shortcuts && character >= L' ' && character <= L'~') {
      stroke = windows_keyboard::ResolveTextKey(
          character, VkKeyScanExW(character, layout), caps_lock, shift_held,
          resolve, [&](windows_keyboard::Key key, bool shifted) {
            // Flag 4 leaves the keyboard's dead-key buffer unchanged.
            state[VK_SHIFT] = shifted ? 0x80 : 0;
            wchar_t translated[4]{};
            return ToUnicodeEx(key.vk, key.scan, state, translated, 4, 4,
                               layout) == 1 && translated[0] == character;
          });
    }
    if (stroke.press_shift) inputs.push_back(WindowsKeyInput(shift, true));
    INPUT input{};
    if (stroke.key.vk) {
      input = WindowsKeyInput(stroke.key, true);
    } else {
      input.type = INPUT_KEYBOARD;
      input.ki.dwExtraInfo = kInjectedKeyboardInputMarker;
      input.ki.wScan = static_cast<WORD>(character);
      input.ki.dwFlags = KEYEVENTF_UNICODE;
    }
    inputs.push_back(input);
    input.ki.dwFlags |= KEYEVENTF_KEYUP;
    inputs.push_back(input);
    if (stroke.press_shift) inputs.push_back(WindowsKeyInput(shift, false));
  }
  return true;
}

// A partial batch must never be replayed. Release only keys actually pressed,
// retaining the original count and error for the desktop-routing decision.
template <typename Sender>
UINT SendWindowsTextInputs(std::vector<INPUT>& inputs, Sender send) {
  const UINT count = static_cast<UINT>(inputs.size());
  SetLastError(ERROR_SUCCESS);
  const UINT sent = send(inputs.data(), count);
  if (sent == count) return sent;
  const DWORD error = GetLastError();
  const auto releases = windows_keyboard::MissingReleases(
      sent, count, [&](size_t i) { return (inputs[i].ki.dwFlags & KEYEVENTF_KEYUP) != 0; });
  if (releases.count)
    send(&inputs[releases.first], static_cast<UINT>(releases.count));
  SetLastError(error != ERROR_SUCCESS ? error : ERROR_GEN_FAILURE);
  return sent;
}

}  // namespace crossdesk

#endif

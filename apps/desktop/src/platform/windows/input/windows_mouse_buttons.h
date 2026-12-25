#pragma once

#include <Windows.h>
#include <remote_action.h>

namespace crossdesk {

// Shared by the normal desktop and the session helper. Both X buttons use
// the same event flags. mouseData selects the actual button on both edges.
struct WindowsMouseButton {
  DWORD down;
  DWORD up;
  DWORD data;
  int vk;
};

inline constexpr WindowsMouseButton kWindowsMouseButtons[] = {
    {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP, 0, VK_LBUTTON},
    {MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP, 0, VK_RBUTTON},
    {MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_MIDDLEUP, 0, VK_MBUTTON},
    {MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON1, VK_XBUTTON1},
    {MOUSEEVENTF_XDOWN, MOUSEEVENTF_XUP, XBUTTON2, VK_XBUTTON2},
};
static_assert(sizeof(kWindowsMouseButtons) / sizeof(kWindowsMouseButtons[0]) ==
              kMouseButtonCount);

inline bool SetWindowsMouseButton(MOUSEINPUT& input, int flag) {
  const int index = MouseButtonIndex(flag);
  if (index < 0) return false;
  const auto& button = kWindowsMouseButtons[index];
  input.dwFlags = IsMouseButtonDown(flag) ? button.down : button.up;
  input.mouseData = button.data;
  return true;
}

}  // namespace crossdesk

#pragma once

#include <Windows.h>

#include <functional>

namespace crossdesk {

// Replaces the native Win32 top caption bar on a resizable overlapped stream
// window while preserving native resize borders, Aero Snap, Win11 rounded
// corners/shadow, taskbar-aware maximize, and fullscreen bypass.
// |titlebar_active| must return false while the window is fullscreen so
// WM_NCCALCSIZE and WM_NCHITTEST fall through untouched.
bool ConfigureWindowsStreamChrome(HWND window,
                                  std::function<bool()> titlebar_active,
                                  float right_controls_logical_width = 328.0f);

}  // namespace crossdesk

#pragma once

#include <slint.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cmath>
#include <optional>

#include "window_geometry.h"
#endif

namespace crossdesk {

// Winit creates hidden native windows on a later event-loop turn. Wait for
// that window before applying geometry that depends on its frame or DPI.
inline bool NativeWindowReady([[maybe_unused]] const slint::Window& window) {
#if defined(_WIN32)
  return window.win32_hwnd() != nullptr;
#elif defined(__APPLE__)
  return window.appkit_view() != nullptr;
#else
  // Other backends accept initial geometry before show(); Wayland placement
  // is controlled by the compositor and must not wait for a mapped surface.
  return true;
#endif
}

#if defined(_WIN32)
inline bool FitAndCenterWindowsWindow(
    const slint::Window& window, const window_geometry::PhysicalRect& bounds,
    float display_scale, slint::LogicalSize minimum,
    std::optional<slint::LogicalSize> preferred = std::nullopt) {
  const HWND hwnd = window.win32_hwnd();
  RECT frame{}, client{};
  if (!hwnd || !GetWindowRect(hwnd, &frame) || !GetClientRect(hwnd, &client))
    return false;

  const float window_scale = window.scale_factor();
  const float frame_scale = display_scale / window_scale;
  const auto pixels = [](float length, float scale) {
    return static_cast<int>(std::lround(length * scale));
  };
  const int frame_width = frame.right - frame.left;
  const int frame_height = frame.bottom - frame.top;
  const int chrome_width = pixels(frame_width - client.right, frame_scale);
  const int chrome_height = pixels(frame_height - client.bottom, frame_scale);
  const auto wanted = preferred ? *preferred : slint::LogicalSize({
      client.right / window_scale, client.bottom / window_scale});
  const auto fit = window_geometry::FitSize(
      {bounds.width - chrome_width, bounds.height - chrome_height},
      {pixels(wanted.width, display_scale), pixels(wanted.height, display_scale)},
      {pixels(minimum.width, display_scale), pixels(minimum.height, display_scale)});
  const window_geometry::PhysicalSize outer{fit.width + chrome_width,
                                            fit.height + chrome_height};
  const auto target = window_geometry::CenteredPosition(bounds, outer);
  const UINT flags = SWP_NOZORDER | SWP_NOACTIVATE |
      (outer.width == frame_width && outer.height == frame_height ? SWP_NOSIZE : 0);
  return SetWindowPos(hwnd, nullptr, target.x, target.y, outer.width, outer.height,
                      flags) != 0;
}
#endif

}  // namespace crossdesk

#include "mouse_controller.h"

#include <Windows.h>
#include <remote_action.h>

#include <algorithm>
#include <cmath>

#include "rd_log.h"
#include "windows_input_injector.h"
#include "windows_input_marker.h"
#include "../pointer_capture_evidence.h"
#include "../wheel_target.h"
#include "windows_thread_dpi.h"

namespace crossdesk {

PlatformMouseController::PlatformMouseController() {}

PlatformMouseController::~PlatformMouseController() { Destroy(); }

int PlatformMouseController::Init(std::vector<DisplayInfo> display_info_list) {
  std::lock_guard<std::mutex> lock(display_info_mutex_);
  display_info_list_ = display_info_list;
  wheel_accumulator_.Reset();
  relative_counts_ = {};

  return 0;
}

void PlatformMouseController::UpdateDisplayInfoList(
    const std::vector<DisplayInfo>& display_info_list) {
  if (display_info_list.empty()) return;
  std::lock_guard<std::mutex> lock(display_info_mutex_);
  if (std::equal(display_info_list.begin(), display_info_list.end(),
                 display_info_list_.begin(), display_info_list_.end(),
                 [](const auto& a, const auto& b) {
                   return a.handle == b.handle && a.left == b.left &&
                          a.top == b.top && a.width == b.width &&
                          a.height == b.height;
                 })) return;
  display_info_list_ = display_info_list;
  LOG_INFO("Windows mouse display geometry updated: displays={}",
           display_info_list_.size());
}

int PlatformMouseController::Destroy() {
  return ReleasePressedButtons() == 7 ? 0 : -1;
}

unsigned PlatformMouseController::ReleasePressedButtons(unsigned mask) {
  mask &= 7;
  const unsigned pressed = pressed_buttons_.load() & mask;
  if (!pressed) return mask;
  struct ButtonSpec {
    unsigned bit;
    DWORD up_flag;
    int vk;
  };
  constexpr ButtonSpec kButtons[] = {
      {1u, MOUSEEVENTF_LEFTUP, VK_LBUTTON},
      {2u, MOUSEEVENTF_RIGHTUP, VK_RBUTTON},
      {4u, MOUSEEVENTF_MIDDLEUP, VK_MBUTTON},
  };
  unsigned cleared = 0;
  for (const auto& button : kButtons) {
    if (!(pressed & button.bit)) continue;
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwExtraInfo = kInjectedMouseInputMarker;
    input.mi.dwFlags = button.up_flag;
    if (SendInputOnUserDesktop(input) == 1) {
      cleared |= button.bit;
    } else {
      const DWORD error = GetLastError();
      // If UIPI blocked the synthetic UP (e.g. elevated WeGame/game window)
      // while the OS reports the button is no longer held down, clear our
      // local tracking bit so RemoteMouseButtons cannot stay permanently
      // wedged after focus returns to normal windows.
      if ((GetAsyncKeyState(button.vk) & 0x8000) == 0) {
        cleared |= button.bit;
      } else {
        LOG_WARN("Release remote mouse buttons failed, button={}, error={}",
                 button.bit, error);
      }
    }
  }
  if (cleared) pressed_buttons_.fetch_and(~cleared);
  return (mask & ~pressed) | cleared;
}

int PlatformMouseController::SendMouseCommand(RemoteAction remote_action,
                                              int display_index) {
  std::unique_lock<std::mutex> geometry_lock(display_info_mutex_);
  if (display_index < 0 ||
      display_index >= static_cast<int>(display_info_list_.size()) ||
      display_info_list_[display_index].width <= 0 ||
      display_info_list_[display_index].height <= 0) {
    LOG_WARN("Mouse command skipped, invalid display_index={}, displays={}",
             display_index, display_info_list_.size());
    return -1;
  }

  const auto display = display_info_list_[display_index];
  geometry_lock.unlock();

  INPUT ip = {0};
  ScopedWindowsPhysicalCoordinates physical_coordinates;

  if (remote_action.type != ControlType::mouse) return 0;
  if (!std::isfinite(remote_action.m.x) || !std::isfinite(remote_action.m.y))
    return -1;

  if (remote_action.m.flag == MouseFlag::move_relative) {
    if (!std::isfinite(remote_action.m.dx) || !std::isfinite(remote_action.m.dy))
      return -1;
    const auto [move_x, move_y] = relative_counts_.Consume(
        remote_action.m.dx, remote_action.m.dy, display.width, display.height);
    if (!move_x && !move_y) return 0;
    ip.type = INPUT_MOUSE;
    ip.mi.dx = move_x;
    ip.mi.dy = move_y;
    // Use a plain relative report with no extra motion flags. Allow
    // WM_MOUSEMOVE coalescing independently of raw input processing.
    ip.mi.dwFlags = MOUSEEVENTF_MOVE;
    ip.mi.dwExtraInfo = kInjectedMouseInputMarker;
    const UINT rel_sent = SendInputOnUserDesktop(ip);
    if (rel_sent != 1) {
      const DWORD error = GetLastError();
      relative_counts_ = {};
      LOG_WARN("SendInput failed for relative mouse dx={}, dy={}, err={}",
               move_x, move_y, error);
      SetLastError(error);
      return -1;
    }
    return 0;
  }
  if (remote_action.m.flag == MouseFlag::move ||
      remote_action.m.position == MousePosition::absolute)
    relative_counts_ = {};

  ip.type = INPUT_MOUSE;

  switch (remote_action.m.flag) {
    case MouseFlag::left_down:
      ip.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
      break;
    case MouseFlag::left_up:
      ip.mi.dwFlags = MOUSEEVENTF_LEFTUP;
      break;
    case MouseFlag::right_down:
      ip.mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
      break;
    case MouseFlag::right_up:
      ip.mi.dwFlags = MOUSEEVENTF_RIGHTUP;
      break;
    case MouseFlag::middle_down:
      ip.mi.dwFlags = MOUSEEVENTF_MIDDLEDOWN;
      break;
    case MouseFlag::middle_up:
      ip.mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
      break;
    case MouseFlag::wheel_vertical:
    case MouseFlag::wheel_horizontal: {
      // Pixel-precise binary scroll: the dx/dy pixel deltas convert into
      // WHEEL_DELTA units at 2 units per pixel (60 px = one 120-unit notch).
      // Windows mouseData is a whole-unit integer, so the fractional
      // remainder accumulates per axis and small trackpad gestures are
      // never dropped — the same lossless contract the macOS pixel path
      // gets from continuous events.
      const bool pixel_precise =
          remote_action.m.dx != 0 || remote_action.m.dy != 0;
      if (pixel_precise) {
        const bool vertical =
            remote_action.m.flag == MouseFlag::wheel_vertical;
        const double px = vertical ? remote_action.m.dy : remote_action.m.dx;
        POINT cursor{};
        const auto target = GetCursorPos(&cursor) ? WheelNotchTarget(cursor) : 0;
        const int units = wheel_accumulator_.AccumulateForTarget(
            vertical, px, target, remote_action.m.s);
        if (units == 0) return 0;
        ip.mi.dwFlags =
            vertical ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
        ip.mi.mouseData = static_cast<DWORD>(units);
      } else if (remote_action.m.flag == MouseFlag::wheel_vertical) {
        ip.mi.dwFlags = MOUSEEVENTF_WHEEL;
        ip.mi.mouseData = remote_action.m.s * 120;
      } else {
        ip.mi.dwFlags = MOUSEEVENTF_HWHEEL;
        ip.mi.mouseData = remote_action.m.s * 120;
      }
      break;
    }
    default:
      break;
  }

  if (remote_action.m.position != MousePosition::current) {
    const int virtual_left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int virtual_top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int virtual_width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int virtual_height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (virtual_width <= 0 || virtual_height <= 0) {
      LOG_WARN("Remote mouse skipped: invalid virtual desktop geometry");
      return -1;
    }
    const auto to_absolute = [](float normalized, int extent, int origin,
                                int virtual_origin, int virtual_extent) {
      const auto pixel = static_cast<LONG>(std::lround(
          static_cast<double>(std::clamp(normalized, 0.0f, 1.0f)) *
          (extent - 1)));
      const auto range = (std::max)(1, virtual_extent - 1);
      return static_cast<LONG>(std::clamp<int64_t>(
          ((static_cast<int64_t>(pixel) + origin - virtual_origin) * 65535 +
           range / 2) /
              range,
          0, 65535));
    };
    ip.mi.dx = to_absolute(remote_action.m.x, display.width, display.left, virtual_left, virtual_width);
    ip.mi.dy = to_absolute(remote_action.m.y, display.height, display.top, virtual_top, virtual_height);
    // Preserve button edges, but let Explorer coalesce pending WM_MOUSEMOVE
    // messages when selection or resizing is slower than the input rate.
    ip.mi.dwFlags |= MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
  }
  ip.mi.dwExtraInfo = kInjectedMouseInputMarker;
  const UINT sent = SendInputOnUserDesktop(ip);
  if (sent != 1) {
    const DWORD error = GetLastError();
    LOG_WARN("SendInput failed for mouse x={}, y={}, wheel={}, flag={}, err={}",
             ip.mi.dx, ip.mi.dy, remote_action.m.s,
             static_cast<int>(remote_action.m.flag), error);
    SetLastError(error);
    return -1;
  }
  if ((remote_action.m.position == MousePosition::absolute ||
       remote_action.m.flag == MouseFlag::move) &&
      (ip.mi.dwFlags & MOUSEEVENTF_ABSOLUTE)) {
    const auto pixel = [](float value, int origin, int extent) {
      return origin + static_cast<int>(std::lround(std::clamp(value, 0.0f, 1.0f) * (extent - 1)));
    };
    RemotePointerDestinations().Sent(GetTickCount64(),
        pixel(remote_action.m.x, display.left, display.width),
        pixel(remote_action.m.y, display.top, display.height));
  }
  if (ip.mi.dwFlags & MOUSEEVENTF_LEFTDOWN) pressed_buttons_.fetch_or(1);
  if (ip.mi.dwFlags & MOUSEEVENTF_RIGHTDOWN) pressed_buttons_.fetch_or(2);
  if (ip.mi.dwFlags & MOUSEEVENTF_MIDDLEDOWN) pressed_buttons_.fetch_or(4);
  if (ip.mi.dwFlags & MOUSEEVENTF_LEFTUP) pressed_buttons_.fetch_and(~1u);
  if (ip.mi.dwFlags & MOUSEEVENTF_RIGHTUP) pressed_buttons_.fetch_and(~2u);
  if (ip.mi.dwFlags & MOUSEEVENTF_MIDDLEUP) pressed_buttons_.fetch_and(~4u);

  return 0;
}
}  // namespace crossdesk

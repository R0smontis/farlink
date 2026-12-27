// Exercise the production Windows mouse controller without injecting OS input.
#include "platform/windows/input/mouse/mouse_controller.h"
#include "platform/windows/input/windows_input_injector.h"
#include "platform/windows/input/windows_input_marker.h"

#include <iostream>
#include <vector>

namespace crossdesk {
static std::vector<MOUSEINPUT> packets;
UINT SendInputOnUserDesktop(const INPUT& input) {
  if (input.type != INPUT_MOUSE || input.mi.dwExtraInfo != kInjectedMouseInputMarker)
    return 0;
  packets.push_back(input.mi);
  return 1;
}
}  // namespace crossdesk

int main() {
  using namespace crossdesk;
  PlatformMouseController mouse;
  mouse.Init({DisplayInfo("4K", 0, 0, 3840, 2160)});
  RemoteAction action{};
  action.type = ControlType::mouse;
  action.m = {};
  action.m.flag = MouseFlag::move_relative;
  action.m.dx = 0.25f / 3840;
  action.m.dy = -0.125f / 2160;
  for (int i = 0; i < 1024; ++i)
    if (mouse.SendMouseCommand(action, 0)) return 1;
  long x = 0, y = 0;
  for (auto packet : packets) {
    if (packet.dwFlags != MOUSEEVENTF_MOVE) return 2;
    x += packet.dx;
    y += packet.dy;
  }
  if (x != 256 || y != -128) return 3;
  packets.clear();
  action.m = {};
  action.m.position = MousePosition::current;
  for (auto edge : {MouseFlag::left_down, MouseFlag::left_up}) {
    action.m.flag = edge;
    if (mouse.SendMouseCommand(action, 0)) return 4;
  }
  if (packets.size() != 2 || packets[0].dwFlags != MOUSEEVENTF_LEFTDOWN ||
      packets[1].dwFlags != MOUSEEVENTF_LEFTUP) return 5;

  packets.clear();
  action.m.position = MousePosition::absolute;
  action.m.x = action.m.y = 0.5f;
  for (auto edge : {MouseFlag::left_down, MouseFlag::move, MouseFlag::left_up}) {
    action.m.flag = edge;
    if (mouse.SendMouseCommand(action, 0)) return 6;
  }
  const auto absolute = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
  if (packets.size() != 3 || packets[0].dwFlags != (absolute | MOUSEEVENTF_LEFTDOWN) ||
      packets[1].dwFlags != absolute || packets[2].dwFlags != (absolute | MOUSEEVENTF_LEFTUP))
    return 7;
  packets.clear();
  for (const auto edge : {back_down, forward_down, back_up, forward_up}) {
    action.m.flag = edge;
    if (mouse.SendMouseCommand(action, 0)) return 8;
  }
  if (packets.size() != 4) return 9;
  for (size_t i = 0; i < packets.size(); ++i) {
    if (packets[i].dwFlags != (absolute | (i < 2 ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP)) ||
        packets[i].mouseData != (i % 2 ? XBUTTON2 : XBUTTON1)) return 10;
  }

  packets.clear();
  action.m.position = MousePosition::current;
  for (const auto edge : {back_down, forward_down}) {
    action.m.flag = edge;
    if (mouse.SendMouseCommand(action, 0)) return 11;
  }
  if (mouse.ReleasePressedButtons(16) != 16 ||
      mouse.ReleasePressedButtons() != kAllMouseButtons ||
      mouse.ReleasePressedButtons() != kAllMouseButtons) return 12;
  if (packets.size() != 4 || packets[0].dwFlags != MOUSEEVENTF_XDOWN ||
      packets[1].dwFlags != MOUSEEVENTF_XDOWN ||
      packets[2].dwFlags != MOUSEEVENTF_XUP || packets[2].mouseData != XBUTTON2 ||
      packets[3].dwFlags != MOUSEEVENTF_XUP || packets[3].mouseData != XBUTTON1)
    return 13;
  std::cout << "Relative counts, drag packets and five-button cleanup passed.\n";
}

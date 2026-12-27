/*
 * @Author: Farlink contributors
 * @Date: 2026-11-29
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Matrix test for the cross-OS keyboard controls:
 *
 *  CrossPlatformKeyboardSupported — true exactly for Windows<->macOS in
 *  either direction. Every same-platform pair, Unknown, Linux, iOS, Android
 *  and HarmonyOS hides the whole shortcut/mapping section.
 *
 *  SecureAttentionSupported — the Ctrl+Alt+Del / Win+L rows now belong to the
 *  same cross-OS section, so only a macOS controller driving a Windows host
 *  shows them. Same-platform, Linux and unknown pairs hide the rows while the
 *  wire/service path stays usable.
 *
 *  Ctrl<->Command mapping — the four left/right VKs swap with canonical
 *  scan-code/extended metadata for a Windows host, key-down/up flags and the
 *  keyboard_state heartbeat keep their structure, and the swap is active only
 *  for a Windows<->macOS pair with the per-device preference enabled.
 */

#include "features/input/key_mapping.h"
#include "device_controller/keyboard_converter.h"
#include "features/input/keyboard_platform_support.h"

#if defined(__linux__)
#include "platform/linux/input/linux_evdev_keycode.h"
#endif
#include <iostream>

namespace {

using crossdesk::ControlType;
using crossdesk::CrossPlatformKeyboardSupported;
using crossdesk::CtrlCommandSwapActive;
using crossdesk::HostPlatform;
using crossdesk::IsCtrlCommandSwapVk;
using crossdesk::KeyFlag;
using crossdesk::MapCtrlCommandKey;
using crossdesk::RemapCtrlCommandAction;
using crossdesk::SecureAttentionSupported;

int failures = 0;

void Expect(bool condition, const char* message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

void TestCrossPlatformMatrix() {
  constexpr HostPlatform kPlatforms[] = {
      HostPlatform::Unknown, HostPlatform::Windows, HostPlatform::MacOS,
      HostPlatform::Linux,   HostPlatform::IOS,     HostPlatform::Android,
      HostPlatform::HarmonyOS,
  };
  for (const HostPlatform controller : kPlatforms) {
    for (const HostPlatform controlled : kPlatforms) {
      const bool expected =
          (controller == HostPlatform::Windows &&
           controlled == HostPlatform::MacOS) ||
          (controller == HostPlatform::MacOS &&
           controlled == HostPlatform::Windows);
      const bool actual =
          CrossPlatformKeyboardSupported(controller, controlled);
      Expect(actual == expected,
             "cross-OS keyboard support must match the Windows<->macOS matrix");
    }
  }

  Expect(CrossPlatformKeyboardSupported(HostPlatform::MacOS,
                                        HostPlatform::Windows),
         "macOS controller driving a Windows host shows the section");
  Expect(CrossPlatformKeyboardSupported(HostPlatform::Windows,
                                        HostPlatform::MacOS),
         "Windows controller driving a macOS host shows the section");
  Expect(!CrossPlatformKeyboardSupported(HostPlatform::Windows,
                                         HostPlatform::Windows),
         "Windows-to-Windows hides the cross-OS section");
  Expect(!CrossPlatformKeyboardSupported(HostPlatform::MacOS,
                                         HostPlatform::MacOS),
         "macOS-to-macOS hides the cross-OS section");
  Expect(!CrossPlatformKeyboardSupported(HostPlatform::Linux,
                                         HostPlatform::MacOS),
         "Linux controller hides the cross-OS section");
  Expect(!CrossPlatformKeyboardSupported(HostPlatform::MacOS,
                                         HostPlatform::Unknown),
         "unknown controlled platform hides the cross-OS section until negotiated");
  Expect(!CrossPlatformKeyboardSupported(HostPlatform::Android,
                                         HostPlatform::Windows),
         "mobile controller hides the cross-OS section");
}

void TestSecureAttentionMatrix() {
  constexpr HostPlatform kPlatforms[] = {
      HostPlatform::Unknown, HostPlatform::Windows, HostPlatform::MacOS,
      HostPlatform::Linux,   HostPlatform::IOS,     HostPlatform::Android,
      HostPlatform::HarmonyOS,
  };
  for (const HostPlatform controller : kPlatforms) {
    for (const HostPlatform controlled : kPlatforms) {
      const bool expected = controller == HostPlatform::MacOS &&
                            controlled == HostPlatform::Windows;
      Expect(SecureAttentionSupported(controller, controlled) == expected,
             "secure-attention rows follow the cross-OS macOS->Windows pair");
    }
  }

  Expect(SecureAttentionSupported(HostPlatform::MacOS, HostPlatform::Windows),
         "macOS controller can send Ctrl+Alt+Del to Windows");
  Expect(!SecureAttentionSupported(HostPlatform::Windows,
                                   HostPlatform::Windows),
         "same-OS Windows hides the secure-attention rows");
  Expect(!SecureAttentionSupported(HostPlatform::Linux, HostPlatform::Windows),
         "Linux controller hides the secure-attention rows");
  Expect(!SecureAttentionSupported(HostPlatform::MacOS,
                                   HostPlatform::MacOS),
         "same-OS macOS hides the secure-attention rows");
}

void TestCtrlCommandMapping() {
  Expect(IsCtrlCommandSwapVk(0x11), "generic VK_CONTROL is mapped");
  Expect(IsCtrlCommandSwapVk(0xA2), "left Ctrl is mapped");
  Expect(IsCtrlCommandSwapVk(0xA3), "right Ctrl is mapped");
  Expect(IsCtrlCommandSwapVk(0x5B), "left Win/Command is mapped");
  Expect(IsCtrlCommandSwapVk(0x5C), "right Win/Command is mapped");
  Expect(!IsCtrlCommandSwapVk('A'), "letters are not mapped");
  Expect(!IsCtrlCommandSwapVk(0xA4), "Alt is not mapped");

  const auto left_ctrl = MapCtrlCommandKey(0xA2, 0x1D, false);
  Expect(left_ctrl.key_code == 0x5B && left_ctrl.scan_code == 0x5B &&
             left_ctrl.extended,
         "left Ctrl becomes left Win with Windows-host metadata");
  const auto right_ctrl = MapCtrlCommandKey(0xA3, 0x1D, true);
  Expect(right_ctrl.key_code == 0x5C && right_ctrl.scan_code == 0x5C &&
             right_ctrl.extended,
         "right Ctrl becomes right Win with Windows-host metadata");
  const auto left_win = MapCtrlCommandKey(0x5B, 0x5B, true);
  Expect(left_win.key_code == 0xA2 && left_win.scan_code == 0x1D &&
             !left_win.extended,
         "left Win becomes left Ctrl with Windows-host metadata");
  const auto right_win = MapCtrlCommandKey(0x5C, 0x5C, true);
  Expect(right_win.key_code == 0xA3 && right_win.scan_code == 0x1D &&
             right_win.extended,
         "right Win becomes right Ctrl with Windows-host metadata");
  const auto plain = MapCtrlCommandKey('A', 0x1E, false);
  Expect(plain.key_code == 'A' && plain.scan_code == 0x1E && !plain.extended,
         "ordinary keys keep their original code and metadata");
  const auto iso_forward = crossdesk::vkCodeToCGKeyCode.find(0xE2);
  Expect(iso_forward != crossdesk::vkCodeToCGKeyCode.end() &&
             iso_forward->second == 0x0A,
         "Windows ISO key maps to macOS section key");
  const auto iso_reverse = crossdesk::CGKeyCodeToVkCode.find(0x0A);
  Expect(iso_reverse != crossdesk::CGKeyCodeToVkCode.end() &&
             iso_reverse->second == 0xE2,
         "macOS section key maps back to VK_OEM_102");
}

void TestAuxiliaryKeys() {
  using namespace crossdesk;
  for (int key = 0x7C; key <= 0x87; ++key) {
    const int symbol = 0xFFCA + key - 0x7C;
    Expect(vkCodeToX11KeySym.at(key) == symbol && x11KeySymToVkCode.at(symbol) == key,
           "F13-F24 round-trip through X11");
  }
  for (int key = 0xA6; key <= 0xB7; ++key)
    Expect(x11KeySymToVkCode.at(vkCodeToX11KeySym.at(key)) == key,
           "browser, volume, media and application keys round-trip through X11");
  for (int key : {0x5D, 0x6C, 0x92})
    Expect(x11KeySymToVkCode.at(vkCodeToX11KeySym.at(key)) == key,
           "auxiliary X11 keys retain their VK identity");
  for (int key : {0x6C, 0x7D, 0x83, 0x92, 0xAD, 0xAE, 0xAF})
    Expect(CGKeyCodeToVkCode.at(vkCodeToCGKeyCode.at(key)) == key,
           "auxiliary macOS keys retain their VK identity");
  Expect(vkCodeToCGKeyCode.at(0x7C) == 0x69 && CGKeyCodeToVkCode.at(0x69) == 0x2C,
         "F13 is usable without changing the legacy Mac Print Screen mapping");
#if defined(__linux__)
  Expect(ResolveLinuxEvdevKeycodeFromWindowsKey(0x13, 0x1D, true) == KEY_PAUSE &&
             ResolveLinuxEvdevKeycodeFromWindowsKey(0, 0xE11D, false) == -1 &&
             ResolveLinuxEvdevKeycodeFromWindowsKey(0x2C, 0x37, false) == KEY_SYSRQ &&
             ResolveLinuxEvdevKeycodeFromWindowsKey(0xAD, 0x20, false) == KEY_MUTE &&
             ResolveLinuxEvdevKeycodeFromWindowsKey(0x44, 0x20, false) == KEY_D &&
             ResolveLinuxEvdevKeycodeFromWindowsKey(0x0D, 0xE01C, false) == KEY_KPENTER,
         "special and packed scans must not inject Ctrl, multiply, D or main Enter");
  Expect(LinuxEvdevKeycodeFromWindowsVk(0x10) == KEY_LEFTSHIFT &&
             LinuxEvdevKeycodeFromWindowsVk(0x87) == KEY_F24 &&
             LinuxEvdevKeycodeFromWindowsVk(0xA7) == KEY_FORWARD &&
             LinuxEvdevKeycodeFromWindowsVk(0xAD) == KEY_MUTE &&
             LinuxEvdevKeycodeFromWindowsVk(0xB3) == KEY_PLAYPAUSE &&
             LinuxEvdevKeycodeFromWindowsVk(0x6C) == KEY_KPCOMMA,
         "Wayland resolves modifiers, function, browser, audio and keypad keys");
#endif
}

void TestCtrlCommandAction() {
  crossdesk::RemoteAction down{};
  down.type = ControlType::keyboard;
  down.k.key_value = 0xA2;
  down.k.scan_code = 0x1D;
  down.k.extended = false;
  down.k.flag = KeyFlag::key_down;
  RemapCtrlCommandAction(down);
  Expect(down.k.key_value == 0x5B && down.k.scan_code == 0x5B &&
             down.k.extended && down.k.flag == KeyFlag::key_down,
         "key-down is remapped and keeps its flag");

  crossdesk::RemoteAction up{};
  up.type = ControlType::keyboard;
  up.k.key_value = 0x5C;
  up.k.scan_code = 0x5C;
  up.k.extended = true;
  up.k.flag = KeyFlag::key_up;
  RemapCtrlCommandAction(up);
  Expect(up.k.key_value == 0xA3 && up.k.scan_code == 0x1D &&
             up.k.extended && up.k.flag == KeyFlag::key_up,
         "key-up is remapped and keeps its flag");

  crossdesk::RemoteAction state{};
  state.type = ControlType::keyboard_state;
  state.ks.seq = 7;
  state.ks.pressed_count = 2;
  state.ks.pressed_keys[0] = {0xA3, 0x1D, true};
  state.ks.pressed_keys[1] = {'A', 0x1E, false};
  RemapCtrlCommandAction(state);
  Expect(state.ks.seq == 7 && state.ks.pressed_count == 2,
         "keyboard_state keeps its sequence and pressed count");
  Expect(state.ks.pressed_keys[0].key_value == 0x5C &&
             state.ks.pressed_keys[0].scan_code == 0x5C &&
             state.ks.pressed_keys[0].extended,
         "heartbeat entry is remapped with Windows-host metadata");
  Expect(state.ks.pressed_keys[1].key_value == 'A' &&
             state.ks.pressed_keys[1].scan_code == 0x1E &&
             !state.ks.pressed_keys[1].extended,
         "heartbeat ordinary key is untouched");
}

void TestCtrlCommandActive() {
  Expect(CtrlCommandSwapActive(true, HostPlatform::MacOS,
                               HostPlatform::Windows),
         "macOS->Windows can activate the swap");
  Expect(CtrlCommandSwapActive(true, HostPlatform::Windows,
                               HostPlatform::MacOS),
         "Windows->macOS can activate the swap");
  Expect(!CtrlCommandSwapActive(false, HostPlatform::MacOS,
                                HostPlatform::Windows),
         "disabled preference never activates");
  Expect(!CtrlCommandSwapActive(true, HostPlatform::Windows,
                                HostPlatform::Windows),
         "same-OS Windows never activates");
  Expect(!CtrlCommandSwapActive(true, HostPlatform::MacOS,
                                HostPlatform::MacOS),
         "same-OS macOS never activates");
  Expect(!CtrlCommandSwapActive(true, HostPlatform::Linux,
                                HostPlatform::Windows),
         "Linux controller never activates");
  Expect(!CtrlCommandSwapActive(true, HostPlatform::MacOS,
                                HostPlatform::Unknown),
         "unknown peer never activates");
}

}  // namespace

int main() {
  TestCrossPlatformMatrix();
  TestSecureAttentionMatrix();
  TestCtrlCommandMapping();
  TestAuxiliaryKeys();
  TestCtrlCommandAction();
  TestCtrlCommandActive();
  if (failures == 0) {
    std::cout << "keyboard_platform_support_test: all checks passed\n";
    return 0;
  }
  std::cerr << "keyboard_platform_support_test: " << failures
            << " check(s) failed\n";
  return 1;
}

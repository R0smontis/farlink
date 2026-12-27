import 'package:flutter/services.dart';

/// The remote input wire uses Windows virtual-key codes on all hosts.
int? remoteKeyCode(PhysicalKeyboardKey key, {
  bool swapCtrlCommand = false,
  List<int>? macModifierOrder,
}) {
  final usage = key.usbHidUsage - 0x00070000;
  if (usage >= 0x04 && usage <= 0x1d) return 0x41 + usage - 0x04;
  if (usage >= 0x1e && usage <= 0x26) return 0x31 + usage - 0x1e;
  if (usage >= 0x3a && usage <= 0x45) return 0x70 + usage - 0x3a;
  if (usage >= 0x59 && usage <= 0x61) return 0x61 + usage - 0x59;
  if (usage >= 0x68 && usage <= 0x73) return 0x7c + usage - 0x68;
  // The per-device Ctrl/Command swap is applied after the global Mac layout.
  if (macModifierOrder != null && usage >= 0xe0 && usage <= 0xe7) {
    final source = switch (usage & 3) { 3 => 0, 2 => 1, 0 => 2, _ => -1 };
    if (source >= 0) {
      final target = macModifierOrder[source];
      final right = usage >= 0xe4;
      if (target == 1) return right ? 0xa5 : 0xa4;
      return (target == 0) != swapCtrlCommand
          ? (right ? 0x5c : 0x5b) : (right ? 0xa3 : 0xa2);
    }
  }
  return switch (usage) {
    0x27 => 0x30,
    0x28 || 0x58 => 0x0d,
    0x29 => 0x1b,
    0x2a || 0xbb => 0x08, // Backspace / keypad backspace
    0x2b => 0x09,
    0x2c => 0x20,
    0x2d => 0xbd,
    0x2e => 0xbb,
    0x2f => 0xdb,
    0x30 => 0xdd,
    0x31 || 0x32 => 0xdc,
    0x33 => 0xba,
    0x34 => 0xde,
    0x35 => 0xc0,
    0x36 => 0xbc,
    0x37 => 0xbe,
    0x38 => 0xbf,
    0x39 => 0x14,
    0x46 => 0x2c,
    0x47 => 0x91,
    0x48 => 0x13,
    0x49 => 0x2d,
    0x4a => 0x24,
    0x4b => 0x21,
    0x4c => 0x2e,
    0x4d => 0x23,
    0x4e => 0x22,
    0x4f => 0x27,
    0x50 => 0x25,
    0x51 => 0x28,
    0x52 => 0x26,
    0x53 => 0x90,
    0x54 => 0x6f,
    0x55 => 0x6a,
    0x56 => 0x6d,
    0x57 => 0x6b,
    0x62 => 0x60,
    0x63 => 0x6e,
    0x64 => 0xe2,
    0x65 => 0x5d,
    0x67 => 0x92, // Keypad =
    0x75 => 0x2f, // Help
    0x77 => 0x29, // Select
    0x7f => 0xad, // Mute
    0x80 => 0xaf, // Volume up
    0x81 => 0xae, // Volume down
    0x85 => 0x6c, // Keypad separator
    0x88 || 0x90 => 0x15, // Kana / Hangul
    0x8a => 0x1c, // Convert
    0x8b => 0x1d, // NonConvert
    0x91 => 0x19, // Hanja
    0x9b => 0x03, // Cancel
    0xd8 => 0x0c, // Keypad Clear
    0xe0 => swapCtrlCommand ? 0x5b : 0xa2,
    0xe1 => 0xa0,
    0xe2 => 0xa4,
    0xe3 => swapCtrlCommand ? 0xa2 : 0x5b,
    0xe4 => swapCtrlCommand ? 0x5c : 0xa3,
    0xe5 => 0xa1,
    0xe6 => 0xa5,
    0xe7 => swapCtrlCommand ? 0xa3 : 0x5c,
    // Consumer controls use a separate HID page.
    _ => switch (key) {
      // Some keyboards report volume on the consumer page instead of 0x07.
      PhysicalKeyboardKey(usbHidUsage: 0x000c00e2) => 0xad,
      PhysicalKeyboardKey(usbHidUsage: 0x000c00ea) => 0xae,
      PhysicalKeyboardKey(usbHidUsage: 0x000c00e9) => 0xaf,
      PhysicalKeyboardKey.browserBack => 0xa6,
      PhysicalKeyboardKey.browserForward => 0xa7,
      PhysicalKeyboardKey.browserRefresh => 0xa8,
      PhysicalKeyboardKey.browserStop => 0xa9,
      PhysicalKeyboardKey.browserSearch => 0xaa,
      PhysicalKeyboardKey.browserFavorites => 0xab,
      PhysicalKeyboardKey.browserHome => 0xac,
      PhysicalKeyboardKey.mediaTrackNext => 0xb0,
      PhysicalKeyboardKey.mediaTrackPrevious => 0xb1,
      PhysicalKeyboardKey.mediaStop => 0xb2,
      PhysicalKeyboardKey.mediaPlayPause => 0xb3,
      PhysicalKeyboardKey.launchMail => 0xb4,
      PhysicalKeyboardKey.mediaSelect => 0xb5,
      PhysicalKeyboardKey.launchApp1 => 0xb6,
      PhysicalKeyboardKey.launchApp2 => 0xb7,
      PhysicalKeyboardKey.print => 0x2a,
      _ => null,
    },
  };
}

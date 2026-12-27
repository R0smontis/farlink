/*
 * @Author: DI JUNKUN
 * @Date: 2026-05-07
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOWS_KEY_METADATA_H_
#define _WINDOWS_KEY_METADATA_H_

#include <cstdint>

namespace crossdesk {

inline bool LookupWindowsKeyMetadataFromVk(int key_code,
                                           uint32_t* scan_code_out,
                                           bool* extended_out) {
  if (scan_code_out == nullptr || extended_out == nullptr) {
    return false;
  }

  // These set-1 scans do not depend on the controller's keyboard layout.
  // F24 is not contiguous with F13..F23.
  if (key_code >= 0x7C && key_code <= 0x87) {
    *scan_code_out = key_code == 0x87 ? 0x76 : 0x64 + key_code - 0x7C;
    *extended_out = false;
    return true;
  }

  // Consumer keys use the E0 prefix. Without it the very same scan codes
  // name printable keys (e.g. 0x20 is D, E0 20 is Mute).
  if (key_code >= 0xA6 && key_code <= 0xB7) {
    constexpr uint8_t scans[] = {
        0x6A, 0x69, 0x67, 0x68, 0x65, 0x66, 0x32,  // Browser Back through Home
        0x20, 0x2E, 0x30,                          // Mute, quieter, louder
        0x19, 0x10, 0x24, 0x22,                    // Next, previous, stop, play/pause
        0x6C, 0x6D, 0x6B, 0x21,                    // Mail, media, app 1, app 2
    };
    *scan_code_out = scans[key_code - 0xA6];
    *extended_out = true;
    return true;
  }

  switch (key_code) {
    case 0x21:  // Page Up
      *scan_code_out = 0x49;
      *extended_out = true;
      return true;
    case 0x22:  // Page Down
      *scan_code_out = 0x51;
      *extended_out = true;
      return true;
    case 0x23:  // End
      *scan_code_out = 0x4F;
      *extended_out = true;
      return true;
    case 0x24:  // Home
      *scan_code_out = 0x47;
      *extended_out = true;
      return true;
    case 0x25:  // Left Arrow
      *scan_code_out = 0x4B;
      *extended_out = true;
      return true;
    case 0x26:  // Up Arrow
      *scan_code_out = 0x48;
      *extended_out = true;
      return true;
    case 0x27:  // Right Arrow
      *scan_code_out = 0x4D;
      *extended_out = true;
      return true;
    case 0x28:  // Down Arrow
      *scan_code_out = 0x50;
      *extended_out = true;
      return true;
    case 0x2D:  // Insert
      *scan_code_out = 0x52;
      *extended_out = true;
      return true;
    case 0x2E:  // Delete
      *scan_code_out = 0x53;
      *extended_out = true;
      return true;
    case 0x2F:  // Help
      *scan_code_out = 0x63;
      *extended_out = false;
      return true;
    case 0x5D:  // Application menu
      *scan_code_out = 0x5D;
      *extended_out = true;
      return true;
    case 0x6C:  // Keypad separator
      *scan_code_out = 0x7E;
      *extended_out = false;
      return true;
    case 0x92:  // Keypad =
      *scan_code_out = 0x59;
      *extended_out = false;
      return true;
    case 0x6F:  // Numpad /
      *scan_code_out = 0x35;
      *extended_out = true;
      return true;
    case 0xA3:  // Right Ctrl
      *scan_code_out = 0x1D;
      *extended_out = true;
      return true;
    case 0xA5:  // Right Alt
      *scan_code_out = 0x38;
      *extended_out = true;
      return true;
    case 0x5B:  // Left Win
      *scan_code_out = 0x5B;
      *extended_out = true;
      return true;
    case 0x5C:  // Right Win
      *scan_code_out = 0x5C;
      *extended_out = true;
      return true;
    default:
      return false;
  }
}

}  // namespace crossdesk

#endif

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>

#include "virtual_keyboard_protocol.h"
#include "../../common/input/windows_key_metadata.h"

namespace crossdesk::virtual_keyboard {

// The modifier bits, a reserved byte and the usages of up to six held keys.
using State = std::array<uint8_t, FARLINK_KEYBOARD_STATE_SIZE>;

// The HID keyboard usage of a set 1 scan code, the reverse of the table the
// Windows HID keyboard driver turns usages into scan codes with. Zero: the
// key is not on the keyboard usage page, as with the media keys.
constexpr uint8_t UsageFromScan(uint32_t scan, bool extended) {
  if (extended) {
    switch (scan) {
      case 0x1c: return 0x58;  // keypad Enter
      case 0x1d: return 0xe4;  // right Control
      case 0x35: return 0x54;  // keypad /
      case 0x37: return 0x46;  // Print Screen
      case 0x38: return 0xe6;  // right Alt
      case 0x45: return 0x53;  // Num Lock
      case 0x46: return 0x48;  // Break
      case 0x47: return 0x4a;  // Home
      case 0x48: return 0x52;  // Up
      case 0x49: return 0x4b;  // Page Up
      case 0x4b: return 0x50;  // Left
      case 0x4d: return 0x4f;  // Right
      case 0x4f: return 0x4d;  // End
      case 0x50: return 0x51;  // Down
      case 0x51: return 0x4e;  // Page Down
      case 0x52: return 0x49;  // Insert
      case 0x53: return 0x4c;  // Delete
      case 0x5b: return 0xe3;  // left Windows
      case 0x5c: return 0xe7;  // right Windows
      case 0x5d: return 0x65;  // Menu
      default: return 0;
    }
  }
  constexpr uint8_t keys[] = {
      0x00, 0x29, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23,  // 00: Esc 1-6
      0x24, 0x25, 0x26, 0x27, 0x2d, 0x2e, 0x2a, 0x2b,  // 08: 7-0 - = Back Tab
      0x14, 0x1a, 0x08, 0x15, 0x17, 0x1c, 0x18, 0x0c,  // 10: Q W E R T Y U I
      0x12, 0x13, 0x2f, 0x30, 0x28, 0xe0, 0x04, 0x16,  // 18: O P [ ] Enter LCtrl A S
      0x07, 0x09, 0x0a, 0x0b, 0x0d, 0x0e, 0x0f, 0x33,  // 20: D F G H J K L ;
      0x34, 0x35, 0xe1, 0x31, 0x1d, 0x1b, 0x06, 0x19,  // 28: ' ` LShift \ Z X C V
      0x05, 0x11, 0x10, 0x36, 0x37, 0x38, 0xe5, 0x55,  // 30: B N M , . / RShift KP*
      0xe2, 0x2c, 0x39, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e,  // 38: LAlt Space Caps F1-F5
      0x3f, 0x40, 0x41, 0x42, 0x43, 0x53, 0x47, 0x5f,  // 40: F6-F10 Num Scroll KP7
      0x60, 0x61, 0x56, 0x5c, 0x5d, 0x5e, 0x57, 0x59,  // 48: KP8 KP9 KP- KP4-6 KP+ KP1
      0x5a, 0x5b, 0x62, 0x63, 0x46, 0x00, 0x64, 0x44,  // 50: KP2 KP3 KP0 KP. SysRq - ISO\ F11
      0x45, 0x67, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // 58: F12 KP=
      0x00, 0x00, 0x00, 0x00, 0x68, 0x69, 0x6a, 0x6b,  // 60: F13-F16
      0x6c, 0x6d, 0x6e, 0x6f, 0x70, 0x71, 0x72, 0x00,  // 68: F17-F23
      0x88, 0x00, 0x00, 0x87, 0x00, 0x00, 0x73, 0x00,  // 70: Kana Ro F24
      0x00, 0x8a, 0x00, 0x8b, 0x00, 0x89, 0x85, 0x00,  // 78: Henkan Muhenkan Yen KP,
  };
  return scan < sizeof(keys) ? keys[scan] : uint8_t{0};
}

// The key of this machine's keyboard that types virtual key `vk`, so a remote
// A stays an A whatever layout Windows uses here. `map_scan` is
// MapVirtualKeyEx(MAPVK_VK_TO_VSC_EX) for that layout. Without a virtual key
// the controller's own scan code names the key.
template <typename MapScan>
uint8_t UsageFromKey(int vk, uint32_t scan, bool extended, MapScan map_scan) {
  if (vk > 0 && vk < 255) {
    // Windows reports scan codes for these three that name other keys.
    if (vk == 0x13) return 0x48;  // Pause
    if (vk == 0x2c) return 0x46;  // Print Screen
    if (vk == 0x90) return 0x53;  // Num Lock
    uint32_t known = 0;
    bool known_extended = false;
    if (LookupWindowsKeyMetadataFromVk(vk, &known, &known_extended))
      return UsageFromScan(known, known_extended);
    const uint32_t mapped = static_cast<uint32_t>(map_scan(vk));
    if ((mapped & 0xff00) == 0xe100) return 0;
    if (mapped & 0xff)
      return UsageFromScan(mapped & 0xff,
                           extended || (mapped & 0xff00) == 0xe000);
  }
  if ((scan & 0xff00) == 0xe100 || !(scan & 0xff)) return 0;
  return UsageFromScan(scan & 0xff, extended || (scan & 0xff00) == 0xe000);
}

// The keys remote controllers hold on the virtual keyboard. Every change goes
// out as the whole state, so a report that was lost is corrected by the next.
class Keys {
 public:
  // True when Windows received the key through the virtual keyboard. False
  // sends the caller to its other route: the keyboard is away or not allowed,
  // has no such key, or did not press the key that is now released.
  // `map_scan` is as for UsageFromKey. `send` takes the State and says
  // whether the keyboard accepted it.
  template <typename MapScan, typename Send>
  bool Apply(int vk, uint32_t scan, bool extended, bool down, bool allowed,
             uint32_t now_ms, MapScan&& map_scan, Send&& send) {
    // The wire names a key by its virtual key, or by its scan code alone,
    // with the extended prefix packed into it or as a flag.
    const bool prefixed = extended || (scan & 0xff00) == 0xe000;
    const int key = vk > 0 ? vk
                           : static_cast<int>(0x10000 | (prefixed ? 0x100 : 0) | (scan & 0xff));
    const auto held = held_.find(key);
    if (!down) {
      if (held == held_.end()) return false;
      // The key goes up where it went down, whatever the layout says now.
      const uint8_t usage = held->second;
      held_.erase(held);
      if (Holds(usage)) return true;
      Release(usage);
      // A keyboard that may not type now still has to let go of the key. The
      // caller's route then releases it for Windows.
      return Deliver(now_ms, send) && allowed;
    }
    // A held key that goes down again is the controller's auto-repeat.
    // Windows repeats the keys of this keyboard itself.
    if (held != held_.end()) return true;
    const uint8_t usage = UsageFromKey(vk, scan, extended, map_scan);
    if (!usage || !allowed || (failed_ && now_ms - failed_at_ms_ < kRetryMs))
      return false;
    // Two keys can share a place on the keyboard, as Control and left Control.
    if (!Holds(usage)) {
      if (!Press(usage)) return false;
      if (!Deliver(now_ms, send)) {
        Release(usage);
        return false;
      }
    }
    held_[key] = usage;
    return true;
  }

  const State& state() const { return state_; }

 private:
  // A keyboard that is not installed is asked again only this often.
  static constexpr uint32_t kRetryMs = 5000;

  static constexpr bool Modifier(uint8_t usage) { return usage >= 0xe0 && usage <= 0xe7; }

  // Whether a key that is still down holds this usage.
  bool Holds(uint8_t usage) const {
    for (const auto& entry : held_)
      if (entry.second == usage) return true;
    return false;
  }

  // False when six other keys are down already.
  bool Press(uint8_t usage) {
    if (Modifier(usage)) {
      state_[0] |= static_cast<uint8_t>(1u << (usage - 0xe0));
      return true;
    }
    for (size_t slot = 2; slot < state_.size(); ++slot) {
      if (state_[slot]) continue;
      state_[slot] = usage;
      return true;
    }
    return false;
  }

  void Release(uint8_t usage) {
    if (Modifier(usage)) {
      state_[0] &= static_cast<uint8_t>(~(1u << (usage - 0xe0)));
      return;
    }
    for (size_t slot = 2; slot < state_.size(); ++slot)
      if (state_[slot] == usage) state_[slot] = 0;
  }

  template <typename Send>
  bool Deliver(uint32_t now_ms, Send& send) {
    failed_ = !send(state_);
    if (failed_) failed_at_ms_ = now_ms;
    return !failed_;
  }

  State state_{};
  // The usage each key that is down was pressed with.
  std::unordered_map<int, uint8_t> held_;
  bool failed_ = false;
  uint32_t failed_at_ms_ = 0;
};

}  // namespace crossdesk::virtual_keyboard

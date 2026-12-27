#pragma once

#include <cstddef>
#include <cstdint>

#include "windows_key_metadata.h"

namespace crossdesk::windows_keyboard {

struct Key {
  uint16_t vk = 0;
  uint16_t scan = 0;
  bool extended = false;
};

// Keep explicit physical scans, including non-extended keypad navigation.
// Browser/media VKs have no unprefixed form. A missing E0 on a legacy
// sender must not turn their scans into ordinary keyboard input.
template <typename MapScan>
Key ResolveKey(int vk, uint32_t scan, bool extended, MapScan map_scan) {
  if (vk < 0 || vk > 254) return {};
  if (scan == 0 && vk != 0 &&
      !LookupWindowsKeyMetadataFromVk(vk, &scan, &extended)) {
    scan = map_scan(vk);
  }
  // The wire can carry MAPVK_VK_TO_VSC_EX's packed E0 prefix or a
  // separate flag. A keypad Enter may have only the flag and a VK.
  extended = extended || (scan & 0xff00) == 0xe000 ||
             (vk >= 0xa6 && vk <= 0xb7);
  // E1 cannot be represented by KEYEVENTF_EXTENDEDKEY. Never turn a
  // scan-only Pause sequence into a bare Ctrl press by truncating it.
  if (!vk && (scan & 0xff00) == 0xe100) return {};
  return {static_cast<uint16_t>(vk), static_cast<uint16_t>(scan & 0xff),
          extended};
}

struct TextKey {
  Key key;
  bool press_shift = false;
};

// A text commit must not turn into Alt+Tab, Shift+Tab or Ctrl+Enter.
// Zero selects the same literal Unicode path as other conflicting chords.
constexpr int TextControlVk(wchar_t character, bool shift_held, bool shortcuts) {
  if (shift_held || shortcuts) return 0;
  if (character == L'\t') return 0x09;  // VK_TAB
  if (character == L'\r' || character == L'\n') return 0x0d;  // VK_RETURN
  return 0;
}

// VkKeyScanExW returns VK in the low byte and modifier requirements above it.
// Committed text must never become a Ctrl/Alt shortcut, a dead key or a
// differently cased letter. Only synthesize Shift if we will own its release.
template <typename Resolve, typename Matches>
TextKey ResolveTextKey(wchar_t character, int mapping, bool caps_lock,
                       bool shift_held, Resolve resolve, Matches matches) {
  if (mapping < 0 || mapping > 0x1fe || (mapping & 0xff) == 0 ||
      (mapping & 0xff) == 0xff) return {};
  const Key key = resolve(mapping & 0xff);
  if (!key.scan) return {};
  bool shift = (mapping & 0x100) != 0;
  if (caps_lock && ((character >= L'A' && character <= L'Z') ||
                    (character >= L'a' && character <= L'z'))) shift = !shift;
  if ((shift_held && !shift) || !matches(key, shift)) return {};
  return {key, shift && !shift_held};
}

struct Releases {
  size_t first = 0;
  size_t count = 0;
};

// Each character is a down/up pair, optionally enclosed by a Shift pair.
// A short write inside a pair needs only the following consecutive up edges.
// After Shift-down alone, skip both uninserted edges of the character.
template <typename IsUp>
Releases MissingReleases(size_t sent, size_t count, IsUp is_up) {
  if (!sent || sent >= count) return {};
  if (is_up(sent)) return {sent, sent + 1 < count && is_up(sent + 1) ? 2u : 1u};
  if (!is_up(sent - 1)) return {sent + 2, 1};
  return {};
}

}  // namespace crossdesk::windows_keyboard

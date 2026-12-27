#include <array>
#include <iostream>

#include "platform/windows/input/windows_keyboard_policy.h"
#if defined(_WIN32)
#include "platform/windows/input/windows_text_input.h"
#endif

int main() {
  using namespace crossdesk::windows_keyboard;
  int failures = 0;
  const auto check = [&](bool condition, const char* message) {
    if (!condition) { ++failures; std::cerr << message << '\n'; }
  };
  const auto scan = [](int vk) { return vk == 'A' ? 0x1eu : 0u; };
  const auto resolve = [&](int vk) { return ResolveKey(vk, 0, false, scan); };
  const auto right_ctrl = resolve(0xa3);
  check(right_ctrl.vk == 0xa3 && right_ctrl.scan == 0x1d && right_ctrl.extended,
        "right Ctrl requires E0 metadata");
  check(resolve(0xa6).scan == 0x6a && resolve(0xa7).scan == 0x69 &&
        resolve(0xad).scan == 0x20 && resolve(0xb3).scan == 0x22 &&
        resolve(0xb7).scan == 0x21, "browser, volume, media and launch scans");
  for (int vk = 0xa6; vk <= 0xb7; ++vk) {
    const auto consumer = resolve(vk);
    check(consumer.vk == vk && consumer.scan && consumer.extended,
          "consumer keys must not alias unprefixed keyboard scans");
    check(ResolveKey(vk, consumer.scan, false, scan).extended,
          "a legacy consumer scan without E0 must retain its VK identity");
  }
  check(!ResolveKey('D', 0x20, false, scan).extended,
        "D must not become volume mute just because the low scan matches");
  check(resolve(0x6c).scan == 0x7e && !resolve(0x6c).extended &&
        resolve(0x92).scan == 0x59 && !resolve(0x92).extended,
        "preserve keypad separator and equals identity");
  check(resolve(0x2f).scan == 0x63 && !resolve(0x2f).extended,
        "Help must use the Windows VK_HELP scan, not E0 F1");
  for (int vk = 0x7c; vk <= 0x87; ++vk) {
    const auto key = resolve(vk);
    check(key.scan == (vk == 0x87 ? 0x76 : 0x64 + vk - 0x7c) && !key.extended,
          "F13-F24 need physical scans even without a Windows layout");
  }
  const auto numpad = ResolveKey(0x25, 0x4b, false, scan);
  check(numpad.vk == 0x25 && numpad.scan == 0x4b && !numpad.extended,
        "preserve non-extended keypad navigation metadata");
  const auto physical = ResolveKey(0, 0x35, true, scan);
  check(!physical.vk && physical.scan == 0x35 && physical.extended,
        "an unknown VK still permits explicit scan input");
  const auto packed = ResolveKey(0, 0xe035, false, scan);
  check(packed.scan == physical.scan && packed.extended,
        "packed E0 keypad divide must not become main-keyboard slash");
  const auto keypad_enter = ResolveKey(0x0d, 0, true, [](int) { return 0x1cu; });
  check(keypad_enter.scan == 0x1c && keypad_enter.extended,
        "mapping a missing scan must preserve keypad Enter's explicit E0 flag");
  check(!ResolveKey(0, 0xe11d, false, scan).scan,
        "a scan-only E1 Pause prefix must never press Ctrl");
  check(TextControlVk(L'\t', false, false) == 0x09 &&
        TextControlVk(L'\r', false, false) == 0x0d &&
        TextControlVk(L'\n', false, false) == 0x0d,
        "unmodified text controls preserve Tab and Return");
  check(!TextControlVk(L'\t', false, true) && !TextControlVk(L'\t', true, false) &&
        !TextControlVk(L'\r', false, true) && !TextControlVk(L'\n', true, false),
        "modified text controls must not trigger shortcuts or navigate focus");
  const auto lower = ResolveTextKey(L'a', 'A', false, false, resolve,
      [](Key key, bool shift) { return key.vk == 'A' && !shift; });
  check(lower.key.vk == 'A' && lower.key.scan == 0x1e && !lower.press_shift,
        "lowercase text carries the VK and foreground scan");
  const auto shifted = [](Key, bool shift) { return shift; };
  check(ResolveTextKey(L'A', 0x141, false, false, resolve, shifted).press_shift,
        "uppercase text must synthesize a Shift pair");
  check(ResolveTextKey(L'a', 0x41, true, false, resolve, shifted).press_shift,
        "Caps Lock reverses the Shift requirement for lowercase text");
  const auto held = ResolveTextKey(L'A', 0x141, false, true, resolve, shifted);
  check(held.key.vk == 'A' && !held.press_shift, "never release a pre-existing Shift");
  const auto matches = [](Key, bool) { return true; };
  check(!ResolveTextKey(L'a', 0x41, false, true, resolve, matches).key.vk,
        "a conflicting held modifier requires literal text");
  check(!ResolveTextKey(L'@', 0x641, false, false, resolve, matches).key.vk &&
        !ResolveTextKey(L'?', -1, false, false, resolve, matches).key.vk,
        "unsupported chords must not turn text into a shortcut");
  check(!ResolveTextKey(L'^', 0x41, false, false, resolve,
                        [](Key, bool) { return false; }).key.vk,
        "dead keys and failed round trips need Unicode fallback");

  constexpr std::array<bool, 8> ups = {false, true, false, false, true, true, false, true};
  const auto cleanup = [&](size_t n, size_t first, size_t count) {
    const auto releases = MissingReleases(n, ups.size(), [&](size_t i) { return ups.at(i); });
    check(releases.first == first && releases.count == count,
          "a short batch must release exactly the keys it pressed");
  };
  cleanup(0, 0, 0); cleanup(1, 1, 1); cleanup(2, 0, 0);
  cleanup(3, 5, 1); cleanup(4, 4, 2); cleanup(5, 5, 1);
  cleanup(6, 0, 0); cleanup(7, 7, 1); cleanup(8, 0, 0);

#if defined(_WIN32)
  using namespace crossdesk;
  INPUT input{};
  for (int vk = VK_BROWSER_BACK; vk <= VK_LAUNCH_APP2; ++vk) {
    const auto scan_code = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
    for (bool down : {true, false}) {
      check(BuildWindowsKeyboardInput(vk, down, 0, false, input) &&
            input.ki.wVk == vk &&
            (!scan_code || (0xe000u | input.ki.wScan) == scan_code) &&
            input.ki.dwFlags == (KEYEVENTF_EXTENDEDKEY | (down ? 0 : KEYEVENTF_KEYUP)),
            "both consumer edges carry the VK and E0 scan without typing a letter");
    }
  }
  check(BuildWindowsKeyboardInput('A', true, 0x1e, false, input) &&
        input.ki.wVk == 'A' && input.ki.wScan == 0x1e && !input.ki.dwFlags &&
        input.ki.dwExtraInfo == kInjectedKeyboardInputMarker,
        "known keys must retain the VK, scan and privacy marker");
  check(BuildWindowsKeyboardInput(VK_RCONTROL, false, 0, false, input) &&
        input.ki.wVk == VK_RCONTROL && input.ki.wScan == 0x1d &&
        input.ki.dwFlags == (KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP),
        "right Ctrl release preserves the extended flag");
  check(BuildWindowsKeyboardInput(0, true, 0x35, true, input) &&
        input.ki.dwFlags == (KEYEVENTF_SCANCODE | KEYEVENTF_EXTENDEDKEY),
        "scan-only mode is reserved for missing VKs");
  check(BuildWindowsKeyboardInput(0, false, 0xe035, false, input) &&
        !input.ki.wVk && input.ki.wScan == 0x35 &&
        input.ki.dwFlags == (KEYEVENTF_SCANCODE | KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP) &&
        input.ki.dwExtraInfo == kInjectedKeyboardInputMarker,
        "a packed extended release must match its scan-only down edge");
  check(!BuildWindowsKeyboardInput(0, true, 0xe11d, false, input),
        "reject unrepresentable scan-only Pause instead of injecting Ctrl");
  std::vector<INPUT> batch;
  check(BuildWindowsTextInputs("\r\n\t\xf0\x9f\x98\x80", batch) &&
        batch.size() == 8 && batch[0].ki.wVk == VK_RETURN &&
        batch[2].ki.wVk == VK_TAB && batch[4].ki.wScan == 0xd83d &&
        batch[6].ki.wScan == 0xde00 && batch[6].ki.dwFlags == KEYEVENTF_UNICODE,
        "CRLF normalization and surrogate pairs survive keyboard conversion");
  check(!BuildWindowsTextInputs("A\xc0\x80", batch) && batch.empty(),
        "reject invalid UTF-8 before emitting any keystrokes");
  batch = {WindowsKeyInput({VK_LSHIFT, 0x2a}, true), WindowsKeyInput({'A', 0x1e}, true),
           WindowsKeyInput({'A', 0x1e}, false), WindowsKeyInput({VK_LSHIFT, 0x2a}, false)};
  int calls = 0;
  const auto sent = SendWindowsTextInputs(batch, [&](INPUT* data, UINT count) -> UINT {
    if (++calls == 1) { SetLastError(ERROR_ACCESS_DENIED); return 2; }
    check(data == batch.data() + 2 && count == 2, "recover A and Shift without replay");
    SetLastError(ERROR_SUCCESS);
    return count;
  });
  check(sent == 2 && calls == 2 && GetLastError() == ERROR_ACCESS_DENIED,
        "cleanup preserves the original short count and failure");
#endif
  return failures ? 1 : 0;
}

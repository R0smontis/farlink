#include <iostream>
#include <vector>

#include "platform/windows/virtual_keyboard/virtual_keyboard_keys.h"

int main() {
  using namespace crossdesk::virtual_keyboard;
  int failures = 0;
  const auto check = [&](bool condition, const char* message) {
    if (!condition) { ++failures; std::cerr << message << '\n'; }
  };

  // A US layout for the keys used below; everything else is unmapped.
  const auto us = [](int vk) -> unsigned {
    switch (vk) {
      case 'A': return 0x1e;
      case 'Q': return 0x10;
      case 0x0d: return 0x1c;    // Enter
      case 0x11: return 0x1d;    // Control
      case 0xa2: return 0x1d;    // left Control
      case 0xa1: return 0x36;    // right Shift
      case 0x5d: return 0xe05d;  // Menu
      case 0xad: return 0xe020;  // Volume Mute
      default: return 0;
    }
  };
  check(UsageFromKey('A', 0, false, us) == 0x04, "A is usage 04");
  // On an AZERTY host the key that types A sits where a US keyboard has Q.
  check(UsageFromKey('A', 0x1e, false, [](int) { return 0x10u; }) == 0x14,
        "the host layout, not the controller's scan code, places a virtual key");
  check(UsageFromKey(0x0d, 0, false, us) == 0x28 &&
        UsageFromKey(0x0d, 0, true, us) == 0x58,
        "the extended flag tells the keypad Enter from the main one");
  check(UsageFromKey(0x11, 0, false, us) == 0xe0 &&
        UsageFromKey(0xa3, 0, false, us) == 0xe4 &&
        UsageFromKey(0xa1, 0, false, us) == 0xe5 &&
        UsageFromKey(0x5b, 0, false, us) == 0xe3,
        "modifiers keep their side");
  check(UsageFromKey(0x25, 0x4b, false, us) == 0x50 &&
        UsageFromKey(0x2e, 0, false, us) == 0x4c &&
        UsageFromKey(0x5d, 0, false, us) == 0x65,
        "navigation keys are the extended keys, never the keypad");
  check(UsageFromKey(0x13, 0, false, [](int) { return 0xe11du; }) == 0x48 &&
        UsageFromKey(0x2c, 0, true, us) == 0x46 &&
        UsageFromKey(0x90, 0, false, us) == 0x53,
        "Pause, Print Screen and Num Lock have irregular scan codes");
  check(UsageFromKey(0xad, 0, false, us) == 0 && UsageFromKey(0xe8, 0, false, us) == 0,
        "media keys and unassigned keys are not on the keyboard page");
  for (int vk = 0x7c; vk <= 0x87; ++vk)
    check(UsageFromKey(vk, 0, false, us) == 0x68 + vk - 0x7c,
          "F13-F24 must reach the virtual keyboard without a layout mapping");
  for (int vk = 0xa6; vk <= 0xb7; ++vk)
    check(UsageFromKey(vk, 0, false, us) == 0,
          "browser, volume, media and launch keys must fall back to the VK route");
  check(UsageFromKey(0, 0xe035, false, us) == 0x54 &&
        UsageFromKey(0, 0x35, false, us) == 0x38 &&
        UsageFromKey(0, 0xe11d, false, us) == 0,
        "without a virtual key the controller's scan code names the key");

  std::vector<State> sent;
  bool accept = true;
  const auto send = [&](const State& state) {
    if (accept) sent.push_back(state);
    return accept;
  };
  // Virtual keys A..Z sit on consecutive usages here, for six-key tests.
  const auto letters = [&](int vk) -> unsigned {
    constexpr unsigned scans[] = {0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22};
    return vk >= 'A' && vk <= 'G' ? scans[vk - 'A'] : us(vk);
  };
  const auto apply = [&](Keys& keys, int vk, bool down, bool allowed = true,
                         uint32_t now = 0) {
    return keys.Apply(vk, 0, false, down, allowed, now, letters, send);
  };
  {
    Keys keys;
    check(apply(keys, 0x11, true) && apply(keys, 'A', true) && sent.size() == 2 &&
          sent[1] == State{0x01, 0, 0x04},
          "a held modifier and a key share one report");
    check(apply(keys, 'A', true) && sent.size() == 2,
          "auto-repeat of a held key sends nothing: Windows repeats it");
    check(apply(keys, 'A', false) && apply(keys, 0x11, false) && sent.back() == State{},
          "releases empty the report");
    check(!apply(keys, 'A', false) && !apply(keys, 0xad, true),
          "a key this keyboard did not press, or does not have, goes the other way");
  }
  {
    Keys keys;
    bool azerty = false;
    const auto layout = [&](int vk) -> unsigned { return vk == 'A' ? (azerty ? 0x10 : 0x1e) : 0; };
    check(keys.Apply('A', 0, false, true, true, 0, layout, send) && sent.back() == State{0, 0, 0x04},
          "A goes down under the first layout");
    azerty = true;
    check(keys.Apply('A', 0, false, false, true, 0, layout, send) && sent.back() == State{},
          "a layout switch while a key is held must not leave it down");
  }
  {
    Keys keys;
    const size_t before = sent.size();
    check(apply(keys, 0x11, true) && apply(keys, 0xa2, true) && sent.size() == before + 1,
          "Control and left Control are one key of the keyboard");
    check(apply(keys, 0x11, false) && sent.size() == before + 1 && apply(keys, 0xa2, false) &&
          sent.back() == State{},
          "it goes up when the last of them does");
  }
  {
    Keys keys;
    for (int vk = 'A'; vk <= 'F'; ++vk) apply(keys, vk, true);
    const size_t before = sent.size();
    check(!apply(keys, 'G', true) && sent.size() == before,
          "a seventh key does not fit the report");
    check(apply(keys, 0xa1, true), "modifiers do not count against the six");
  }
  {
    Keys keys;
    accept = false;
    check(!apply(keys, 'A', true, true, 1000) && keys.state() == State{},
          "a key the keyboard did not take is not held");
    accept = true;
    const size_t before = sent.size();
    check(!apply(keys, 'A', true, true, 3000) && sent.size() == before,
          "a missing keyboard is not asked again for every key");
    check(apply(keys, 'A', true, true, 6000), "it is asked again later");
    accept = false;
    check(!apply(keys, 'A', false, true, 6100) && keys.state() == State{},
          "a release that got lost still leaves the key up for the next report");
    accept = true;
    check(apply(keys, 'B', true, true, 12000) && sent.back() == State{0, 0, 0x05},
          "the next report carries the truth");
  }
  {
    Keys keys;
    check(!apply(keys, 'A', true, false), "a blocked keyboard presses nothing");
    apply(keys, 'A', true);
    const size_t before = sent.size();
    check(!apply(keys, 'A', false, false) && sent.size() == before + 1 && sent.back() == State{},
          "a key held when the keyboard is blocked is let go, and the caller releases it too");
  }
  {
    Keys keys;
    check(keys.Apply(0, 0xe035, false, true, true, 0, us, send) && sent.back() == State{0, 0, 0x54} &&
          keys.Apply(0, 0x35, true, false, true, 0, us, send) && sent.back() == State{},
          "a scan-only key is the same key with a packed or a separate extended flag");
  }
  return failures ? 1 : 0;
}

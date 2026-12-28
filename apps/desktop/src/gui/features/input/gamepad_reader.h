// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <string_view>
#include <gamepad_wire.h>

namespace crossdesk::pad {
inline State Sample(SDL_Gamepad* pad) {
  constexpr SDL_GamepadButton keys[] = {
      SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN,
      SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
      SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_BACK,
      SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK,
      SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
      SDL_GAMEPAD_BUTTON_GUIDE, SDL_GAMEPAD_BUTTON_INVALID,
      SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST,
      SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH};
  State result{};
  for (unsigned i = 0; i < 16; ++i)
    if (i != 11 && SDL_GetGamepadButton(pad, keys[i]))
      result.buttons |= static_cast<uint16_t>(1u << i);
  const auto trigger = [pad](SDL_GamepadAxis axis) {
    return static_cast<uint8_t>(std::max(0, int(SDL_GetGamepadAxis(pad, axis))) >> 7);
  };
  result.lt = trigger(SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
  result.rt = trigger(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
  result.lx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
  result.ly = FlipY(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY));
  result.rx = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
  result.ry = FlipY(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY));
  return result;
}

// Owned by one input pump. A hotplug does not renumber other players.
class Reader {
  struct Slot {
    SDL_Gamepad* pad = nullptr;
    State last{};
    uint64_t heartbeat = 0;
  };
  std::array<Slot, kSlots> slots_{};
  uint64_t scan_at_ = 0;

 public:
  Reader() = default;
  Reader(const Reader&) = delete;
  Reader& operator=(const Reader&) = delete;
  ~Reader() { for (auto& slot : slots_) if (slot.pad) SDL_CloseGamepad(slot.pad); }
  bool Any() const {
    return std::any_of(slots_.begin(), slots_.end(), [](auto& s) { return s.pad != nullptr; });
  }
  template <class Send>
  void Poll(uint64_t now, Send send, bool release = false) {
    if (!release) SDL_UpdateGamepads();
    for (uint8_t i = 0; i < kSlots; ++i) {
      auto& s = slots_[i];
      if (s.pad && (release || !SDL_GamepadConnected(s.pad))) {
        send(i, false, State{});
        SDL_CloseGamepad(s.pad);
        s = {};
        scan_at_ = 0;
      }
    }
    if (release) return;
    if (now >= scan_at_) {
      scan_at_ = now + 400;
      int count = 0;
      auto* ids = SDL_GetGamepads(&count);
      for (int j = 0; j < count; ++j) {
        const char* name = SDL_GetGamepadNameForID(ids[j]);
        if (name && std::string_view(name).starts_with("Farlink Gamepad ")) continue;
        if (std::any_of(slots_.begin(), slots_.end(), [&](auto& s) {
              return s.pad && SDL_GetGamepadID(s.pad) == ids[j];
            })) continue;
        auto empty = std::find_if(slots_.begin(), slots_.end(), [](auto& s) { return !s.pad; });
        if (empty == slots_.end()) break;
        empty->pad = SDL_OpenGamepad(ids[j]);
      }
      SDL_free(ids);
    }
    for (uint8_t i = 0; i < kSlots; ++i) {
      auto& s = slots_[i];
      if (!s.pad) continue;
      const auto current = Sample(s.pad);
      if (now < s.heartbeat && current == s.last) continue;
      if (send(i, true, current)) {
        s.last = current;
        s.heartbeat = now + 150;
      }
    }
  }
};
}  // namespace crossdesk::pad

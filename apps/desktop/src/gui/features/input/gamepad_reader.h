// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <string_view>
#include "gamepad_snapshot.h"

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
  const SDL_JoystickID device_;
  std::array<SDL_Gamepad*, kSlots> slots_{};
  uint64_t scan_at_ = 0;

 public:
  explicit Reader(SDL_JoystickID device = 0) : device_(device) {}
  Reader(const Reader&) = delete;
  Reader& operator=(const Reader&) = delete;
  ~Reader() { Suspend(); }

  // SDL subsystem lifetime belongs to the main thread, not to viewport focus.
  bool Initialize() {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) return false;
    SDL_SetGamepadEventsEnabled(false);
    SDL_SetJoystickEventsEnabled(false);
    return true;
  }
  void Shutdown() { SDL_QuitSubSystem(SDL_INIT_GAMEPAD); }
  void Suspend() {
    for (auto& pad : slots_) {
      if (pad) SDL_CloseGamepad(pad);
      pad = nullptr;
    }
    scan_at_ = 0;
  }

  template<class Active>
  bool Read(Snapshot& snapshot, Active active) {
    SDL_UpdateGamepads();
    if (!active()) return false;
    for (auto& pad : slots_) {
      if (pad && !SDL_GamepadConnected(pad)) {
        SDL_CloseGamepad(pad);
        pad = nullptr;
        scan_at_ = 0;
      }
    }
    const auto now = SDL_GetTicks();
    if (now >= scan_at_) {
      scan_at_ = now + 400;
      int count = 0;
      auto* ids = SDL_GetGamepads(&count);
      for (int j = 0; j < count && active(); ++j) {
        if (device_ && ids[j] != device_) continue;
        const char* name = SDL_GetGamepadNameForID(ids[j]);
        if (name && std::string_view(name).starts_with("Farlink Gamepad ")) continue;
        if (std::any_of(slots_.begin(), slots_.end(), [&](auto* pad) {
              return pad && SDL_GetGamepadID(pad) == ids[j];
            })) continue;
        auto empty = std::find(slots_.begin(), slots_.end(), nullptr);
        if (empty == slots_.end()) break;
        *empty = SDL_OpenGamepad(ids[j]);
      }
      SDL_free(ids);
    }
    snapshot = {};
    for (unsigned i = 0; i < kSlots; ++i) {
      if (!slots_[i]) continue;
      snapshot.attached |= 1u << i;
      snapshot.states[i] = Sample(slots_[i]);
    }
    return true;
  }
};
}  // namespace crossdesk::pad

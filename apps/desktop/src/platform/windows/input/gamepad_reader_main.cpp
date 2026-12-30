// SPDX-License-Identifier: GPL-3.0-only
#include "gamepad_ipc.h"
#include "features/input/gamepad_reader.h"
#include <SDL3/SDL_hints.h>

int main(int argc, char** argv) {
  // This windowless process only polls when the focused controller asks.
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  return crossdesk::pad::RunGamepadReader<crossdesk::pad::Reader>(argc, argv);
}

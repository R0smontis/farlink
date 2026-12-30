// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <gamepad_wire.h>
#include <type_traits>

namespace crossdesk::pad {
// Local hardware state only. Session tickets, transport and sequence numbers
// never leave the controller process.
struct Snapshot {
  std::array<State, kSlots> states{};
  uint32_t attached = 0;
};
static_assert(std::is_trivially_copyable_v<Snapshot>);
}  // namespace crossdesk::pad

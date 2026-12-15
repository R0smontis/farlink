#pragma once

#include <cstdint>

namespace crossdesk {
enum class UnattendedProcessAction { keep, start, stop };

// Flutter owns signaling while its GUI holds the machine profile. The legacy
// managed frontend needs the SYSTEM host even while the frontend is open.
inline bool ShouldRunMachineHost(bool enabled, bool gui_present, bool gui_claims_signaling) {
  return gui_present ? !gui_claims_signaling : enabled;
}

// A console at the sign-in screen is a valid target. A lock/unlock event
// alone must not interrupt an existing connection.
inline UnattendedProcessAction UnattendedAction(bool enabled,
                                                uint32_t console_session,
                                                bool running,
                                                uint32_t process_session) {
  constexpr uint32_t unavailable = 0xFFFFFFFFu;
  const bool target =
      enabled && console_session != unavailable && console_session != 0;
  if (running)
    return target && process_session == console_session
               ? UnattendedProcessAction::keep
               : UnattendedProcessAction::stop;
  return target ? UnattendedProcessAction::start
                : UnattendedProcessAction::keep;
}
}  // namespace crossdesk

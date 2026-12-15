#pragma once

#include <remote_action.h>

#include <optional>
#include <string>

namespace crossdesk {

// Service actions must arrive as commands from the controller. A managed
// frontend may also see a forwarded copy of its host's command.
inline bool AllowServiceCommand(bool viewer, bool reliable_control,
                                bool forwarded_to_frontend) {
  return !viewer && reliable_control && !forwarded_to_frontend;
}

// A refused power action must not fall through to another system shortcut.
template <typename Shutdown, typename Reboot>
std::optional<bool> ApplyPowerCommand(ServiceCommandFlag flag,
                                     Shutdown shutdown, Reboot reboot,
                                     std::string* error) {
  switch (flag) {
    case ServiceCommandFlag::shutdown: return shutdown(error);
    case ServiceCommandFlag::reboot: return reboot(error);
    default: return std::nullopt;
  }
}

}  // namespace crossdesk

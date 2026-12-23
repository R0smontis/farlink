#pragma once
#include <trackpad_contacts.h>

#include <string>

namespace crossdesk::trackpad {
Backend AvailableBackend();
// Only after controller admission. A different session cannot update or lift
// the current gesture, including a new admission with the same peer name.
bool Apply(const std::string& remote, uint64_t ticket, const Frame& frame);
void Release(const std::string& remote);
}  // namespace crossdesk::trackpad

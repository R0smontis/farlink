#pragma once

namespace crossdesk {

// A stale service-status snapshot must not override the actual desktop and
// foreground integrity sample. The pipe itself reports startup or availability.
inline bool PreferUserDesktopInput(bool user_desktop_active,
                                   bool consent_ui_visible,
                                   bool foreground_higher) {
  return user_desktop_active && !consent_ui_visible && !foreground_higher;
}

struct DesktopInputResult {
  bool delivered = false;
  // True only when the path explicitly refused the input before injection.
  // A pipe timeout can follow a successful click or key. Never replay it.
  bool not_injected = false;
  bool retry_with_service = false;
};

inline DesktopInputResult UserDesktopResult(bool delivered,
                                            bool zero_insertions,
                                            bool desktop_changed) {
  return {delivered, zero_insertions || desktop_changed, zero_insertions};
}

template <typename ProbeUserDesktop, typename SendUser, typename SendSecure>
bool DispatchDesktopInput(ProbeUserDesktop probe_user, SendUser send_user,
                          SendSecure send_secure) {
  const bool user = probe_user();
  const auto result = user ? send_user() : send_secure();
  if (result.delivered) return true;
  if (!result.not_injected) return false;
  if (user && result.retry_with_service) return send_secure().delivered;
  const bool current_user = probe_user();
  if (current_user == user) return false;
  // A switch between probing and dispatching is retried synchronously once.
  return (current_user ? send_user() : send_secure()).delivered;
}

}  // namespace crossdesk

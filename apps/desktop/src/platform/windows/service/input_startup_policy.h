#pragma once

#include <cstdint>
#include <string_view>

namespace crossdesk::input_startup {

enum class Action { run_normally, bootstrap_service, offer_session_elevation };

inline bool SkipPrompt(std::string_view argument) {
  return argument == "--no-auto-elevate" || argument == "--elevated-relaunch" ||
         argument == "--bootstrap-service" || argument == "--windows-daemon";
}

// Store the timestamp before ShellExecute, so a crash while the consent dialog
// is open cannot produce a stream of new prompts. Ignore a backwards clock.
inline bool RecentlyPrompted(uint64_t now, uint64_t last) {
  constexpr uint64_t ten_minutes = 10ULL * 60 * 10000000;  // FILETIME units
  return last != 0 && now >= last && now - last < ten_minutes;
}

template <typename CheckService, typename IsProtectedInstall>
Action Decide(bool administrator, bool suppressed, CheckService service_ready,
              IsProtectedInstall protected_install) {
  if (administrator || suppressed || service_ready()) return Action::run_normally;
  // A portable copy can offer an interactive, one-session relaunch. It must
  // never register its own binaries as a persistent machine service.
  return protected_install() ? Action::bootstrap_service
                             : Action::offer_session_elevation;
}

}  // namespace crossdesk::input_startup

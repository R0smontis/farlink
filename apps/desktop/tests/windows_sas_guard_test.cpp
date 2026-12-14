#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "interactive_state.h"
#ifdef _WIN32
#include "interactive_desktop.h"
#endif

namespace {

std::filesystem::path FindRepoRoot() {
  std::filesystem::path current = std::filesystem::current_path();
  while (!current.empty()) {
    if (std::filesystem::exists(current / "xmake.lua") &&
        std::filesystem::exists(current /
                                "apps/desktop/src/platform/windows/service/service_host.cpp")) {
      return current;
    }
    current = current.parent_path();
  }
  return {};
}

std::string ReadFile(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return {};
  }

  std::ostringstream stream;
  stream << file.rdbuf();
  return stream.str();
}

bool ExpectContains(const char *name, const std::string &value,
                    const std::string &expected) {
  if (value.find(expected) != std::string::npos) {
    return true;
  }

  std::cerr << name << " missing expected text: " << expected << "\n";
  return false;
}


bool ExpectTrue(const char *name, bool value) {
  if (value) {
    return true;
  }

  std::cerr << name << " expected true\n";
  return false;
}

}  // namespace

int main() {
  const std::filesystem::path repo_root = FindRepoRoot();
  if (repo_root.empty()) {
    std::cerr << "failed to locate repository root\n";
    return 1;
  }

  const std::string runtime_state_h =
      ReadFile(repo_root / "apps/desktop/src/gui/runtime/runtime_state.h");
  const std::string service_host =
      ReadFile(repo_root / "apps/desktop/src/platform/windows/service/service_host.cpp");
  const std::string service_host_h =
      ReadFile(repo_root / "apps/desktop/src/platform/windows/service/service_host.h");
  const std::string session_helper =
      ReadFile(repo_root / "apps/desktop/src/platform/windows/service/session_helper_main.cpp");

  bool ok = true;
  ok &= ExpectTrue(
      "secure desktop input routing",
      crossdesk::IsSecureDesktopInteractionRequired("secure-desktop"));
  ok &= ExpectContains("runtime_state.h", runtime_state_h,
                       "optimistic_windows_secure_desktop_until_tick_");
  ok &= ExpectContains("service_host.h", service_host_h,
                       "sas_secure_desktop_until_tick_");
  ok &= ExpectContains("service_host.h", service_host_h,
                       "sas_secure_desktop_seen_");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "kSasSecureDesktopGraceMs");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "IsSasSecureDesktopGraceActiveLocked()");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "UpdateSasSecureDesktopGraceLocked("
                       "session_helper_report_interactive_stage_)");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "sas_secure_desktop_seen_ = true");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "sas_secure_desktop_until_tick_ = 0");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "sas_secure_desktop_until_tick_ =");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "now + kSasSecureDesktopGraceMs");
  ok &= ExpectContains("service_host.cpp", service_host,
                       "\\\"sas_secure_desktop_grace_active\\\"");
  ok &=
      ExpectContains("service_host.cpp", service_host,
                     "raw_interactive_stage = ResolveInteractiveStageLocked()");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "kSessionHelperStatePollMs = 1000");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "EVENT_SYSTEM_DESKTOPSWITCH");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "SetWinEventHook(");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "MsgWaitForMultipleObjects");
  ok &= ExpectContains("session_helper_main.cpp", session_helper,
                       "WaitForSessionHelperStateChange(stop_event, "
                       "desktop_switch_event)");
  ok &= ExpectTrue("an active secure desktop prevents premature unlock",
      !crossdesk::ShouldNormalizeUnlockToUserDesktop(
          true, "lock-screen", false, false, true, false, false, false, "session-unlock"));
  ok &= ExpectTrue("a stale lock-screen sample can clear after unlock",
      crossdesk::ShouldNormalizeUnlockToUserDesktop(
          true, "lock-screen", false, false, false, false, false, false, "session-unlock"));
#ifdef _WIN32
  ok &= ExpectTrue("access denied while probing the input desktop requires the relay",
      crossdesk::IsSecureInputDesktop(false, "", ERROR_ACCESS_DENIED));
  ok &= ExpectTrue("an unrelated probe failure does not imply a secure desktop",
      !crossdesk::IsSecureInputDesktop(false, "", ERROR_INVALID_HANDLE));
  ok &= ExpectTrue("Winlogon is secure even without a lock notification",
      crossdesk::IsSecureInputDesktop(true, "Winlogon", ERROR_SUCCESS));
  ok &= ExpectTrue("ordinary desktop names are case insensitive",
      !crossdesk::IsSecureInputDesktop(true, "DEFAULT", ERROR_SUCCESS));
#endif
  return ok ? 0 : 1;
}

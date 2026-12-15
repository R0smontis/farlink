#include <iostream>

#include "platform/windows/service/input_routing.h"
#include "platform/windows/service/input_startup_policy.h"
#include "platform/windows/service/remote_service_command.h"
#include "platform/windows/service/unattended_policy.h"

int main() {
  using namespace crossdesk;
  using namespace crossdesk::input_startup;
  int failures = 0;
  const auto check = [&](bool condition, const char* message) {
    if (!condition) { ++failures; std::cerr << message << '\n'; }
  };
  int probes = 0;
  int validations = 0;
  const auto ready = [&] { ++probes; return true; };
  const auto missing = [&] { ++probes; return false; };
  const auto trusted = [&] { ++validations; return true; };
  const auto portable = [&] { ++validations; return false; };
  check(Decide(true, false, missing, trusted) == Action::run_normally && !probes,
        "an administrator launch needs no service operation");
  check(Decide(false, SkipPrompt("--elevated-relaunch"), missing, trusted) ==
             Action::run_normally && !probes, "a filtered relaunch cannot loop");
  check(Decide(false, SkipPrompt("--no-auto-elevate"), missing, trusted) ==
             Action::run_normally && !probes, "the explicit opt-out skips elevation");
  check(Decide(false, SkipPrompt("--windows-daemon"), missing, trusted) ==
             Action::run_normally && !probes, "the crash watcher cannot prompt");
  check(Decide(false, false, ready, portable) == Action::run_normally &&
             probes == 1 && !validations, "a working relay must skip bootstrap");
  check(Decide(false, false, missing, trusted) == Action::bootstrap_service,
        "a protected installation can repair a missing service");
  check(Decide(false, false, missing, portable) == Action::offer_session_elevation,
        "a portable launch can only offer one-session elevation, never register a service");
  check(Decide(false, SkipPrompt("--bootstrap-service"), missing, trusted) ==
             Action::run_normally, "a bootstrap command must not recursively elevate");
  constexpr uint64_t now = 20000000000ULL;
  check(Decide(false, RecentlyPrompted(now, now - 10000000), missing, portable) ==
             Action::run_normally, "a crash after cancellation cannot immediately re-prompt");
  check(!RecentlyPrompted(now, 0) && !RecentlyPrompted(now, now + 1) &&
        !RecentlyPrompted(now, now - 6000000000ULL),
        "expired, absent or future cooldowns must not suppress future launches");

  const auto host_action = [](bool enabled, bool gui, bool direct, bool running) {
    return UnattendedAction(ShouldRunMachineHost(enabled, gui, direct), 1, running, 1);
  };
  check(host_action(true, false, false, false) == UnattendedProcessAction::start &&
        host_action(true, true, true, true) == UnattendedProcessAction::stop &&
        host_action(true, true, true, false) == UnattendedProcessAction::keep,
        "the pre-login host yields its connection while Flutter owns signaling");
  check(host_action(true, true, false, true) == UnattendedProcessAction::keep &&
        host_action(false, false, false, false) == UnattendedProcessAction::keep,
        "managed frontends retain their host and disabled boot stays offline");

  // No foreground switch precedes the first click. The hit-tested child and
  // its top-level window may each belong to a different process.
  constexpr InputIntegrity medium{0x2000, 0}, high{0x3000, 0};
  const auto route = [&](InputIntegrity foreground, InputIntegrity target,
                         InputIntegrity root) {
    const InputIntegrity levels[] = {medium, foreground, target, root};
    int user_clicks = 0;
    int relayed_clicks = 0;
    const bool delivered = DispatchDesktopInput([&] {
      return PreferUserDesktopInput(true, false, MouseWindowsNeedElevatedInput(
          1, 2, [](int window) { return window == 2 ? 3 : 0; },
          [&](int window) { return IntegrityNeedsElevatedInput(levels[window], medium); }));
    }, [&] { ++user_clicks; return DesktopInputResult{true}; },
       [&] { ++relayed_clicks; return DesktopInputResult{true}; });
    return delivered && !user_clicks && relayed_clicks == 1;
  };
  check(route(medium, high, medium), "first click on an elevated target must use the relay");
  check(route(medium, medium, high), "an elevated root must protect a lower-integrity child");
  check(route(high, medium, medium), "an elevated foreground still requires the relay");
  check(route(medium, {0, 5}, medium), "ERROR_ACCESS_DENIED on target must use the relay");
  check(!route(medium, {0, 87}, medium), "a vanished target is not evidence of elevation");
  check(!route(medium, medium, medium), "ordinary clicks must stay on the local route");

  check(AllowServiceCommand(false, true, false) &&
        !AllowServiceCommand(true, true, false) &&
        !AllowServiceCommand(false, false, false) &&
        !AllowServiceCommand(false, true, true),
        "only incoming reliable control may request a local service action");
  int shutdowns = 0, reboots = 0;
  const auto shutdown = [&](std::string*) { ++shutdowns; return true; };
  const auto reboot = [&](std::string* error) {
    ++reboots;
    *error = "permission denied";
    return false;
  };
  std::string reason;
  check(ApplyPowerCommand(ServiceCommandFlag::shutdown, shutdown, reboot, &reason) == true &&
        shutdowns == 1 && !reboots, "shutdown dispatches exactly one shutdown");
  check(ApplyPowerCommand(ServiceCommandFlag::reboot, shutdown, reboot, &reason) == false &&
        reason == "permission denied" && reboots == 1 && shutdowns == 1,
        "a rejected reboot reports the platform error and cannot fall back to shutdown");
  check(!ApplyPowerCommand(ServiceCommandFlag::lock_workstation, shutdown, reboot, &reason) &&
        !ApplyPowerCommand(ServiceCommandFlag::send_sas, shutdown, reboot, &reason) &&
        !ApplyPowerCommand(static_cast<ServiceCommandFlag>(255), shutdown, reboot, &reason) &&
        shutdowns == 1 && reboots == 1, "other service commands never trigger power actions");

  int local = 0, service = 0;
  const auto send_local = [&] { ++local; return DesktopInputResult{true}; };
  const auto send_service = [&] { ++service; return DesktopInputResult{true}; };
  check(DispatchDesktopInput([] { return PreferUserDesktopInput(true, false, true); },
                             send_local, send_service) && !local && service == 1,
        "a higher-integrity target uses the relay even before status polling");
  check(!PreferUserDesktopInput(true, true, false) &&
        !PreferUserDesktopInput(false, false, false),
        "consent and locked desktops are never sent through the user injector");
  const auto normal = [] { return PreferUserDesktopInput(true, false, false); };
  check(DispatchDesktopInput(normal, send_local, send_service) && local == 1 && service == 1,
        "ordinary input avoids IPC");
  check(DispatchDesktopInput(normal, [] { return UserDesktopResult(false, true, false); },
                             send_service) && service == 2,
        "an unclassified zero SendInput return permits one relay attempt");
  check(!DispatchDesktopInput(normal, [] { return UserDesktopResult(false, false, false); },
                              send_service) && service == 2,
        "a partial commit must never reach the relay");
  int samples = 0;
  check(DispatchDesktopInput([&] { return samples++ == 0; },
                            [] { return UserDesktopResult(false, false, true); },
                            send_service) && service == 3,
        "a desktop switch before injection retries once through the relay");
  check(!DispatchDesktopInput(normal, [] { return UserDesktopResult(false, false, true); },
                              send_service) && service == 3,
        "a preflight failure on an unchanged desktop is not a zero SendInput result");
  bool on_user = false;
  check(!DispatchDesktopInput([&] { return on_user; }, send_local, [&] {
          on_user = true; return DesktopInputResult{};
        }) && local == 1, "a lost service reply must never replay through the GUI");
  on_user = false;
  check(DispatchDesktopInput([&] { return on_user; }, send_local, [&] {
          on_user = true; return DesktopInputResult{false, true};
        }) && local == 2, "a confirmed pre-injection refusal can follow a desktop switch");
  return failures ? 1 : 0;
}

#include <iostream>

#include "platform/windows/service/input_routing.h"
#include "platform/windows/service/input_startup_policy.h"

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

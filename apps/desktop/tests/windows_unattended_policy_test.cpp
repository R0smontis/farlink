#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

#include "platform/windows/service/unattended_policy.h"
#include "platform/windows/virtual_display/display_readiness_poll.h"
#include "platform/windows/virtual_display/usbmmidd_policy.h"

namespace {

constexpr uint64_t kNever = std::numeric_limits<uint64_t>::max();

struct ReadinessResult {
  bool ready;
  std::vector<uint64_t> probes;
};

ReadinessResult SimulateDisplayReadiness(uint64_t ready_at, uint32_t timeout,
                                         uint64_t cancel_at = kNever,
                                         uint64_t first_probe_cost = 0) {
  uint64_t time = 0;
  ReadinessResult result;
  result.ready = crossdesk::WaitForDisplayReadiness(
      timeout,
      [&] {
        result.probes.push_back(time);
        const bool ready = time >= ready_at;
        if (result.probes.size() == 1) time += first_probe_cost;
        return ready;
      },
      [&] { return time >= cancel_at; }, [&] { return time; },
      [&](uint32_t delay) { time += delay; });
  return result;
}

}  // namespace

int main() {
  using crossdesk::UnattendedAction;
  using Action = crossdesk::UnattendedProcessAction;
  const auto expect = [](bool value, const char* message) {
    if (!value) {
      std::cerr << message << '\n';
      std::exit(1);
    }
  };
  constexpr uint32_t none = 0xFFFFFFFFu;
  expect(UnattendedAction(false, 1, false, none) == Action::keep,
         "fresh installs must not start a network host");
  expect(UnattendedAction(true, none, false, none) == Action::keep,
         "boot before a console exists must wait");
  expect(UnattendedAction(true, 0, false, none) == Action::keep,
         "never capture service session zero");
  expect(UnattendedAction(true, 1, false, none) == Action::start,
         "a pre-login console must start the host");
  expect(UnattendedAction(true, 1, true, 1) == Action::keep,
         "login, lock and GUI exit must retain the same host");
  expect(UnattendedAction(true, 2, true, 1) == Action::stop,
         "user switching must stop capture in the old console first");
  expect(UnattendedAction(true, 2, false, none) == Action::start,
         "a replacement console must start after the old host exits");
  expect(UnattendedAction(true, none, true, 2) == Action::stop,
         "a detached console must not keep sending frames");
  expect(UnattendedAction(false, 2, true, 2) == Action::stop,
         "disabling unattended mode must stop its host");
  expect(UnattendedAction(true, 2, false, 2) == Action::start,
         "a crashed host must restart even if its session is unchanged");
  using crossdesk::ResolveVirtualDisplayModeForApply;
  using crossdesk::VirtualDisplayMode;
  const auto immediately_ready = SimulateDisplayReadiness(0, 0);
  expect(immediately_ready.ready &&
             immediately_ready.probes == std::vector<uint64_t>{0},
         "probe immediately even with no remaining wait budget");
  const auto early_attach = SimulateDisplayReadiness(26, 10000);
  expect(early_attach.ready &&
             early_attach.probes == std::vector<uint64_t>{0, 25, 50},
         "detect a quickly attached target before the old 250ms poll");
  const auto slow_attach = SimulateDisplayReadiness(751, 10000);
  expect(slow_attach.ready && slow_attach.probes ==
             std::vector<uint64_t>{0, 25, 50, 100, 150, 250, 500, 750, 1000},
         "limit fast polling to the first 250ms");
  const auto slow_first_probe = SimulateDisplayReadiness(120, 1000, kNever, 93);
  expect(slow_first_probe.ready && slow_first_probe.probes ==
             std::vector<uint64_t>{0, 100, 150},
         "skip fast polling offsets already spent doing probe work");
  const auto short_timeout = SimulateDisplayReadiness(kNever, 77);
  expect(!short_timeout.ready && short_timeout.probes ==
             std::vector<uint64_t>{0, 25, 50, 77},
         "do not oversleep a deadline between scheduled probes");
  const auto timeout = SimulateDisplayReadiness(kNever, 610);
  expect(!timeout.ready && timeout.probes ==
             std::vector<uint64_t>{0, 25, 50, 100, 150, 250, 500, 610},
         "end a prolonged unsuccessful probe at the deadline");
  const auto cancelled = SimulateDisplayReadiness(kNever, 5000, 46);
  expect(!cancelled.ready &&
             cancelled.probes == std::vector<uint64_t>{0, 25, 50},
         "stop waiting when capture has been cancelled");

  VirtualDisplayMode chosen{};
  constexpr VirtualDisplayMode full_hd{1920, 1080};
  constexpr VirtualDisplayMode quad_hd{2560, 1440};
  constexpr VirtualDisplayMode hd{1280, 720};
  unsigned enumerations = 0;
  const auto enumerate_modes = [&] {
    ++enumerations;
    return std::vector<VirtualDisplayMode>{hd, full_hd, quad_hd};
  };
  expect(ResolveVirtualDisplayModeForApply(full_hd, full_hd, 32,
                                             enumerate_modes, &chosen) &&
             chosen == full_hd && enumerations == 0,
         "exact active 32-bpp mode must not enumerate the supported list");
  expect(ResolveVirtualDisplayModeForApply(full_hd, full_hd, 24,
                                             enumerate_modes, &chosen) &&
             chosen == full_hd && enumerations == 1,
         "unexpected color depth must still enumerate valid modes");
  expect(ResolveVirtualDisplayModeForApply(quad_hd, {}, 0,
                                             enumerate_modes, &chosen) &&
             chosen == quad_hd && enumerations == 2,
         "failed current-mode queries must still honor an exact request");
  expect(ResolveVirtualDisplayModeForApply({2250, 1300}, hd, 32,
                                             enumerate_modes, &chosen) &&
             chosen == full_hd && enumerations == 3,
         "mismatched requests must still select the largest fitting mode");
  expect(ResolveVirtualDisplayModeForApply({500, 300}, quad_hd, 32,
                                             enumerate_modes, &chosen) &&
             chosen == hd && enumerations == 4,
         "when no mode fits, still choose the smallest supported mode");
  expect(!ResolveVirtualDisplayModeForApply(
             full_hd, hd, 32, [] { return std::vector<VirtualDisplayMode>{}; },
             &chosen),
         "reported failure if the driver provides no suitable mode");
  std::cout << "Unattended lifecycle and virtual-display readiness checks passed\n";
}

#include "super_screen_policy.h"

#include <cassert>
#include <vector>

using crossdesk::super_screen_policy::Event;
using crossdesk::super_screen_policy::Mode;
using crossdesk::super_screen_policy::RecoveryRecord;
using crossdesk::super_screen_policy::State;

int main() {
  Mode selected;
  assert(crossdesk::super_screen_policy::ChooseMode(
      {{1920, 1080, 60}, {1920, 1080, 120}, {2560, 1440, 144}},
      {1920, 1080, 144}, &selected));
  assert((selected == Mode{1920, 1080, 120}));
  assert(crossdesk::super_screen_policy::ChooseMode(
      {{2560, 1440, 60}, {1920, 1080, 144}, {3840, 2160, 60}},
      {2560, 1600, 120}, &selected));
  assert((selected == Mode{2560, 1440, 60}));
  assert(!crossdesk::super_screen_policy::ChooseMode({}, {1920, 1080, 60}, &selected));

  State state = State::idle;
  assert(crossdesk::super_screen_policy::Transition(state, Event::enable));
  assert(!crossdesk::super_screen_policy::Transition(state, Event::topology_applied));
  assert(crossdesk::super_screen_policy::Transition(state, Event::virtual_ready));
  assert(crossdesk::super_screen_policy::Transition(state, Event::virtual_configured));
  assert(crossdesk::super_screen_policy::Transition(state, Event::capture_ready));
  assert(crossdesk::super_screen_policy::Transition(state, Event::topology_applied));
  assert(state == State::active);
  assert(crossdesk::super_screen_policy::Transition(state, Event::failure));
  assert(state == State::restoring);
  assert(!crossdesk::super_screen_policy::Transition(state, Event::release_complete));
  assert(crossdesk::super_screen_policy::Transition(state, Event::topology_restored));
  assert(crossdesk::super_screen_policy::Transition(state, Event::release_complete));
  assert(state == State::idle);

  RecoveryRecord recovery;
  recovery.driver = "usbmmidd";
  recovery.driver_id = "DISPLAY4";
  recovery.display_device = "\\\\.\\DISPLAY4";
  recovery.paths_hex = "01abcdef";
  recovery.modes_hex = "03abcdef";
  recovery.path_count = 1;
  recovery.mode_count = 1;
  recovery.applied = {3024, 1964, 120};
  recovery.virtual_device_owned = true;
  RecoveryRecord decoded;
  const auto serialized = recovery.ToJson();
  assert(RecoveryRecord::FromJson(serialized, &decoded));
  assert(decoded.driver == recovery.driver && decoded.driver_id == recovery.driver_id);
  assert(decoded.paths_hex == recovery.paths_hex && decoded.modes_hex == recovery.modes_hex);
  assert(decoded.applied == recovery.applied && decoded.virtual_device_owned);
  auto corrupt = serialized;
  corrupt["paths"] = "zz";
  assert(!RecoveryRecord::FromJson(corrupt, &decoded));
}

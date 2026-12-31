#ifdef NDEBUG
#undef NDEBUG
#endif
#include "super_screen_policy.h"
#include "platform/windows/screen_capturer/display_refresh.h"
#include <remote_action.h>

#include <cassert>
#include <vector>

using crossdesk::super_screen_policy::Event;
using crossdesk::super_screen_policy::Mode;
using crossdesk::super_screen_policy::RecoveryRecord;
using crossdesk::super_screen_policy::State;

namespace {

void TestLiveTimingSelection() {
  std::vector<int> rates{0, 1, 120, 30, 90, 60, 119, 60, 144};
  crossdesk::RankSessionRates(rates, 120);
  assert((rates == std::vector<int>{119, 144, 90, 60, 30}));
  assert(crossdesk::MatchesSessionRate(119, 120));
  assert(!crossdesk::MatchesSessionRate(30, 120));
  assert(crossdesk::MatchesSessionRate(30, 30));
  using namespace crossdesk::super_screen_policy;
  assert(ValidSessionTiming({3200, 1440, 120}));
  assert(ValidSessionTiming({3200, 2136, 144}));
  assert(!ValidSessionTiming({2560, 1599, 120}));
  assert(!ValidSessionTiming({0, 0, 60}));
  assert(!ValidSessionTiming({32768, 32768, 1}));
  const std::vector<Mode> advertised{{3024, 1964, 60}, {3024, 1964, 144},
                                     {1920, 1080, 144}, {3024, 1964, 120}};
  Mode selected;
  for (const int hz : {120, 144, 60}) {
    const Mode requested{3024, 1964, hz};
    assert(SupportsMode(advertised, requested));
    assert(ChooseMode(advertised, requested, &selected) && selected == requested);
  }
  // A single-timing target needs replacing even when only Hz changed.
  assert(!SupportsMode({{3024, 1964, 60}}, {3024, 1964, 120}));
  assert(!SupportsMode(advertised, {2560, 1600, 120}));
  std::string xml = "<vdd_settings><global><g_refresh_rate>120</g_refresh_rate>"
                    "<g_refresh_rate>144</g_refresh_rate></global><resolutions>"
                    "<resolution><width>1920</width><height>1080</height>"
                    "<refresh_rate>60</refresh_rate></resolution></resolutions></vdd_settings>";
  assert(RegisterMttVddMode({3024, 1964, 165}, &xml));
  assert(xml.find("<resolutions><resolution><width>3024</width><height>1964</height>"
                  "<refresh_rate>165</refresh_rate></resolution>") != std::string::npos);
  assert(xml.find("<g_refresh_rate>120</g_refresh_rate>") != std::string::npos);
  assert(xml.find("<g_refresh_rate>144</g_refresh_rate>") != std::string::npos);
  assert(xml.find("<width>1920</width>") != std::string::npos);
  std::string multi = "<global><g_refresh_rate>120</g_refresh_rate></global><resolutions></resolutions>";
  assert(RegisterMttVddMode({3030, 1440, 120}, &multi,
                           {{3200, 2136, 60}, {3200, 2136, 60}, {}, {3030, 1440, 120}}));
  assert(multi.find("<width>3030") < multi.find("<width>3200"));
  assert(multi.find("<width>3200") == multi.rfind("<width>3200"));
  assert(multi.find("<width>3030") == multi.rfind("<width>3030"));
  assert(multi.find("<width>0") == std::string::npos);
  assert(multi.find("<g_refresh_rate>120") == multi.rfind("<g_refresh_rate>120"));
  assert(!RegisterMttVddMode({3024, 1964, 0}, &xml));
}

void TestProvisioningFailure() {
  using namespace crossdesk::super_screen_policy;
  const auto denied = RequiresElevation("super_screen_elevation_required");
  assert(std::string(ProvisioningFailure("helper_job_timeout", denied)) ==
         "super_screen_elevation_required");
  assert(std::string(ProvisioningFailure("usbmmidd_installer_launch_failed:740", false)) ==
         "super_screen_elevation_required");
  assert(std::string(ProvisioningFailure("helper_job_timeout", false)) ==
         "super_screen_virtual_display_failed");
}

void TestDisconnectOwnership() {
  crossdesk::super_screen_policy::Owner owner;
  assert(owner.Claim("first"));
  assert(!owner.Detach("first"));  // No opt-in: restore on disconnect.
  assert(!owner.SetKeep("other", true));
  assert(owner.SetKeep("first", true));
  assert(!owner.Claim("other") && !owner.Detach("other"));
  assert(owner.Detach("first") && owner.id.empty());
  assert(!owner.SetKeep("first", true));
  assert(owner.Claim("second") && !owner.keep_on_disconnect);
  assert(owner.SetKeep("second", true) && owner.SetKeep("second", false));
  assert(!owner.Detach("second"));
}

void TestDisconnectWire() {
  using namespace crossdesk;
  RemoteAction request{}, decoded{};
  request.type = ControlType::super_screen;
  auto& command = request.super_screen;
  command.request_id = 7;
  command.enabled = true;
  command.width = 3024;
  command.height = 1964;
  command.fps = 120;
  const auto legacy = request.to_json();
  command.keep_on_disconnect = true;
  command.fps = 165;
  assert(decoded.from_json(request.to_json()));
  assert(decoded.super_screen.keep_on_disconnect && decoded.super_screen.fps == 165);
  assert(decoded.from_json(legacy) && !decoded.super_screen.keep_on_disconnect);
  auto malformed = nlohmann::json::parse(request.to_json());
  malformed["super_screen"]["refresh_hz"] = 120;
  assert(!decoded.from_json(malformed.dump()));
  malformed = nlohmann::json::parse(legacy);
  malformed["super_screen"]["keep_on_disconnect"] = "true";
  assert(!decoded.from_json(malformed.dump()));
  command.fps = 1001;
  assert(request.to_json().empty());

  request.type = ControlType::super_screen_disconnect;
  assert(decoded.from_json(request.to_json()) && decoded.super_screen.keep_on_disconnect);
  assert(!decoded.super_screen.enabled && !decoded.super_screen.width);
  request.type = ControlType::super_screen_disconnect_status;
  command.accepted = true;
  assert(decoded.from_json(request.to_json()) && decoded.super_screen.request_id == 7 &&
         decoded.super_screen.accepted && decoded.super_screen.keep_on_disconnect);
  malformed = nlohmann::json::parse(request.to_json());
  malformed["super_screen"].erase("keep_on_disconnect");
  assert(!decoded.from_json(malformed.dump()));

  request.type = ControlType::super_screen_status;
  command.request_id = 0;
  command.driver = "mttvdd";
  command.applied_width = command.width;
  command.applied_height = command.height;
  command.fps = command.applied_fps = 144;
  command.keep_on_disconnect = false;
  assert(decoded.from_json(request.to_json()) && decoded.super_screen.enabled &&
         decoded.super_screen.accepted && decoded.super_screen.applied_fps == 144 &&
         decoded.super_screen.request_id == 0);
  malformed = nlohmann::json::parse(legacy);
  malformed["super_screen"]["request_id"] = 0;
  assert(!decoded.from_json(malformed.dump()));
}

}  // namespace

int main() {
  TestLiveTimingSelection();
  TestProvisioningFailure();
  TestDisconnectOwnership();
  TestDisconnectWire();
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
  assert(!crossdesk::super_screen_policy::Transition(state, Event::virtual_only_frame));
  assert(crossdesk::super_screen_policy::Transition(state, Event::topology_applied));
  assert(state == State::verifying_virtual_only);
  assert(!crossdesk::super_screen_policy::Transition(state, Event::capture_ready));
  auto timed_out = state;
  assert(crossdesk::super_screen_policy::Transition(timed_out, Event::failure));
  assert(timed_out == State::restoring);
  assert(crossdesk::super_screen_policy::Transition(state, Event::virtual_only_frame));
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

  recovery.driver = "sudovda";
  recovery.driver_id = "{B6443B20-0E8F-4EAB-B965-257011DC7710}";
  recovery.previous_driver_id = "{7483EA42-652A-400F-AAA0-56C6E4A48ABC}";
  auto handoff = recovery.ToJson();
  assert(RecoveryRecord::FromJson(handoff, &decoded));
  assert(decoded.driver_id == recovery.driver_id &&
         decoded.previous_driver_id == recovery.previous_driver_id);
  handoff.erase("previous_driver_id");
  assert(RecoveryRecord::FromJson(handoff, &decoded) && decoded.previous_driver_id.empty());
}

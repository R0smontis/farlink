// SPDX-License-Identifier: GPL-3.0-only
#include "display_sources_snapshot.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace {
using namespace crossdesk;
using namespace std::chrono_literals;

void Check(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
  }
}

void CheckSwitch() {
  DisplayResolutionState state;
  std::vector<DisplayResolutionInfo> screens{
      {0, "internal", {1920, 1080}, {}, false, true},
      {1, "virtual", {1920, 1080}, {}, true, true}};
  state.ReplaceDisplays(screens);
  const auto start = state.topology_changed_at + 1ms;
  const auto first = state.BeginSource(1, "virtual", start);
  const auto second = state.BeginSource(1, "virtual", start + 1ms);
  Check(first && second && first != second, "repeated switch must not share its receipt");
  DisplayResolutionChange reply{1, "virtual", {}, first, true};
  state.AcknowledgeSource(reply, start + 2ms);
  Check(!state.ObserveSource(1, start + 2ms, start + 3ms) && state.selecting,
        "late receipt of superseded request confirmed the new request");
  reply.request_id = second;
  reply.display_key = "replacement";
  state.AcknowledgeSource(reply, start + 3ms);
  Check(!state.ObserveSource(1, start + 2ms, start + 3ms) && state.selecting,
        "wrong native identity confirmed the request");
  reply.display_key = "virtual";
  state.AcknowledgeSource(reply, start + 4ms);
  Check(!state.ObserveSource(0, start + 2ms, start + 5ms) &&
        !state.ObserveSource(1, start, start + 5ms) && state.selecting,
        "old frame or frame from another slot confirmed the request");
  Check(state.ObserveSource(1, start + 2ms, start + 5ms) == 1 && !state.selecting,
        "frame arriving before its reliable ACK could not confirm an accepted switch");

  reply.request_id = state.BeginSource(1, "virtual", start);
  reply.accepted = false;
  state.AcknowledgeSource(reply, start + 1ms);
  Check(!state.ObserveSource(1, start + 2ms, start + 3ms) && !state.selecting &&
        std::string_view(state.source_error) == "display_rejected", "failed host switch looked successful");
  reply.request_id = state.BeginSource(1, "virtual", start);
  reply.accepted = true;
  state.AcknowledgeSource(reply, start + 11s);
  Check(!state.ObserveSource(1, start + 1ms, start + 11s) && !state.selecting &&
        std::string_view(state.source_error) == "display_unconfirmed", "late receipt escaped the deadline");
  reply.request_id = state.BeginSource(1, "virtual", start);
  state.AcknowledgeSource(reply, start + 1ms);
  Check(!state.ObserveSource(std::nullopt, {}, start + 10s) && !state.selecting,
        "host receipt without a video frame must time out");

  state.BeginSource(1, "virtual", start);
  screens[1].display_key = "different";
  const auto topology = state.revision;
  state.ReplaceDisplays(screens);
  screens[1].display_key = "virtual";
  state.ReplaceDisplays(screens);
  Check(state.revision == topology + 2, "same-slot ABA did not retire the old topology");
  Check(!state.selecting && std::string_view(state.source_error) == "display_replaced",
        "a removed source was resurrected after replug");
}

void CheckModesAndOwnership() {
  DisplayResolutionState state;
  std::vector<DisplayResolutionInfo> modes{
      {0, "physical", {1920, 1080}, {{1920, 1080}, {1280, 720}}, false, true, 100, {}},
      {7, "owned", {1920, 1080}, {}, true, true, 100, {100, 200}}};
  state.ReplaceDisplays(modes);
  DisplayResolutionChange scale{7, "owned", {1920, 1080}, 0, false, 200};
  auto wrong_target = scale;
  wrong_target.display_id = 0;
  wrong_target.display_key = "physical";
  Check(!state.Begin(wrong_target, 1), "a readable monitor scale was treated as editable");
  Check(state.Begin(scale, 2), "real density mode was not selectable");
  scale.request_id = state.requested.request_id;
  scale.accepted = true;
  Check(!state.Complete(scale, modes) && state.failed,
        "an acknowledgement without matching effective scale succeeded");
  Check(state.Begin(scale, 3), "density retry was blocked");
  Check(!state.Complete(scale, modes) && state.pending,
        "late acknowledgement completed a newer density request");
  modes[1].scale_percent = 200;
  modes[1].current = {960, 540};
  scale.request_id = state.requested.request_id;
  Check(state.Complete(scale, modes) && !state.failed,
        "HiDPI backing scale was not confirmed with its new logical dimensions");

  const auto now = DisplayResolutionState::Clock::now();
  using Request = DisplayResolutionState::VirtualRequest;
  state.virtual_request = Request{1, true, now, {}};
  state.CompleteVirtual(1, true, true, {}, now + 1ms);
  Check(state.virtual_key.empty() && std::string_view(state.virtual_error) == "virtual_rejected",
        "creation was confirmed without a native identity");
  state.virtual_request = Request{2, true, now, {}};
  state.CompleteVirtual(2, true, true, "owned", now + 1ms);
  Check(state.virtual_key == "owned", "confirmed creation lost its lease key");
  state.virtual_request = Request{3, false, now, "owned"};
  state.CompleteVirtual(3, false, true, "foreign", now + 1ms);
  Check(state.virtual_request && state.virtual_key == "owned",
        "wrong-key response released the session-owned monitor");
  state.CompleteVirtual(3, false, false, "owned", now + 2ms);
  Check(!state.virtual_request && state.virtual_key == "owned",
        "native teardown failure was mistaken for release");
  state.virtual_request = Request{4, false, now, "owned"};
  state.CompleteVirtual(4, false, true, "owned", now + 10s);
  Check(state.virtual_key == "owned" && std::string_view(state.virtual_error) == "virtual_unconfirmed",
        "late release acknowledgement discarded a possibly attached monitor");
  state.virtual_request = Request{5, false, now + 11s, "owned"};
  state.CompleteVirtual(5, false, true, "owned", now + 12s);
  Check(state.virtual_key.empty(), "verified release did not remove ownership");
  DisplayResolutionState reconnected;
  reconnected.virtual_request = Request{6, true, now, {}};
  reconnected.CompleteVirtual(0, true, true, "kept", now + 1ms);
  reconnected.CompleteVirtual(0, true, true, "kept", now + 2ms);
  Check(reconnected.virtual_keys == std::vector<std::string>{"kept"} &&
        reconnected.virtual_request && reconnected.virtual_request->id == 6,
        "restored ownership duplicated a key or completed an unrelated request");
  reconnected.CompleteVirtual(6, true, true, "new", now + 3ms);
  reconnected.virtual_request = Request{7, false, now, "kept"};
  reconnected.CompleteVirtual(7, false, true, "kept", now + 4ms);
  Check(reconnected.virtual_keys == std::vector<std::string>{"new"},
        "releasing a retained monitor removed a different lease");
}

void CheckSnapshot() {
  std::vector<DisplayInfo> displays{{"Panel", 0, 0, 1920, 1080}, {"External", 1920, 0, 3840, 1080}};
  std::vector<DisplayResolutionInfo> modes{
      {0, "p", {1920, 1080}, {}, false, true}, {1, "e", {1920, 1080}, {}, std::nullopt, true}};
  modes[1].modes = {{1280, 720}, {1920, 1080}};
  modes[1].pixel_modes = {{2560, 1440}, {3840, 2160}};
  DisplayResolutionState state;
  state.ReplaceDisplays(modes);
  state.virtual_supported = true;
  state.virtual_limit = 4;
  state.virtual_modes = {{1920, 1080, 60}, {3840, 2160, 120}};
  gui_detail::ReceivedVideoStats stats;
  nlohmann::json row;
  auto project = [&](bool live) {
    core_snapshot::AppendDisplaySources(row, live, displays, state, stats.Get());
  };
  project(true);
  Check(row["can_create_virtual_display"] == true && row["virtual_display_limit"] == 4 &&
        row["virtual_display_modes"] == nlohmann::json(state.virtual_modes),
        "virtual creation sizes did not reach the controller");
  Check(row.at("virtual_screen_active").is_null() && row.at("received_display").is_null(),
        "metadata without decoded video was shown as active");
  stats.Record(1920, 1080, state.topology_changed_at, 1);
  project(true);
  Check(row.at("received_display") == 1 && row.at("virtual_screen_active").is_null() &&
        row.at("display_sources")[1].at("display_key") == "e",
        "unclassified external monitor must remain selectable without claiming physical or virtual");
  Check(row["display_sources"][1]["current_pixels"] == nlohmann::json::array({3840, 2160}) &&
        row["display_sources"][1]["current_mode"] == nlohmann::json::array({1920, 1080}) &&
        !row["display_sources"][0].contains("current_pixels"),
        "backing pixels must not replace the logical display mode");
  displays[0].width = 0;
  project(true);
  Check(row.at("display_sources").size() == 1 && row.at("display_sources")[0].at("display_id") == 1,
        "empty capture slot was advertised or sparse IDs were renumbered");
  displays[0].width = 1920;
  modes[1].is_virtual = true;
  state.ReplaceDisplays(modes);
  stats.Record(1920, 1080, state.topology_changed_at - 1ms, 1);
  project(true);
  Check(row.at("received_display").is_null(), "pre-rebind frame leaked into the new topology");
  stats.Record(1920, 1080, state.topology_changed_at, 1);
  project(true);
  Check(row.at("virtual_screen_active") == true, "decoded virtual output was not reported");
  stats.Record(1920, 1080, state.topology_changed_at, 0);
  project(true);
  Check(row.at("virtual_screen_active") == false, "decoded physical output was not reported");
  project(false);
  Check(row["virtual_display_limit"].is_null() && row["virtual_display_modes"].empty(),
        "disconnect retained the previous host's virtual modes");
  Check(row.at("display_sources").empty() && row.at("received_display").is_null() &&
        row.at("virtual_screen_active").is_null(), "disconnect retained the old display identity");
  OmitDisplaySourceCapabilities(modes);
  state.ReplaceDisplays(modes);
  project(true);
  Check(!row.at("display_sources")[0].contains("display_key") &&
        row.at("display_sources")[0].at("is_virtual").is_null() &&
        !state.BeginSource(0, "p", state.topology_changed_at),
        "mirrored service or legacy resolver advertised a switch it cannot perform");
}
}  // namespace

int main() {
  CheckSwitch();
  CheckModesAndOwnership();
  CheckSnapshot();
  std::puts("display_sources_snapshot_test: PASS");
}

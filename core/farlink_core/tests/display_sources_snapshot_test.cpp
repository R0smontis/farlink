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
  state.ReplaceDisplays(screens);
  screens[1].display_key = "virtual";
  state.ReplaceDisplays(screens);
  Check(!state.selecting && std::string_view(state.source_error) == "display_replaced",
        "a removed source was resurrected after replug");
}

void CheckSnapshot() {
  std::vector<DisplayInfo> displays{{"Panel", 0, 0, 1920, 1080}, {"External", 1920, 0, 3840, 1080}};
  std::vector<DisplayResolutionInfo> modes{
      {0, "p", {1920, 1080}, {}, false, true}, {1, "e", {1920, 1080}, {}, std::nullopt, true}};
  DisplayResolutionState state;
  state.ReplaceDisplays(modes);
  gui_detail::ReceivedVideoStats stats;
  nlohmann::json row;
  auto project = [&](bool live) {
    core_snapshot::AppendDisplaySources(row, live, displays, state, stats.Get());
  };
  project(true);
  Check(row.at("virtual_screen_active").is_null() && row.at("received_display").is_null(),
        "metadata without decoded video was shown as active");
  stats.Record(1920, 1080, state.topology_changed_at, 1);
  project(true);
  Check(row.at("received_display") == 1 && row.at("virtual_screen_active").is_null() &&
        row.at("display_sources")[1].at("display_key") == "e",
        "unclassified external monitor must remain selectable without claiming physical or virtual");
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
  CheckSnapshot();
  std::puts("display_sources_snapshot_test: PASS");
}

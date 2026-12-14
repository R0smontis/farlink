/*
 * Cursor-mode wire protocol tests: control-type values, request/state round
 * trips, strict rejection of malformed payloads, acknowledgement packing and
 * the optional host capability.
 *
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include <cstdint>
#include <iostream>
#include <string>

#include <nlohmann/json.hpp>
#include <remote_action.h>

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << "FAIL: " << message << '\n';
  return false;
}

}  // namespace

int main() {
  using crossdesk::ControlType;
  using crossdesk::CursorMode;
  using crossdesk::RemoteAction;

  bool ok = true;

  // Wire values are append-only and shared with old builds.
  ok &= Expect(static_cast<int>(ControlType::host_mute) == 17 &&
                   static_cast<int>(ControlType::cursor_mode_request) == 18 &&
                   static_cast<int>(ControlType::cursor_mode_state) == 19 &&
                   static_cast<int>(ControlType::super_screen) == 39 &&
                   static_cast<int>(ControlType::super_screen_status) == 40,
               "cursor or Super Screen control values changed");
  ok &= Expect(static_cast<int>(CursorMode::smart) == 0 &&
                   static_cast<int>(CursorMode::controller) == 1 &&
                   static_cast<int>(CursorMode::host) == 2,
               "cursor-mode enum values changed");

  // Request round trip for every mode, with no embedded flag on the wire.
  for (const CursorMode mode :
       {CursorMode::smart, CursorMode::controller, CursorMode::host}) {
    RemoteAction request{};
    request.type = ControlType::cursor_mode_request;
    request.cursor_mode = mode;
    request.cursor_embedded = true;  // must not serialize for a request
    const std::string json = request.to_json();
    ok &= Expect(!json.empty(), "cursor mode request serialized empty");
    const auto parsed_json = nlohmann::json::parse(json);
    ok &= Expect(parsed_json.at("cursor_mode_request").contains("mode") &&
                     !parsed_json.at("cursor_mode_request").contains("embedded"),
                 "request leaked an embedded field");
    RemoteAction parsed{};
    ok &= Expect(parsed.from_json(json) &&
                     parsed.type == ControlType::cursor_mode_request &&
                     parsed.cursor_mode == mode && !parsed.cursor_embedded,
                 "cursor mode request round trip failed");
  }

  // State round trip echoes the requested mode and carries the effective bit.
  for (const CursorMode mode :
       {CursorMode::smart, CursorMode::controller, CursorMode::host}) {
    for (const bool embedded : {false, true}) {
      RemoteAction state{};
      state.type = ControlType::cursor_mode_state;
      state.cursor_mode = mode;
      state.cursor_embedded = embedded;
      RemoteAction parsed{};
      ok &= Expect(parsed.from_json(state.to_json()) &&
                       parsed.type == ControlType::cursor_mode_state &&
                       parsed.cursor_mode == mode &&
                       parsed.cursor_embedded == embedded,
                   "cursor mode state round trip failed");
    }
  }

  // Strict parser: missing, non-integer, out-of-range and wrong-typed fields
  // must all be rejected rather than coerced.
  {
    RemoteAction parsed{};
    ok &= Expect(!parsed.from_json("{\"type\":18}"),
                 "request without payload accepted");
    ok &= Expect(!parsed.from_json(
                     "{\"type\":18,\"cursor_mode_request\":{}}"),
                 "request without mode accepted");
    ok &= Expect(!parsed.from_json(
                     "{\"type\":18,\"cursor_mode_request\":{\"mode\":-1}}"),
                 "negative request mode accepted");
    ok &= Expect(!parsed.from_json(
                     "{\"type\":18,\"cursor_mode_request\":{\"mode\":3}}"),
                 "out-of-range request mode accepted");
    ok &= Expect(!parsed.from_json(
                     "{\"type\":18,\"cursor_mode_request\":{\"mode\":1.5}}"),
                 "fractional request mode accepted");
    ok &= Expect(!parsed.from_json(
                     "{\"type\":18,\"cursor_mode_request\":{\"mode\":\"1\"}}"),
                 "string request mode accepted");
    ok &= Expect(!parsed.from_json(
                     "{\"type\":18,\"cursor_mode_request\":{\"mode\":true}}"),
                 "boolean request mode accepted");
  }
  {
    RemoteAction parsed{};
    ok &= Expect(!parsed.from_json("{\"type\":19}"),
                 "state without payload accepted");
    ok &= Expect(!parsed.from_json(
                     "{\"type\":19,\"cursor_mode_state\":{\"mode\":2}}"),
                 "state without embedded accepted");
    ok &= Expect(!parsed.from_json(
                     "{\"type\":19,\"cursor_mode_state\":{\"embedded\":true}}"),
                 "state without mode accepted");
    ok &= Expect(!parsed.from_json(
                     "{\"type\":19,\"cursor_mode_state\":{\"mode\":3,"
                     "\"embedded\":true}}"),
                 "out-of-range state mode accepted");
    ok &= Expect(!parsed.from_json(
                     "{\"type\":19,\"cursor_mode_state\":{\"mode\":1,"
                     "\"embedded\":1}}"),
                 "integer state embedded accepted");
    ok &= Expect(!parsed.from_json(
                     "{\"type\":19,\"cursor_mode_state\":{\"mode\":1,"
                     "\"embedded\":\"true\"}}"),
                 "string state embedded accepted");
  }

  // Packing: six distinct values plus the -1 sentinel.
  ok &= Expect(crossdesk::kCursorModeAckNone == -1 &&
                   crossdesk::EncodeCursorModeAck(CursorMode::smart, false) ==
                       0 &&
                   crossdesk::EncodeCursorModeAck(CursorMode::smart, true) ==
                       1 &&
                   crossdesk::EncodeCursorModeAck(CursorMode::controller,
                                                  false) == 2 &&
                   crossdesk::EncodeCursorModeAck(CursorMode::controller,
                                                  true) == 3 &&
                   crossdesk::EncodeCursorModeAck(CursorMode::host, false) ==
                       4 &&
                   crossdesk::EncodeCursorModeAck(CursorMode::host, true) == 5,
               "cursor mode acknowledgement packing changed");

  // Host capability: present round-trips; absent (legacy host) means false.
  {
    auto action = crossdesk::MakeHostInformation(
        "host", {{"Display0", 0, 0, 1920, 1080}}, false, "1.0.0",
        crossdesk::HostPlatform::MacOS);
    action.i.supports_cursor_modes = true;
    action.i.supports_super_screen = true;
    RemoteAction parsed{};
    ok &= Expect(parsed.from_json(action.to_json()) &&
                     parsed.type == ControlType::host_infomation &&
                     parsed.i.supports_cursor_modes &&
                     parsed.i.supports_super_screen,
                 "host capabilities without cursor modes did not round trip");
    crossdesk::FreeRemoteAction(action);
    crossdesk::FreeRemoteAction(parsed);

    auto legacy = crossdesk::MakeHostInformation(
        "host", {{"Display0", 0, 0, 1920, 1080}}, false, "0.9.0",
        crossdesk::HostPlatform::Windows);
    auto document = nlohmann::json::parse(legacy.to_json());
    document["host_info"].erase("supports_cursor_modes");
    RemoteAction legacy_parsed{};
    ok &= Expect(legacy_parsed.from_json(document.dump()) &&
                     !legacy_parsed.i.supports_cursor_modes &&
                     !legacy_parsed.i.supports_super_screen,
                 "absent capabilities must default to false");
    crossdesk::FreeRemoteAction(legacy);
    crossdesk::FreeRemoteAction(legacy_parsed);
  }

  {
    RemoteAction request{}, parsed{};
    request.type = ControlType::super_screen;
    request.super_screen.request_id = 42;
    request.super_screen.enabled = true;
    request.super_screen.width = 3024;
    request.super_screen.height = 1964;
    request.super_screen.fps = 120;
    const std::string encoded = request.to_json();
    ok &= Expect(!encoded.empty() && parsed.from_json(encoded) &&
                     parsed.type == ControlType::super_screen &&
                     parsed.super_screen.request_id == 42 &&
                     parsed.super_screen.enabled &&
                     parsed.super_screen.width == 3024 &&
                     parsed.super_screen.height == 1964 &&
                     parsed.super_screen.fps == 120,
                 "Super Screen enable request round trip failed");

    RemoteAction status{};
    status.type = ControlType::super_screen_status;
    status.super_screen = request.super_screen;
    status.super_screen.accepted = true;
    status.super_screen.applied_width = 3024;
    status.super_screen.applied_height = 1964;
    status.super_screen.applied_fps = 120;
    status.super_screen.driver = "SudoVDA";
    RemoteAction parsed_status{};
    ok &= Expect(parsed_status.from_json(status.to_json()) &&
                     parsed_status.super_screen.accepted &&
                     parsed_status.super_screen.driver == "SudoVDA" &&
                     parsed_status.super_screen.applied_width == 3024 &&
                     parsed_status.super_screen.applied_fps == 120,
                 "Super Screen applied mode status round trip failed");

    status.super_screen.accepted = false;
    status.super_screen.driver.clear();
    status.super_screen.applied_width = 0;
    status.super_screen.applied_height = 0;
    status.super_screen.applied_fps = 0;
    status.super_screen.error = "super_screen_topology_switch_failed";
    ok &= Expect(parsed_status.from_json(status.to_json()) &&
                     !parsed_status.super_screen.accepted &&
                     parsed_status.super_screen.error ==
                         "super_screen_topology_switch_failed",
                 "Super Screen rollback status round trip failed");

    RemoteAction disabled{};
    disabled.type = ControlType::super_screen_status;
    disabled.super_screen.request_id = 43;
    disabled.super_screen.accepted = true;
    ok &= Expect(parsed_status.from_json(disabled.to_json()) &&
                     !parsed_status.super_screen.enabled &&
                     parsed_status.super_screen.accepted,
                 "Super Screen disable status round trip failed");

    ok &= Expect(!parsed.from_json(
                     "{\"type\":39,\"super_screen\":{\"request_id\":1,"
                     "\"enabled\":true,\"width\":1920,\"height\":1080,"
                     "\"fps\":61}}"),
                 "unsupported Super Screen FPS was accepted");
    ok &= Expect(!parsed.from_json(
                     "{\"type\":39,\"super_screen\":{\"request_id\":1,"
                     "\"enabled\":true,\"width\":1,\"height\":1080,"
                     "\"fps\":60}}"),
                 "invalid Super Screen raster was accepted");
  }

  if (!ok) return 1;
  std::cout << "cursor_mode_wire_test OK\n";
  return 0;
}

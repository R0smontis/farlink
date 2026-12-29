// SPDX-License-Identifier: GPL-3.0-only
// Standalone test: compile with Core's C++20 flags, dead stripping, wire and
// libcrypto. Include the private implementation without starting a GUI or RTC.
#undef NDEBUG
#include <cassert>
#include "../src/farlink_core.cpp"

struct MiniRtcPeer {
  int sends = 0;
  int result = 0;
  std::string wire;
};

extern "C" int MiniRtcSendReliableDataFrame(MiniRtcPeerPtr* peer, const char* data,
                                             size_t size, const char* stream) {
  assert(stream == std::string_view(crossdesk::kKeyboardStream) ||
         stream == std::string_view(crossdesk::kControlStream));
  ++peer->sends;
  peer->wire.assign(data, size);
  return peer->result;
}

namespace {
using namespace crossdesk;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

struct Session : gui_detail::RemoteSession {
  struct Events {
    bool active = true;
    bool allowed = true;
    std::atomic<uint64_t>* retire = nullptr;
    bool IsActive() const { return active; }
    bool DataAllowed() const {
      if (retire) ++*retire;
      return allowed;
    }
  } events;
  Events* peer_events_ = &events;
  MiniRtcPeer transport;

  Session() {
    peer_ = &transport;
    connection_established_ = true;
    connection_status_ = MiniRtcConnectionConnected;
    remote_host_info_received_ = true;
    session_observability_->connected_since_epoch_ns = std::chrono::duration_cast<
        std::chrono::nanoseconds>((Clock::now() - std::chrono::seconds(10)).time_since_epoch()).count();
    media_binding_ = 7;
    Report(true, true);
    received_video_stats_.Record(640, 480);
  }

  void Report(bool media, bool data, Clock::time_point now = Clock::now()) {
    MiniRtcNetTrafficStats stats{};
    stats.srtp_active = media;
    stats.audio_data_srtp_active = data;
    net_traffic_stats_.Store(stats, now);
  }

  Json Run(const Json& input) {
    const auto parsed = ParseSessionToolCommand(input.dump());
    assert(parsed.is_object());
    return Json::parse(AgentSessionTool(parsed, *this));
  }
};

const Json access{{"op", "check_agent_access"}, {"media_binding", 7}};
const Json commit{{"op", "session_text"}, {"media_binding", 7}, {"text", "hello"}};

void Reject(Session& session, const Json& command) {
  const int before = session.transport.sends;
  const auto result = session.Run(command);
  assert(result.at("ok") == false && result.at("error").is_string());
  assert(session.transport.sends == before);
}

void CheckAccess() {
  const Json full{{"ok", true}, {"control", true}, {"keyboard", true}, {"mouse", true}};
  const Json view{{"ok", true}, {"control", false}, {"keyboard", false}, {"mouse", false}};
  Session session;
  assert(session.Run(access) == full && session.transport.sends == 0);
  session.enable_mouse_control_ = false;
  auto keyboard = full;
  keyboard["mouse"] = false;
  assert(session.Run(access) == keyboard);
  session.enable_mouse_control_ = true;
  session.keyboard_label_.clear();
  auto mouse = full;
  mouse["keyboard"] = false;
  assert(session.Run(access) == mouse);
  Reject(session, commit);
  for (int mode = 0; mode < 3; ++mode) {
    Session watching;
    watching.watch_only_ = mode == 0;
    watching.view_only_locked_ = mode == 1;
    watching.control_mouse_ = mode != 2;
    assert(watching.Run(access) == view);
    Reject(watching, commit);
  }

  const auto denied = [](auto change) {
    Session s;
    change(s);
    Reject(s, access);
    Reject(s, commit);
  };
  denied([](Session& s) { s.media_binding_ = 8; });
  Session changing;
  changing.events.retire = &changing.media_binding_;
  Reject(changing, access);
  changing.media_binding_ = 7;
  Reject(changing, commit);
  denied([](Session& s) { s.connection_status_ = MiniRtcConnectionDisconnected; });
  denied([](Session& s) { s.connection_established_ = false; });
  denied([](Session& s) { s.closing_ = true; });
  denied([](Session& s) { s.media_reconnect_queued_ = true; });
  denied([](Session& s) { s.remote_close_pending_ = true; });
  denied([](Session& s) { s.host_disconnected_ = true; });
  denied([](Session& s) { s.host_restarting_ = true; });
  denied([](Session& s) { s.peer_ = nullptr; });
  denied([](Session& s) { s.peer_events_ = nullptr; });
  denied([](Session& s) { s.events.active = false; });
  denied([](Session& s) { s.events.allowed = false; });
  denied([](Session& s) { s.remote_host_info_received_ = false; });
  denied([](Session& s) { s.credential_rejected_ = true; });
  denied([](Session& s) { s.password_prompt_reset_pending_ = true; });
  denied([](Session& s) { s.trust_reject_reason_ = "rejected"; });
  denied([](Session& s) { s.privacy_desktop_available_ = false; });
  denied([](Session& s) { s.media_paused_for_file_only_ = true; });
  denied([](Session& s) { s.stream_window_open_ = false; });
  denied([](Session& s) { s.Report(false, true); });
  denied([](Session& s) { s.Report(true, false); });
  denied([](Session& s) { s.Report(true, true, Clock::now() - std::chrono::seconds(4)); });
  denied([](Session& s) { s.received_video_stats_.Reset(); });
  denied([](Session& s) { s.session_observability_.reset(); });
  denied([](Session& s) {
    s.received_video_stats_.Record(640, 480, Clock::now() - std::chrono::seconds(1));
    s.session_observability_->connected_since_epoch_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
  });
  denied([](Session& s) {
    s.received_video_stats_.Record(640, 480, Clock::now() - std::chrono::seconds(4));
  });
}

void CheckWorkspace() {
  Session s;
  Json desktop{{"op","agent_automation"},{"media_binding",7},
               {"arguments", {{"operation","windows"}}}};
  const auto request = s.Run(desktop);
  assert(request.at("ok") == true);
  const auto wire = Json::parse(s.transport.wire);
  assert(wire.at("method") == "desktop" && wire.at("arguments").at("operation") == "windows");
  assert(wire.at("id") > UINT32_MAX && wire.at("id") == request["request_id"]);
  Json poll{{"op","agent_result"},{"media_binding",7},{"request_id",wire.at("id")}};
  s.automation_results_.push_back("unrelated");
  assert(s.Run(poll).at("pending") == true);
  s.agent_automation_result_ = R"({"ok":true,"snapshot_id":"ui_123"})";
  assert(s.Run(poll).at("snapshot_id") == "ui_123");
  assert(s.automation_results_.size() == 1);
  Reject(s, poll);
  auto invalid = desktop;
  invalid["arguments"]["operation"] = "shell";
  Reject(s, invalid);
  s.watch_only_ = true;
  Reject(s, desktop);
  Reject(s, Json{{"op","agent_files"},{"media_binding",7}});
  s.watch_only_ = false;
  s.Report(true, false);
  Reject(s, desktop);
  s.Report(true, true);
  s.media_binding_ = 8;
  Reject(s, desktop);
}

void CheckRequests() {
  Session s;
  for (auto request : {access, commit}) {
    request.erase("media_binding");
    Reject(s, request);
    for (const auto& id : Json::array({0, -1, 7.0, true, "7", nullptr})) {
      request["media_binding"] = id;
      Reject(s, request);
    }
  }
  Json request = commit;
  request.erase("text");
  Reject(s, request);
  for (const auto& value : Json::array({"", nullptr, 1, false, std::string(4001, 'a'),
                                       std::string(3998, 'a') + "中"})) {
    request["text"] = value;
    Reject(s, request);
  }
  for (int i = 0; i <= 0x9f; ++i) {
    if (i >= 0x20 && i < 0x7f) continue;
    request["text"] = std::string(i >= 0x80 ? "a\xc2" : "a") + char(i) + "b";
    Reject(s, request);
  }
  for (const auto* invalid : {"\xc0\x80", "\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\\ud800"}) {
    const auto raw = std::string(R"({"op":"session_text","media_binding":7,"text":")") + invalid + "\"}";
    assert(!ParseSessionToolCommand(raw).is_object());
  }
  assert(!ParseSessionToolCommand(access.dump() + std::string(4096, ' ')).is_object());
  assert(!ParseSessionToolCommand(commit.dump() + std::string(65536, ' ')).is_object());

  for (const auto& text : {std::string("中🙂\\\""), std::string(3997, 'a') + "中",
                           std::string(4000, '\\')}) {
    request["text"] = text;
    const int before = s.transport.sends;
    assert(s.Run(request) == Json({{"ok", true}}));
    RemoteAction received{};
    assert(s.transport.sends == before + 1 && received.from_json(s.transport.wire));
    assert(received.type == ControlType::text_input && received.text == text);
  }
  s.transport.result = -1;
  assert(s.Run(commit) == Json({{"ok", false}, {"error", "send_failed"}}));
  assert(s.transport.sends == 4);
}
}  // namespace

int main() {
  CheckAccess();
  CheckRequests();
  CheckWorkspace();
  Session s;
  auto ime = commit;
  ime["editor"] = 23;
  ime["text"] = "平板中文";
  Reject(s, ime);
  s.remote_platform_atomic_ = HostPlatform::Android;
  Reject(s, ime);
  s.android_editor_ = 23;
  assert(s.Run(ime).at("ok"));
  const auto packet = Json::parse(s.transport.wire);
  assert(packet.at("editor") == 23 && packet.at("text") == ime.at("text"));
  s.android_editor_ = 24;
  Reject(s, ime);
  ime["editor"] = 0;
  Reject(s, ime);
}

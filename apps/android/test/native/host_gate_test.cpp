#include "android_host_gate.h"

#include <cassert>

int main() {
  using namespace crossdesk;
  using android_host::Gate;
  using android_host::ValidProjectionFrame;
  assert(ValidProjectionFrame(1440 * 3200 * 4, 1440, 3200, 1440 * 4));
  assert(ValidProjectionFrame(3840 * 2160 * 4, 3840, 2160, 3840 * 4));
  assert(ValidProjectionFrame(6000 * 3199 + 5760, 1440, 3200, 6000));
  assert(!ValidProjectionFrame(6000 * 3199 + 5759, 1440, 3200, 6000));
  assert(!ValidProjectionFrame(INT64_MAX, 3200, 3200, 12800));
  assert(!ValidProjectionFrame(INT64_MAX, 1440, 3201, 5760));
  assert(!ValidProjectionFrame(INT64_MAX, 1440, 3200, INT32_MAX));
  auto info = MakeHostInformation("controller", {}, false, "1.8.1-pre.12.1",
                                  HostPlatform::Windows);
  auto handshake = info.to_json();
  info.i.data_only = true;
  auto file = info.to_json();
  FreeRemoteAction(info);
  RemoteAction mouse_event{};
  mouse_event.type = mouse;
  mouse_event.m = {.25f, .5f, 0, left_down};
  const auto down = mouse_event.to_json();
  RemoteAction key{};
  key.type = keyboard;
  key.k = {0x24, 0, false, key_down};
  const auto home = key.to_json();
  RemoteAction video{};
  video.type = video_settings;
  video.vs = {2, 60, 1, 23, false, 1};
  const auto settings = video.to_json();

  for (const bool lan : {false, true}) {
    Gate file_host;
    assert(file_host.Connect(lan, 1, "controller"));
    file_host.Receive(lan, 1, kControlStream, file);
    file_host.Receive(lan, 1, kControlStream, handshake);
    auto denied = file_host.Take();
    assert(denied.closed && !denied.ready && !file_host.OpenInput(true));
    assert(!file_host.BeginLocalStop().token);

    for (const bool watch : {false, true}) {
      Gate stopped;
      assert(stopped.Connect(lan, 42, "controller"));
      if (watch)
        stopped.Receive(lan, 42, kControlStream, R"({"type":"session_watch_only","enabled":true})");
      stopped.Receive(lan, 42, kControlStream, handshake);
      stopped.Receive(lan, 42, kControlStream, settings);
      assert(!stopped.Take().video);
      assert(!stopped.StreamingPeer().token);
      assert(stopped.OpenInput(true) == !watch);
      assert(stopped.StreamingPeer().token == 42);
      stopped.Receive(lan, 42, kMouseStream, settings);
      stopped.Receive(!lan, 42, kControlStream, settings);
      stopped.Receive(lan, 99, kControlStream, settings);
      video.vs = {2, 120, 1, 25, false, 1};
      stopped.Receive(lan, 42, kControlStream, video.to_json());
      assert(stopped.Take().video->frame_rate == 120);
      stopped.Receive(lan, 42, kControlStream, settings);
      video.vs = {1, 30, 1, 26, false, 1};
      stopped.Receive(lan, 42, kControlStream, video.to_json());
      const auto changed = stopped.Take();
      assert(changed.video && changed.video->frame_rate == 30 &&
             changed.video->quality == 1 && changed.video->request_id == 26);
      assert(!stopped.Take().video);
      stopped.Receive(lan, 42, kMouseStream, down);
      assert(stopped.StreamingPeer().token == 42);
      assert(stopped.Take().events.empty() == watch);
      stopped.Receive(lan, 42, kControlStream, settings);
      const auto peer = stopped.BeginLocalStop();
      assert(!stopped.StreamingPeer().token);
      assert(peer.token == 42 && peer.lan == lan && peer.label == "controller");
      assert(!stopped.BeginLocalStop().token && !stopped.OpenInput(true));
      assert(!stopped.Take().video);
      assert(stopped.Take().events.empty() && !stopped.Connect(lan, 43, "controller"));
      assert(stopped.Stop().token == 42);
    }

    Gate subscribed;
    assert(subscribed.Connect(lan, 2, "controller"));
    subscribed.Receive(lan, 2, kControlStream, handshake);
    auto sub = PreviewSubscription::Interactive(2, 90, 1, true);
    sub.version = 2;
    sub.request_id = 42;
    sub.width = 1920;
    sub.height = 1080;
    sub.custom_frame_rate = 75;
    sub.max_bitrate_bps = 22'000'000;
    subscribed.Receive(lan, 2, kControlStream, sub.ToJson().dump());
    assert(!subscribed.Take().video);
    subscribed.OpenInput(false);
    subscribed.Receive(lan, 2, kControlStream, sub.ToJson().dump());
    auto request = subscribed.Take().video;
    assert(request && request->width == 1920 && request->height == 1080 &&
           request->frame_rate == 75 && request->bitrate == 22'000'000);
    --sub.request_id;
    subscribed.Receive(lan, 2, kControlStream, sub.ToJson().dump());
    subscribed.Receive(lan, 2, kControlStream, settings);
    assert(!subscribed.Take().video);
    sub.request_id = 43;
    sub.fps = 0;
    sub.audio = false;
    subscribed.Receive(lan, 2, kControlStream, sub.ToJson().dump());
    assert(subscribed.Take().video->paused && !subscribed.AudioPeer().token);

    Gate media;
    assert(media.Connect(lan, 1, "controller"));
    media.Receive(lan, 1, kControlStream, handshake);
    assert(!media.AudioPeer().token);
    const auto mute = R"({"type":2,"audio_capture":false})";
    media.Receive(lan, 1, kControlStream, mute);
    assert(!media.OpenInput(false) && !media.AudioPeer().token);
    auto unmute = R"({"type":2,"audio_capture":true})";
    media.Receive(!lan, 1, kControlStream, unmute);
    media.Receive(lan, 2, kControlStream, unmute);
    media.Receive(lan, 1, kKeyboardStream, unmute);
    assert(!media.AudioPeer().token);
    media.Receive(lan, 1, kControlStream, unmute);
    assert(media.AudioPeer().token == 1 && !media.OpenInput(true));
    media.BeginLocalStop();
    assert(!media.AudioPeer().token);
    Gate viewer;
    assert(viewer.Connect(lan, 1, "controller"));
    viewer.Receive(lan, 1, kControlStream, handshake);
    assert(!viewer.OpenInput(false) && !viewer.OpenInput(true));
    RemoteAction text{};
    text.type = text_input;
    text.text = "游戏 🎮\n测试";
    viewer.Receive(lan, 1, kKeyboardStream, text.to_json());
    viewer.Receive(lan, 1, kMouseStream, down);
    assert(viewer.Take().events.empty());

    Gate host;
    assert(!host.Connect(lan, 0, "invalid"));
    assert(!host.Connect(lan, 1, "id@secret"));
    assert(host.Connect(lan, 1, "controller"));
    assert(!host.Connect(lan, 2, "controller"));
    assert(!host.Connect(!lan, 1, "other"));
    host.Receive(lan, 2, kControlStream, handshake);
    host.Receive(!lan, 1, kControlStream, handshake);
    assert(!host.Take().ready && !host.OpenInput(true));
    host.Receive(lan, 1, kControlStream, handshake);
    assert(host.Take().ready);
    host.Receive(lan, 1, kMouseStream, down);
    assert(host.Take().events.empty());
    host.Receive(lan, 1, kKeyboardStream, home);
    assert(host.Take().events.empty());
    assert(host.OpenInput(true));
    host.Receive(lan, 1, kMouseStream, down);
    assert(!host.OpenInput(false));
    host.Receive(lan, 1, kKeyboardStream, home);
    assert(host.Take().events.empty());
    assert(host.OpenInput(true));
    assert(host.Take().events.empty());
    host.Receive(lan, 1, kControlStream, text.to_json());
    host.Receive(lan, 1, kDataStream, text.to_json());
    host.Receive(lan, 2, kKeyboardStream, text.to_json());
    host.Receive(lan, 1, kKeyboardStream, R"({"type":13,"text":"A\u0000B"})");
    host.Receive(lan, 1, kKeyboardStream, R"({"type":13,"text":true})");
    host.Receive(lan, 1, kKeyboardStream, R"({"type":13,"text":")" +
                 std::string(kMaxTextInputBytes + 1, 'a') + R"("})");
    assert(host.Take().events.empty());
    host.Receive(lan, 1, kKeyboardStream, text.to_json());
    const auto typed = host.Take().events;
    assert(typed.size() == 1 && typed[0].flag == -3 && typed[0].text == text.text);
    auto composed = nlohmann::json::parse(text.to_json());
    for (auto bad : nlohmann::json::array({0, -1, 1.5, "7", 2147483648LL, nullptr})) {
      composed["editor"] = bad;
      host.Receive(lan, 1, kKeyboardStream, composed.dump());
    }
    assert(host.Take().events.empty());
    composed["editor"] = 19;
    host.Receive(lan, 1, kKeyboardStream, composed.dump());
    const auto commit = host.Take().events;
    assert(commit.size() == 1 && commit.front().value == 19 && commit.front().text == text.text);
    text.text.assign(kMaxTextInputBytes, 's');
    host.Receive(lan, 1, kKeyboardStream, text.to_json());
    assert(host.Take().events[0].text == text.text);
    host.Receive(lan, 1, kFileStream, home);
    host.Receive(lan, 1, kDataStream, down);
    host.Receive(lan, 2, kMouseStream, down);
    host.Receive(lan, 1, kMouseStream, R"({"type":0,"mouse":{"x":0,"y":-1,"s":0,"flag":1}})");
    host.Receive(lan, 1, kKeyboardStream, R"({"type":1,"keyboard":{"key_value":36,"flag":9}})");
    assert(host.Take().events.empty());
    host.Receive(lan, 1, kKeyboardStream, home);
    host.Receive(lan, 1, kMouseStream, down);
    mouse_event.m = {.3f, .4f, 0, move};
    for (int n = 0; n < 200; ++n) host.Receive(lan, 1, kDataStream, mouse_event.to_json());
    mouse_event.m = {.25f, .5f, 1, wheel_vertical};
    host.Receive(lan, 1, kMouseStream, mouse_event.to_json());
    const auto events = host.Take().events;
    assert(events.size() == 4 && events[0].flag == -1 && events[0].value == 0x24 &&
           events[1].flag == left_down && events[2].flag == move && events[3].value == 120);
    host.Receive(lan, 1, kMouseStream, down);
    host.Receive(lan, 1, kControlStream, R"({"type":"session_watch_only","enabled":true})");
    assert(!host.OpenInput(true) && host.Take().events.empty());
    host.Closed(lan, 2);
    assert(!host.Take().closed);
    host.Closed(lan, 1);
    assert(!host.BeginLocalStop().token);
    assert(host.Take().closed && !host.Connect(lan, 3, "new"));
  }
}

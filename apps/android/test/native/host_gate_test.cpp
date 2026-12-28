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

    Gate viewer;
    assert(viewer.Connect(lan, 1, "controller"));
    viewer.Receive(lan, 1, kControlStream, handshake);
    assert(!viewer.OpenInput(false) && !viewer.OpenInput(true));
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

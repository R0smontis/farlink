// SPDX-License-Identifier: GPL-3.0-only
#include "features/input/gamepad_sender.h"
#include "features/input/gamepad_reader.h"
#include "features/input/gamepad_host.h"
#include "runtime/incoming_sessions.h"
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <SDL3/SDL_hints.h>
using namespace crossdesk;
#define REQUIRE(c) do { if (!(c)) { std::fprintf(stderr, "failed line %d: %s (%s)\n", __LINE__, #c, SDL_GetError()); std::abort(); } } while (0)
namespace {
std::atomic<int> opened{0}, held{0};
struct FakeDevice : pad::Device {
  FakeDevice() { ++opened; }
  ~FakeDevice() override { held = 0; --opened; }
  bool Write(const pad::State& s) override { held = s.buttons; return true; }
};
template<class F> void Wait(F f) {
  for (int i = 0; i < 200 && !f(); ++i) SDL_Delay(10);
  REQUIRE(f());
}

// Never depend on physical controller count, enumeration order or activity.
struct TestReader : pad::Reader {
  static inline SDL_JoystickID id = 0;
  TestReader() : Reader(id) {}
};

struct DelayedReader {
  static inline std::atomic<int> opened{0}, reads{0}, closes{0};
  static inline std::atomic<bool> resume{false}, closing{false}, proceed{false};
  bool Initialize() { ++opened; return true; }
  void Shutdown() { --opened; }
  void Suspend() {
    if (++closes == 1) {
      closing = true;
      for (int i = 0; !proceed && i < 200; ++i) SDL_Delay(10);
    }
  }
  template<class Active>
  bool Read(pad::Snapshot& s, Active) {
    const int n = ++reads;
    // Model a slow USB driver. Deliberately ignore cancellation.
    if (n == 2) for (int i = 0; !resume && i < 200; ++i) SDL_Delay(10);
    s.attached = 1;
    s.states[0].buttons = n == 2 ? 2 : 1;
    return true;
  }
};

void FocusTest() {
  using Clock = std::chrono::steady_clock;
  std::atomic<int> old{0}, released{0}, current{0};
  pad::BasicSender<DelayedReader> sender;
  uint32_t sequence = 0;
  auto send = [&](uint64_t ticket, bool first) {
    return [&, ticket, first](const pad::Packet& bytes) {
      pad::Frame frame{};
      REQUIRE(pad::Decode(bytes.data(), bytes.size(), frame));
      REQUIRE(frame.ticket == ticket && frame.sequence > sequence);
      sequence = frame.sequence;
      if (!frame.attached) ++released;
      else {
        REQUIRE(frame.state.buttons == 1);
        if (first) ++old; else ++current;
      }
      return true;
    };
  };
  sender.Start(7, send(7, true));
  Wait([] { return DelayedReader::reads >= 2; });
  REQUIRE(old == 1 && sender.Connected());
  const auto start = Clock::now();
  for (int i = 0; i < 1000; ++i) {
    sender.Stop();
    REQUIRE(!sender.Connected());
    sender.Start(7, send(7, false));
  }
  REQUIRE(Clock::now() - start < std::chrono::milliseconds(250));
  DelayedReader::resume = true;
  Wait([] { return DelayedReader::closing.load(); });
  REQUIRE(old == 1 && released == 1 && current == 0);
  // Even close() being blocked may not stall focus changes.
  const auto switch_at = Clock::now();
  sender.Start(8, send(8, false));
  REQUIRE(Clock::now() - switch_at < std::chrono::milliseconds(250));
  DelayedReader::proceed = true;
  Wait([&] { return current >= 1; });
  sender.Stop();
  Wait([&] { return released >= 2; });
  REQUIRE(DelayedReader::opened == 1);
  sender.Shutdown();
  REQUIRE(DelayedReader::opened == 0 && !sender.Connected());
}
}
namespace crossdesk::pad {
std::unique_ptr<Device> CreateDevice(unsigned) { return std::make_unique<FakeDevice>(); }
}
int main() {
  pad::Frame f{0x100000001ULL, UINT32_MAX, 3, true,
               {0xf7ff, 125, 255, INT16_MIN, INT16_MAX, 42, -43}}, decoded{};
  auto packet = pad::Encode(f);
  REQUIRE(pad::Decode(packet.data(), packet.size(), decoded));
  REQUIRE(decoded.ticket == f.ticket && decoded.state == f.state && decoded.sequence == f.sequence);
  for (size_t i = 0; i < packet.size(); ++i) REQUIRE(!pad::Decode(packet.data(), i, decoded));
  for (int index : {0, 4, 5, 6, 7, 21}) {
    auto invalid = packet;
    invalid[index] = static_cast<char>(255);
    REQUIRE(!pad::Decode(invalid.data(), invalid.size(), decoded));
  }
  IncomingSessions admission;
  auto id = admission.Connected("viewer", 21);
  REQUIRE(!admission.AcceptGamepad("viewer", id, 0, 1));
  admission.SetMedia("viewer", true, true);
  REQUIRE(admission.AcceptGamepad("viewer", id, 0, UINT32_MAX));
  REQUIRE(admission.AcceptGamepad("viewer", id, 0, 0));
  REQUIRE(!admission.AcceptGamepad("viewer", id, 0, UINT32_MAX));
  REQUIRE(!admission.AcceptGamepad("viewer", id, 0, 0));
  REQUIRE(!admission.AcceptGamepad("viewer", id, 4, 1));
  admission.SetWatchOnly("viewer", true);
  REQUIRE(!admission.AcceptGamepad("viewer", id, 0, 1));
  admission.Connected("viewer", 22);
  admission.SetMedia("viewer", true, false);
  REQUIRE(!admission.AcceptGamepad("viewer", id, 0, 2));
  FocusTest();
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  REQUIRE(SDL_Init(SDL_INIT_GAMEPAD));
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.name = "Farlink SDL test";
  desc.nbuttons = 15;
  desc.naxes = 6;
  auto device = SDL_AttachVirtualJoystick(&desc);
  REQUIRE(device && SDL_IsGamepad(device));
  auto* stick = SDL_OpenJoystick(device);
  REQUIRE(stick);
  {
    TestReader::id = device;
    TestReader reader;
    pad::Snapshot snapshot{};
    auto sample = [&] { REQUIRE(reader.Read(snapshot, [] { return true; })); };
    sample();
    REQUIRE(snapshot.attached);
    REQUIRE(SDL_SetJoystickVirtualButton(stick, SDL_GAMEPAD_BUTTON_SOUTH, true));
    REQUIRE(SDL_SetJoystickVirtualAxis(stick, SDL_GAMEPAD_AXIS_LEFTY, INT16_MIN));
    REQUIRE(SDL_SetJoystickVirtualAxis(stick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, INT16_MAX));
    sample();
    const pad::Frame report{17, 1, 0, true, snapshot.states[0]};
    REQUIRE(report.state.buttons == 4096 && report.state.ly == 32767 && report.state.rt == 255);
    pad::Host host;
    host.Push("one", report);
    Wait([] { return held == 4096; });
    auto other = report;
    other.ticket++;
    other.state.buttons = 4;
    host.Push("two", other);
    host.Release("two");
    REQUIRE(held == 4096);
    host.Release("one");
    Wait([] { return opened == 0; });
    host.Push("two", other);
    Wait([] { return held == 4; });
    Wait([] { return opened == 0 && held == 0; }); // timeout, even with no peer or UI ticks
    // Exercise the independent poller without a frame tick or SDL event loop.
    std::atomic<int> sent{-1}, packets{0};
    pad::BasicSender<TestReader> sender;
    sender.Start(42, [&](const pad::Packet& p) {
      pad::Frame item;
      REQUIRE(pad::Decode(p.data(), p.size(), item) && item.ticket == 42);
      if (item.slot == report.slot) {
        ++packets;
        sent = item.attached ? item.state.buttons : -2;
      }
      return true;
    });
    Wait([&] { return sent == 4096; });
    Wait([&] { return packets >= 2; });  // idle heartbeat
    REQUIRE(packets < 10);
    REQUIRE(SDL_SetJoystickVirtualButton(stick, SDL_GAMEPAD_BUTTON_SOUTH, false));
    Wait([&] { return sent == 0; });
    sender.Stop();
    REQUIRE(!sender.Connected());
    Wait([&] { return sent == -2; });
    sender.Shutdown();
    SDL_CloseJoystick(stick);
    REQUIRE(SDL_DetachVirtualJoystick(device));
    sample();
    REQUIRE(!(snapshot.attached & (1u << report.slot)));
  }
#ifdef _WIN32
  // A real sibling reader must answer over private handles even if no
  // physical pad is installed. No device state is logged or transmitted.
  {
    pad::GamepadProcess isolated;
    pad::Snapshot snapshot{};
    REQUIRE(isolated.Initialize());
    const auto active = [] { return true; };
    REQUIRE(isolated.Read(snapshot, active));
    for (int i = 0; i < 40; ++i) {
      isolated.Suspend();
      REQUIRE(isolated.Read(snapshot, active));
    }
    isolated.Shutdown();
  }
#endif
  SDL_Quit();
  std::puts("gamepad: focus isolation, wire, authorization, SDL hotplug, axes, heartbeat, release and expiry passed");
}

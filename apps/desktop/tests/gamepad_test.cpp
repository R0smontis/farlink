// SPDX-License-Identifier: GPL-3.0-only
#include "features/input/gamepad_sender.h"
#include "features/input/gamepad_host.h"
#include "runtime/incoming_sessions.h"
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <vector>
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
    pad::Reader reader;
    std::vector<pad::Frame> received;
    auto send = [&](uint8_t slot, bool attached, pad::State state) {
      received.push_back({17, 1, slot, attached, state});
      return true;
    };
    reader.Poll(100, send);
    REQUIRE(!received.empty());
    REQUIRE(SDL_SetJoystickVirtualButton(stick, SDL_GAMEPAD_BUTTON_SOUTH, true));
    REQUIRE(SDL_SetJoystickVirtualAxis(stick, SDL_GAMEPAD_AXIS_LEFTY, INT16_MIN));
    REQUIRE(SDL_SetJoystickVirtualAxis(stick, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, INT16_MAX));
    reader.Poll(108, send);
    const auto report = received.back();
    REQUIRE(report.attached && report.state.buttons == 4096 && report.state.ly == 32767 && report.state.rt == 255);
    const auto count = received.size();
    reader.Poll(116, send);
    REQUIRE(received.size() == count);
    reader.Poll(280, send);
    REQUIRE(received.size() > count);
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
    pad::Sender sender;
    std::atomic<int> sent{-1};
    sender.Start(42, [&](const pad::Packet& p) {
      pad::Frame item;
      REQUIRE(pad::Decode(p.data(), p.size(), item) && item.ticket == 42);
      if (item.slot == report.slot) sent = item.attached ? item.state.buttons : -2;
      return true;
    });
    Wait([&] { return sent == 4096; });
    REQUIRE(SDL_SetJoystickVirtualButton(stick, SDL_GAMEPAD_BUTTON_SOUTH, false));
    Wait([&] { return sent == 0; });
    sender.Stop();
    REQUIRE(sent == -2);
    SDL_CloseJoystick(stick);
    REQUIRE(SDL_DetachVirtualJoystick(device));
    reader.Poll(290, send);
    REQUIRE(!received.back().attached && received.back().slot == report.slot);
  }
  SDL_Quit();
  std::puts("gamepad: wire, authorization, SDL virtual hotplug, axis mapping, heartbeat, release and expiry passed");
}

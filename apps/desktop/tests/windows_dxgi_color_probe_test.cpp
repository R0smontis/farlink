// SPDX-License-Identifier: GPL-3.0-only
// Exercise the actual mailbox without enumerating monitors or changing HDR.
#include "dxgi_color_probe.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <stdexcept>
#include <thread>

namespace {
using namespace std::chrono_literals;
using crossdesk::DisplayColorState;
using crossdesk::DxgiColorProbe;
std::atomic<int> entered{0}, released{0};

void Require(bool condition) {
  if (!condition) std::abort();
}

DisplayColorState DelayedQuery(const wchar_t* device) {
  const int request = ++entered;
  while (released.load() < request) std::this_thread::sleep_for(1ms);
  if (request == 3) throw std::runtime_error("test failure");
  DisplayColorState state;
  state.queried = true;
  state.sdr_white_level = static_cast<uint32_t>(device[0]);
  return state;
}

template<class Predicate>
void Until(Predicate test) {
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  while (!test()) {
    Require(std::chrono::steady_clock::now() < deadline);
    std::this_thread::sleep_for(1ms);
  }
}
}  // namespace

int main() {
  DxgiColorProbe worker;
  const DxgiColorProbe::Device a{L'A'}, b{L'B'};
  uint64_t next = 1000;
  worker.Start(DelayedQuery);
  Require(worker.active());
  Require(!worker.Poll(a, 1, 999, next) && next == 1000);
  Until([&] {
    worker.Poll(a, 1, 1000, next);
    return entered == 1;
  });
  auto capture = std::async(std::launch::async, [&] {
    for (int i = 0; i < 100000; ++i) Require(!worker.Poll(a, 1, 2100, next));
  });
  Require(capture.wait_for(3s) == std::future_status::ready);
  capture.get();
  Require(entered == 1 && next == 2000);

  // A recreated duplication invalidates the old reading, even on the same
  // GDI device. A device switch invalidates it even with the same generation.
  released = 1;
  Until([&] {
    Require(!worker.Poll(a, 2, 2100, next));
    return entered == 2;
  });
  released = 2;
  Until([&] {
    Require(!worker.Poll(b, 2, 3200, next));
    return entered == 3;
  });
  released = 3;
  Until([&] {
    Require(!worker.Poll(b, 2, 4300, next));
    return entered == 4;
  });
  released = 4;
  Until([&] {
    const auto value = worker.Poll(b, 2, 4400, next);
    if (!value) return false;
    Require(value->sdr_white_level == L'B');
    return true;
  });
  Require(next == 5300 && entered == 4);
  worker.Stop();
  Require(!worker.active());
  worker.Start(DelayedQuery);
  released = 5;
  Until([&] {
    const auto value = worker.Poll(a, 7, 5300, next);
    if (!value) return false;
    Require(value->sdr_white_level == L'A');
    return true;
  });
  worker.Stop();
  worker.Stop();
  std::puts("PASS DXGI nonblocking capture, stale displays, failure and restart");
}

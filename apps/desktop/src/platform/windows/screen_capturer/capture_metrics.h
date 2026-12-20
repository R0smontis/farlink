#pragma once

#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <cstdint>

#include "rd_log.h"

namespace crossdesk {

// The collector owns the event only while sampling. Both the DXGI loop and
// its delivery callback consult the same per-thread flag.
inline bool WindowsCaptureMetricsEnabled(std::chrono::steady_clock::time_point now) {
  static thread_local std::chrono::steady_clock::time_point next;
  static thread_local bool enabled = false;
  if (now >= next) {
    next = now + std::chrono::seconds(1);
    HANDLE event = OpenEventW(SYNCHRONIZE, FALSE, L"Local\\FarlinkCaptureMetrics");
    enabled = event != nullptr;
    if (event) CloseHandle(event);
  }
  return enabled;
}

struct DxgiCaptureMetrics {
  using Clock = std::chrono::steady_clock;
  Clock::time_point start{};
  uint64_t presents = 0, coalesced = 0, timeouts = 0, overlapped = 0;
  uint64_t acquire_us = 0, max_acquire_us = 0, readback_us = 0, max_readback_us = 0;
  uint64_t readbacks = 0;
  UINT width = 0, height = 0;

  static uint64_t Micros(Clock::duration duration) {
    return std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
  }

  bool Tick(Clock::time_point now) {
    if (!WindowsCaptureMetricsEnabled(now)) {
      if (start != Clock::time_point{}) *this = {};
      return false;
    }
    if (start == Clock::time_point{}) start = now;
    if (now - start >= std::chrono::seconds(2)) {
      LOG_INFO("Capture stages: width={} height={} presents={} coalesced={} timeouts={} "
               "acquire_us={} max_acquire_us={} readbacks={} readback_us={} "
               "max_readback_us={} overlapped={} window_ms={}",
               width, height, presents, coalesced, timeouts, acquire_us, max_acquire_us,
               readbacks, readback_us, max_readback_us, overlapped, Micros(now - start) / 1000);
      *this = {};
      start = now;
    }
    return true;
  }
};

}  // namespace crossdesk

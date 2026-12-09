#ifndef CROSSDESK_DISPLAY_READINESS_POLL_H_
#define CROSSDESK_DISPLAY_READINESS_POLL_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace crossdesk {

// A target often becomes available just after an installer process exits or
// a helper reports success. Probe more closely only during the first 250 ms:
// at most four extra checks per wait, then the existing four checks/second.
// Probe success and cancellation retain their existing ordering (even a zero
// timeout allows an immediate probe). Probe work can overrun a deadline, but
// sleeps are never scheduled beyond it.
template <typename Probe, typename Cancelled, typename Now, typename Sleep>
inline bool WaitForDisplayReadiness(uint32_t timeout_ms, Probe probe,
                                    Cancelled cancelled, Now now, Sleep sleep) {
  constexpr uint32_t kPollIntervalMs = 250;
  constexpr std::array<uint32_t, 5> kInitialOffsetsMs{
      25, 50, 100, 150, kPollIntervalMs};
  const uint64_t start = now();
  std::size_t next = 0;
  while (true) {
    if (probe()) return true;
    if (cancelled()) return false;
    const uint64_t elapsed = now() - start;
    if (elapsed >= timeout_ms) return false;

    while (next < kInitialOffsetsMs.size() &&
           kInitialOffsetsMs[next] <= elapsed) {
      ++next;
    }
    const uint64_t delay = next < kInitialOffsetsMs.size()
                               ? kInitialOffsetsMs[next++] - elapsed
                               : kPollIntervalMs;
    sleep(static_cast<uint32_t>((std::min)(delay, timeout_ms - elapsed)));
  }
}

}  // namespace crossdesk

#endif  // CROSSDESK_DISPLAY_READINESS_POLL_H_

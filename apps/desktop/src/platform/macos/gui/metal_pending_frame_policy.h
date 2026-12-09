#ifndef CROSSDESK_METAL_PENDING_FRAME_POLICY_H_
#define CROSSDESK_METAL_PENDING_FRAME_POLICY_H_

#include <cstddef>
#include <cstdint>

namespace crossdesk {

// Pending-frame selection policy for MacMetalVideoRenderer. Exposed as a pure
// helper so unit tests can exercise backpressure, age expiry, and burst
// absorption deterministically without a live CAMetalLayer.
struct MetalPendingFrameCandidate {
  std::size_t slot_index = 0;
  std::uint64_t sequence = 0;
  double age_ms = 0.0;
};

struct MetalPendingSelection {
  static constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);
  std::size_t selected_slot = kNoSlot;
  std::size_t replaced_slot = kNoSlot;
  bool has_remaining_pending = false;
};

// Evaluate age lazily. With one candidate there is nothing to replace, and
// prebound presentation/backpressure already requires the newest frame.
template <typename ReadAgeMs>
inline MetalPendingSelection SelectMetalPendingFrame(
    const MetalPendingFrameCandidate* candidates, std::size_t count,
    double drawable_wait_ms, bool prebound_drawable, ReadAgeMs read_age_ms) {
  // Tightly paired decode bursts (e.g. two 60 fps frames arriving within a few
  // milliseconds while the drawable pool is idle) present in order so neither
  // frame is dropped needlessly. When the compositor already backpressured
  // nextDrawable (>= 2 ms), when presenting on a VBlank-paced prebound
  // drawable, or when the older frame has already waited past 5 ms (below one
  // 120 Hz interval), jump straight to the newest frame and drop the stale one
  // so 120 fps streams cannot phase-lock one full frame behind.
  constexpr double kMaxPendingAgeMs = 5.0;
  constexpr double kBackpressureDrawableWaitMs = 2.0;
  MetalPendingSelection result;
  if (!candidates || count == 0) return result;
  std::size_t oldest = 0;
  std::size_t newest = 0;
  for (std::size_t i = 1; i < count; ++i) {
    if (candidates[i].sequence < candidates[oldest].sequence) oldest = i;
    if (candidates[i].sequence > candidates[newest].sequence) newest = i;
  }
  if (oldest == newest) {
    result.selected_slot = candidates[oldest].slot_index;
    result.has_remaining_pending = count > 1;
    return result;
  }
  const bool prefer_newest =
      prebound_drawable ||
      drawable_wait_ms >= kBackpressureDrawableWaitMs ||
      read_age_ms(candidates[oldest]) > kMaxPendingAgeMs;
  if (prefer_newest) {
    result.selected_slot = candidates[newest].slot_index;
    result.replaced_slot = candidates[oldest].slot_index;
  } else {
    result.selected_slot = candidates[oldest].slot_index;
  }
  // A second pass is needed only if neither selection nor replacement
  // consumed every pending candidate.
  result.has_remaining_pending = count > (prefer_newest ? 2U : 1U);
  return result;
}

inline MetalPendingSelection SelectMetalPendingFrame(
    const MetalPendingFrameCandidate* candidates, std::size_t count,
    double drawable_wait_ms, bool prebound_drawable) {
  return SelectMetalPendingFrame(
      candidates, count, drawable_wait_ms, prebound_drawable,
      [](const MetalPendingFrameCandidate& candidate) { return candidate.age_ms; });
}

}  // namespace crossdesk

#endif  // CROSSDESK_METAL_PENDING_FRAME_POLICY_H_

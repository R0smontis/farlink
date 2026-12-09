#include <atomic>
#include <cstdio>
#include <cstdlib>

#include "platform/macos/gui/metal_pending_frame_policy.h"

namespace {

using crossdesk::MetalPendingFrameCandidate;
using crossdesk::MetalPendingSelection;
using crossdesk::SelectMetalPendingFrame;

constexpr auto kNoSlot = MetalPendingSelection::kNoSlot;

void Check(bool condition, const char* label) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", label);
    std::exit(1);
  }
}

void CheckPick(const MetalPendingFrameCandidate* candidates, std::size_t count,
               double wait_ms, bool prebound, std::size_t selected,
               std::size_t replaced, bool remaining, int expected_age_reads) {
  int age_reads = 0;
  const auto pick = SelectMetalPendingFrame(
      candidates, count, wait_ms, prebound,
      [&](const MetalPendingFrameCandidate& candidate) {
        ++age_reads;
        return candidate.age_ms;
      });
  Check(pick.selected_slot == selected, "selected slot");
  Check(pick.replaced_slot == replaced, "replaced slot");
  Check(pick.has_remaining_pending == remaining, "remaining pending");
  Check(age_reads == expected_age_reads, "lazy age read count");
}

void CheckSubmissionOrdering() {
  const MetalPendingFrameCandidate one[] = {{2, 10, 1.0}};
  const MetalPendingFrameCandidate pair[] = {{2, 10, 2.0}, {1, 11, 0.1}};
  std::atomic<bool> queued{false};
  auto request = [&] { return !queued.exchange(true, std::memory_order_acq_rel); };
  auto begin_pass = [&] { queued.store(false, std::memory_order_release); };
  auto should_drain = [&](const MetalPendingSelection& pick) {
    return pick.has_remaining_pending && !queued.load(std::memory_order_acquire);
  };

  Check(request(), "first submission schedules a render pass");
  Check(!request(), "second submission before start coalesces");
  begin_pass();
  Check(should_drain(SelectMetalPendingFrame(pair, 2, 0.1, false)),
        "coalesced second candidate drains without another notification");

  Check(request(), "new batch schedules");
  begin_pass();
  Check(request(), "submission while worker is picking queues another pass");
  Check(!should_drain(SelectMetalPendingFrame(pair, 2, 0.1, false)),
        "do not duplicate a scheduled follow-up pass");

  begin_pass();
  const auto picked = SelectMetalPendingFrame(one, 1, 0.1, false);
  Check(request(), "submission after final selection queues another pass");
  Check(!should_drain(picked), "no inline replay of the selected frame");
  Check(queued.load(std::memory_order_acquire),
        "late submission remains queued through encode/commit");
}

}  // namespace

int main() {
  const MetalPendingFrameCandidate one[] = {{2, 10, 200.0}};
  const MetalPendingFrameCandidate pair[] = {{1, 11, 0.1}, {2, 10, 5.0}};
  const MetalPendingFrameCandidate expired[] = {{1, 11, 0.1}, {2, 10, 5.001}};

  CheckPick(nullptr, 0, 0.0, false, kNoSlot, kNoSlot, false, 0);
  CheckPick(one, 1, 0.0, false, 2, kNoSlot, false, 0);
  CheckPick(pair, 2, 1.999, false, 2, kNoSlot, true, 1);
  CheckPick(expired, 2, 1.999, false, 1, 2, false, 1);
  CheckPick(pair, 2, 2.0, false, 1, 2, false, 0);
  CheckPick(pair, 2, 0.0, true, 1, 2, false, 0);
  CheckSubmissionOrdering();

  std::puts("PASS: Metal pending-frame policy (including lazy clock and drain)");
}

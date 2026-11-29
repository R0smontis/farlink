/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-29
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LAN_ROUTE_H_
#define _LAN_ROUTE_H_

#include <chrono>

namespace crossdesk::lan::route {

// How long a physical candidate may take to open before the saved route
// continues. The saved route is already open and waiting for authentication,
// so a stale or unreachable discovery hint must not delay it noticeably.
inline constexpr std::chrono::milliseconds kProbeWindow{500};

// Use comparable TCP + TLS + WebSocket setup times, measured on the transport
// thread. Prefer the local path on a near tie to tolerate scheduler jitter.
inline bool CompetitivePhysicalPath(std::chrono::steady_clock::duration saved,
                                    std::chrono::steady_clock::duration physical) {
  return physical <= saved + std::chrono::milliseconds(10);
}

// Saved-device reconnect candidate lifecycle. Discovery decides which hint is
// fresh and physical; TLS decides whether the peer holds the saved endpoint's
// certificate (a mismatch closes the channel before Open). This small state
// machine only sequences those outcomes and guarantees the saved route is
// authenticated exactly once, whether the candidate is adopted, rejected,
// closed or too late.
class SavedProbe {
 public:
  enum class Action { Wait, Adopt, Continue, Fail };

  void Begin() { pending_ = true; saved_closed_ = false; }
  bool pending() const { return pending_; }

  // The saved channel closed while the candidate was still being verified.
  // Its certificate remains the trust anchor, so the candidate may still be
  // adopted; otherwise the reconnect has no trusted route left.
  Action SavedClosed() {
    if (!pending_) return Action::Fail;
    saved_closed_ = true;
    return Action::Wait;
  }

  // TLS pinning succeeded before this event; these are routing checks only.
  Action CandidateOpened(bool physical_lan, bool expected_address, bool late,
                         bool competitive) {
    if (!pending_) return Action::Fail;
    pending_ = false;
    if (!late && physical_lan && expected_address && (saved_closed_ || competitive))
      return Action::Adopt;
    return Unavailable();
  }
  Action CandidateClosed() {
    if (!pending_) return Action::Fail;
    pending_ = false;
    return Unavailable();
  }
  Action CandidateTimeout() {
    if (!pending_) return Action::Fail;
    pending_ = false;
    return Unavailable();
  }

 private:
  Action Unavailable() const {
    return saved_closed_ ? Action::Fail : Action::Continue;
  }

  bool pending_ = false, saved_closed_ = false;
};

}  // namespace crossdesk::lan::route

#endif

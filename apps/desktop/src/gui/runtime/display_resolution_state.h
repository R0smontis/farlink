/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_STATE_H_
#define _DISPLAY_RESOLUTION_STATE_H_

#include <display_resolution.h>
#include <chrono>

namespace crossdesk {

// Guarded by RemoteSession::display_resolution_mutex_. The current selection
// always comes from the host, never from an unacknowledged request.
struct DisplayResolutionState {
  std::vector<DisplayResolutionInfo> displays;
  DisplayResolutionChange requested;
  bool pending = false;
  bool failed = false;
  uint64_t request_tick = 0;
  using Clock = std::chrono::steady_clock;
  Clock::time_point topology_changed_at{};
  struct SourceRequest {
    int slot;
    std::string key;
    uint32_t id;
    Clock::time_point sent;
    std::optional<bool> accepted;
  };
  std::optional<SourceRequest> selecting;
  uint32_t source_request_id = 0;
  static constexpr auto kSourceTimeout = std::chrono::seconds(10);
  const char* source_error = "";

  // A decoded frame from before a slot rebind cannot identify the new screen.
  void ReplaceDisplays(std::vector<DisplayResolutionInfo> actual) {
    if (!std::equal(displays.begin(), displays.end(), actual.begin(), actual.end(),
        [](const auto& a, const auto& b) {
          return a.display_id == b.display_id && a.display_key == b.display_key &&
                 a.is_virtual == b.is_virtual && a.source_selectable == b.source_selectable;
        })) topology_changed_at = Clock::now();
    displays = std::move(actual);
    if (selecting && !HasSource(selecting->slot, selecting->key)) {
      selecting.reset();
      source_error = "display_replaced";
    }
  }

  bool HasSource(int slot, const std::string& key) const {
    return std::any_of(displays.begin(), displays.end(), [&](const auto& d) {
      return d.display_id == slot && d.display_key == key && d.source_selectable;
    });
  }

  uint32_t BeginSource(int slot, const std::string& key, Clock::time_point now) {
    if (!HasSource(slot, key)) return 0;
    if (++source_request_id == 0) ++source_request_id;
    selecting = SourceRequest{slot, key, source_request_id, now, std::nullopt};
    source_error = "";
    return source_request_id;
  }

  void AcknowledgeSource(const DisplayResolutionChange& reply, Clock::time_point now) {
    if (selecting && selecting->id == reply.request_id && selecting->slot == reply.display_id &&
        selecting->key == reply.display_key && !selecting->accepted.has_value() &&
        now <= selecting->sent + kSourceTimeout)
      selecting->accepted = reply.accepted;
  }

  // A successful send is not a successful switch. Only remember the slot
  // after a subsequent decoder callback on that native output.
  std::optional<int> ObserveSource(std::optional<size_t> received_slot,
                                  Clock::time_point frame_at, Clock::time_point now) {
    if (!selecting) return std::nullopt;
    std::optional<int> confirmed;
    if (selecting->accepted == false)
      source_error = "display_rejected";
    else if (selecting->accepted == true && received_slot == size_t(selecting->slot) &&
             frame_at >= std::max(topology_changed_at, selecting->sent) &&
             frame_at <= selecting->sent + kSourceTimeout)
      confirmed = selecting->slot;
    else if (now - selecting->sent >= kSourceTimeout)
      source_error = "display_unconfirmed";
    else
      return std::nullopt;
    selecting.reset();
    return confirmed;
  }

  bool Begin(const DisplayResolutionChange &selection, uint64_t now) {
    if (pending)
      return false;
    for (const auto &display : displays) {
      if (!SupportsDisplayResolution(display, selection))
        continue;
      if (display.current == selection.resolution)
        return false;
      uint32_t next = requested.request_id + 1;
      if (next == 0)
        next = 1;
      requested = {display.display_id, display.display_key,
                   selection.resolution, next, false};
      pending = true;
      failed = false;
      request_tick = now;
      return true;
    }
    return false;
  }

  bool Complete(const DisplayResolutionChange &response,
                std::vector<DisplayResolutionInfo> actual) {
    if (response.request_id != requested.request_id ||
        response.display_id != requested.display_id ||
        response.display_key != requested.display_key ||
        !(response.resolution == requested.resolution))
      return false;
    ReplaceDisplays(std::move(actual));
    pending = false;
    failed = !response.accepted;
    if (response.accepted) {
      const auto found = std::find_if(
          displays.begin(), displays.end(), [&](const auto &display) {
            return display.display_id == response.display_id &&
                   display.display_key == response.display_key &&
                   display.current == response.resolution;
          });
      failed = found == displays.end();
    }
    return !failed;
  }

  void Expire(uint64_t now) {
    if (pending && now - request_tick >= 10000) {
      pending = false;
      failed = true;
    }
  }
};

// Initial host information can arrive before Connected. Consume it only once
// per connection, and let legacy controllers without metadata start after a
// bounded wait. Late metadata can still apply the remembered selection.
struct DisplayResolutionStartup {
  bool connected = false;
  bool received = false;
  bool applied = false;
  uint64_t deadline = 0;
  std::vector<DisplayResolutionPreference> preferences;

  void Begin(uint64_t now) {
    if (connected) return;
    connected = true;
    deadline = now + 2000;
  }

  void Receive(std::vector<DisplayResolutionPreference> values) {
    if (received) return;
    preferences = std::move(values);
    received = true;
  }

  bool NeedsApply() const { return connected && received && !applied; }

  template <typename ReadClock>
  bool ReadyWithClock(ReadClock read_clock) const {
    return !connected || applied || (!received && read_clock() >= deadline);
  }

  bool Ready(uint64_t now) const {
    return ReadyWithClock([now] { return now; });
  }
};

} // namespace crossdesk

#endif

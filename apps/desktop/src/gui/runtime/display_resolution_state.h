/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_RESOLUTION_STATE_H_
#define _DISPLAY_RESOLUTION_STATE_H_

#include <display_resolution.h>
#include <atomic>
#include <chrono>
#include <map>

namespace crossdesk {

// Guarded by RemoteSession::display_resolution_mutex_. The current selection
// always comes from the host, never from an unacknowledged request.
struct DisplayResolutionState {
  std::vector<DisplayResolutionInfo> displays;
  // FFI actions can outlive the dialog that created them. A reconnect,
  // including one reusing the same peer ID and slot, gets a new binding.
  inline static std::atomic<uint64_t> next_binding{0};
  uint64_t binding = ++next_binding;
  uint64_t revision = 0;
  static uint32_t NextRequestId() {
    static std::atomic<uint32_t> next{0};
    const auto id = ++next;
    return id ? id : ++next;
  }
  DisplayResolutionChange requested;
  bool pending = false;
  bool failed = false;
  uint64_t request_tick = 0;
  bool remember_requested = true;
  std::optional<DisplayResolution> requested_follow_pixels;
  std::optional<DisplayResolutionChange> follow;
  DisplayResolution follow_local_size;
  const char* follow_error = "";
  struct RestoredMode {
    std::string key;
    DisplayResolution mode;
    int scale_percent;
  };
  std::map<int, RestoredMode> restored_modes;
  bool mode_restore_supported = false;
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
  bool virtual_supported = false;
  uint8_t virtual_limit = 0;  // Zero for hosts without a negotiated limit.
  std::vector<SessionVirtualMode> virtual_modes;
  std::string virtual_key;
  std::vector<std::string> virtual_keys;
  struct VirtualRequest {
    uint32_t id;
    bool create;
    Clock::time_point sent;
    std::string key;
  };
  std::optional<VirtualRequest> virtual_request;
  const char* virtual_error = "";
  static constexpr auto kSourceTimeout = std::chrono::seconds(10);
  // A Windows host may wait 30 s for its driver helper before it replies.
  static constexpr auto kVirtualCreateTimeout = std::chrono::seconds(35);
  const char* source_error = "";

  // A decoded frame from before a slot rebind cannot identify the new screen.
  void ReplaceDisplays(std::vector<DisplayResolutionInfo> actual) {
    if (!std::equal(displays.begin(), displays.end(), actual.begin(), actual.end(),
        [](const auto& a, const auto& b) {
          return a.display_id == b.display_id && a.display_key == b.display_key &&
                 a.is_virtual == b.is_virtual && a.source_selectable == b.source_selectable;
        })) {
      ++revision;
      topology_changed_at = Clock::now();
    }
    displays = std::move(actual);
    if (follow && !HasModeTarget(*follow)) follow.reset();
    for (auto it = restored_modes.begin(); it != restored_modes.end();) {
      // A lambda cannot capture a structured binding before C++20.
      const auto& slot = it->first;
      const auto& restored = it->second;
      const bool unchanged = std::any_of(displays.begin(), displays.end(), [&](const auto& d) {
        return d.display_id == slot && d.display_key == restored.key &&
               d.current == restored.mode && d.scale_percent == restored.scale_percent;
      });
      if (unchanged) ++it;
      else it = restored_modes.erase(it);
    }
    if (pending && !HasModeTarget(requested)) FailMode("display_replaced");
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

  bool HasModeTarget(const DisplayResolutionChange& target) const {
    return std::any_of(displays.begin(), displays.end(), [&](const auto& display) {
      return display.display_id == target.display_id && display.display_key == target.display_key;
    });
  }

  uint32_t BeginSource(int slot, const std::string& key, Clock::time_point now) {
    if (!HasSource(slot, key)) return 0;
    const auto id = NextRequestId();
    selecting = SourceRequest{slot, key, id, now, std::nullopt};
    StopFollowing();
    source_error = "";
    return id;
  }

  void StopFollowing() {
    follow.reset();
    follow_error = "";
  }

  void FailMode(const char* follow_failure) {
    pending = false;
    failed = true;
    if (requested_follow_pixels) {
      follow.reset();
      follow_error = follow_failure;
    }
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
             frame_at > std::max(topology_changed_at, selecting->sent) &&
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
      const bool same_screen = display.display_id == selection.display_id &&
                               display.display_key == selection.display_key;
      if (selection.restore ? !mode_restore_supported || !same_screen
                            : !SupportsDisplayResolution(display, selection))
        continue;
      if (!selection.restore && DisplayChangeApplied(display, selection))
        return false;
      const auto next = NextRequestId();
      requested = {display.display_id, display.display_key,
                   selection.resolution, next, false, selection.scale_percent,
                   selection.refresh_hz, selection.restore};
      remember_requested = !selection.restore && !selection.scale_percent &&
                           !selection.refresh_hz && display.is_virtual != true;
      requested_follow_pixels.reset();
      pending = true;
      failed = false;
      request_tick = now;
      return true;
    }
    return false;
  }

  bool Complete(const DisplayResolutionChange &response,
                std::vector<DisplayResolutionInfo> actual) {
    if (!pending || response.request_id != requested.request_id ||
        response.display_id != requested.display_id ||
        response.display_key != requested.display_key ||
        response.scale_percent != requested.scale_percent ||
        response.refresh_hz != requested.refresh_hz ||
        response.restore != requested.restore ||
        !(response.resolution == requested.resolution))
      return false;
    ReplaceDisplays(std::move(actual));
    if (!pending) return false;  // The receipt retired its own display binding.
    const auto found = std::find_if(displays.begin(), displays.end(), [&](const auto& display) {
      if (response.restore)
        return display.display_id == response.display_id && display.display_key == response.display_key;
      if (!DisplayChangeApplied(display, response)) return false;
      if (!requested_follow_pixels) return true;
      const auto mode = std::find(display.modes.begin(), display.modes.end(), display.current);
      return mode != display.modes.end() &&
          DisplayModePixels(display, size_t(mode - display.modes.begin())) == *requested_follow_pixels;
    });
    if (!response.accepted || found == displays.end()) {
      FailMode("display_follow_rejected");
      return false;
    }
    pending = false;
    failed = false;
    if (response.restore)
      restored_modes.insert_or_assign(response.display_id,
          RestoredMode{response.display_key, found->current, found->scale_percent});
    return true;
  }
  void ExpireVirtual(Clock::time_point now) {
    if (!virtual_request) return;
    const std::chrono::seconds timeout =
        virtual_request->create ? kVirtualCreateTimeout : kSourceTimeout;
    if (now - virtual_request->sent < timeout) return;
    virtual_request.reset();
    virtual_error = "virtual_unconfirmed";
  }

  void CompleteVirtual(uint32_t id, bool create, bool accepted, const std::string& key,
                       Clock::time_point now) {
    ExpireVirtual(now);
    const bool confirmed = accepted && (!create || !key.empty());
    if (id == 0) {
      if (!create || !confirmed) return;
    } else {
      if (!virtual_request || virtual_request->id != id || virtual_request->create != create ||
          (!create && key != virtual_request->key)) return;
      virtual_request.reset();
      virtual_error = confirmed ? "" : "virtual_rejected";
    }
    if (confirmed) {
      if (create) {
        if (std::find(virtual_keys.begin(), virtual_keys.end(), key) == virtual_keys.end()) {
          if (virtual_keys.size() >= kSessionVirtualDisplayLimit) return;
          virtual_keys.push_back(key);
        }
        virtual_key = key;
      } else {
        virtual_keys.erase(
            std::remove(virtual_keys.begin(), virtual_keys.end(), key),
            virtual_keys.end());
        virtual_key = virtual_keys.empty() ? std::string{} : virtual_keys.back();
      }
    }
  }


  void Expire(uint64_t now) {
    if (pending && now - request_tick >= 10000)
      FailMode("display_follow_unconfirmed");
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

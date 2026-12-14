/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-16
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _CURSOR_PRESENTATION_H_
#define _CURSOR_PRESENTATION_H_

#include <remote_action.h>

#include <cstdint>
#include <optional>

namespace crossdesk {

// Neither motion nor a heartbeat changes the controller's cursor artwork.
// The image hash covers the pixels, dimensions, hotspot and display scale.
inline bool SameCursorAppearance(const CursorState& a, const CursorState& b) {
  return a.visible == b.visible && a.shape == b.shape &&
         a.render_mode == b.render_mode && a.hidden_reason == b.hidden_reason &&
         a.image_hash == b.image_hash;
}

inline bool CursorHiddenByHost(const CursorState& state) {
  return state.render_mode == CursorRenderMode::hidden &&
         state.hidden_reason != CursorHiddenReason::no_pointing_device;
}

// All times use one monotonic millisecond clock. The owning session's cursor
// mutex protects this policy from the transport and UI threads.
class CursorPresentation {
 public:
  static constexpr uint64_t kStateTimeoutMs = 1500;  // Three 500ms heartbeats.
  static constexpr uint64_t kInputActivityMs = 1500;

  void Observe(const CursorState& state, uint64_t now) {
    if (state.render_mode == CursorRenderMode::unknown) {
      // Keep the first unavailable time for the existing locator policy.
      if (!unavailable_since_) unavailable_since_ = now;
      return;
    }
    unavailable_since_.reset();
    sampled_at_ = now;
    const bool separate =
        state.render_mode == CursorRenderMode::separate ||
        (state.render_mode == CursorRenderMode::legacy && state.visible);
    system_hidden_ = state.render_mode == CursorRenderMode::hidden &&
                     state.hidden_reason == CursorHiddenReason::system_hidden;
    if (separate) {
      mac_locator_allowed_ = state.shape != RemoteCursorShape::none;
    } else if (!system_hidden_) {
      // Embedded cursors and other hiding policies end the separate-cursor
      // history. A later system_hidden sample must not revive that overlay.
      mac_locator_allowed_ = false;
    }
    // Old senders cannot distinguish embedded from hidden. Only explicit
    // metadata from a new sender can establish the no-device compatibility
    // case.
    no_device_ = state.render_mode == CursorRenderMode::hidden &&
                 state.hidden_reason == CursorHiddenReason::no_pointing_device;
    held_shape_ = separate ? state.shape : RemoteCursorShape::none;
    if (held_shape_ != RemoteCursorShape::none) {
      last_visible_shape_ = held_shape_;
    }
    if (!no_device_) fallback_engaged_ = false;
  }

  void NoteInput(uint64_t now) { last_input_ = now; }

  RemoteCursorShape Resolve(uint64_t now, HostPlatform remote_platform) {
    if (!sampled_at_ && !unavailable_since_) return RemoteCursorShape::default_cursor;

    // macOS can keep its system cursor hidden after typing even while remote
    // mouse events move it. Keep a previously separate desktop locator across
    // those heartbeats; the video has no pointer to fall back to. On a new
    // connection, use an arrow until the first visible shape arrives. The
    // protocol cannot distinguish typing from other system_hidden cases;
    // restrict this policy to identified Mac hosts and stop on any explicit
    // embedded cursor or other hiding policy.
    if (remote_platform == HostPlatform::MacOS && system_hidden_ &&
        mac_locator_allowed_) {
      return last_visible_shape_;
    }

    const bool recent_input =
        last_input_ && now - *last_input_ < kInputActivityMs;
    const auto last = unavailable_since_ ? *unavailable_since_ : *sampled_at_;
    const bool can_recover = now - last >= kStateTimeoutMs || (!unavailable_since_ && no_device_);
    if (can_recover && recent_input) {
      fallback_engaged_ = true;
    }
    // Once needed, retain the locator while idle until a good non-compatibility
    // sample arrives. Otherwise it would blink off whenever input pauses.
    return fallback_engaged_ ? last_visible_shape_ : held_shape_;
  }

  bool HasFreshSample(uint64_t now) const {
    return sampled_at_ && now - *sampled_at_ < kStateTimeoutMs;
  }

  // Windows capture reports whether the sampled frame actually contains
  // the cursor. An embedding-mode ACK configures input, but is not proof
  // that the current picture has a cursor. Use an arrow until frame cursor
  // state is known, and again when that information stops arriving.
  RemoteCursorShape ResolveForWindowsStream(uint64_t now, HostPlatform remote_platform) {
    return HasFreshSample(now) ? Resolve(now, remote_platform)
                               : RemoteCursorShape::default_cursor;
  }

 private:
  bool system_hidden_ = false;
  bool mac_locator_allowed_ = true;
  bool no_device_ = false;
  bool fallback_engaged_ = false;
  std::optional<uint64_t> sampled_at_;
  std::optional<uint64_t> unavailable_since_;
  std::optional<uint64_t> last_input_;
  RemoteCursorShape held_shape_ = RemoteCursorShape::default_cursor;
  RemoteCursorShape last_visible_shape_ = RemoteCursorShape::default_cursor;
};

}  // namespace crossdesk

#endif

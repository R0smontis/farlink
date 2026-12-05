/*
 * Copyright (c) 2026 Farlink Contributors.
 */

#ifndef CROSSDESK_PLATFORM_MACOS_GUI_MACOS_TRACKPAD_BRIDGE_H_
#define CROSSDESK_PLATFORM_MACOS_GUI_MACOS_TRACKPAD_BRIDGE_H_

#include <functional>
#include <memory>

namespace crossdesk {

// Native AppKit trackpad gesture adapter for one macOS StreamWindow.
// Intercepts NSEventTypeMagnify (pinch-to-zoom), NSEventTypeSmartMagnify
// (two-finger double-tap), NSEventTypeSwipe (three-finger horizontal back/fwd),
// and monitors NSEventTypeScrollWheel momentum phase so stale momentum never
// leaks across clicks, menus, mode switches, or focus loss.
class MacTrackpadBridge {
 public:
  enum class PinchPhase { kBegin = 0, kChanged = 1, kEnd = 2 };

  struct Callbacks {
    std::function<bool()> is_controlling;
    std::function<bool()> is_watch_mode;
    std::function<bool()> is_game_mode;
    std::function<bool()> pinch_zoom_enabled;
    std::function<void(float factor, float x, float y)> on_watch_zoom;
    std::function<void(float x, float y)> on_watch_smart_magnify;
    std::function<void(PinchPhase phase, double magnification_delta, float x,
                       float y)>
        on_control_pinch;
    // direction: -1 = navigate back, +1 = navigate forward.
    std::function<void(int direction)> on_control_swipe_horizontal;
  };

  MacTrackpadBridge();
  ~MacTrackpadBridge();

  MacTrackpadBridge(const MacTrackpadBridge&) = delete;
  MacTrackpadBridge& operator=(const MacTrackpadBridge&) = delete;

  void Attach(void* appkit_view, Callbacks callbacks);
  void Detach();
  void SetVideoSurfaceRect(float x, float y, float width, float height);

  // Suppresses remaining trackpad momentum scroll events from the current
  // inertia coast (called on mouse press, menu open, watch/control toggle, or
  // focus loss). Automatically clears on the next fresh touch scroll gesture.
  void SuppressMomentumScroll();

  // Ends any active pinch gesture cleanly (guaranteed Ctrl/Cmd release).
  void CancelActivePinch();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace crossdesk

#endif  // CROSSDESK_PLATFORM_MACOS_GUI_MACOS_TRACKPAD_BRIDGE_H_

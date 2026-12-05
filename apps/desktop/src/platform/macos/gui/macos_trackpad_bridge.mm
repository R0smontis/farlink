/*
 * Copyright (c) 2026 Farlink Contributors.
 */

#include "platform/macos/gui/macos_trackpad_bridge.h"

#if defined(__APPLE__)

#import <AppKit/AppKit.h>

#include <algorithm>
#include <cmath>

namespace crossdesk {

struct MacTrackpadBridge::Impl {
  NSView* view = nil;
  NSWindow* window = nil;
  id event_monitor = nil;
  id resign_observer = nil;
  id close_observer = nil;
  Callbacks callbacks;

  bool video_rect_valid = false;
  float video_x = 0.0f;
  float video_y = 0.0f;
  float video_w = 0.0f;
  float video_h = 0.0f;

  bool suppress_momentum = false;
  bool pinch_active = false;

  ~Impl() { Detach(); }

  bool EventPointInVideo(NSEvent* event, float* out_x, float* out_y) const {
    if (!view || !window || !video_rect_valid || video_w <= 0.0f ||
        video_h <= 0.0f) {
      return false;
    }
    const NSPoint view_pt = [view convertPoint:event.locationInWindow fromView:nil];
    const NSRect bounds = view.bounds;
    const CGFloat x = view_pt.x - bounds.origin.x;
    const CGFloat y = view.isFlipped
                          ? (view_pt.y - bounds.origin.y)
                          : (bounds.size.height - (view_pt.y - bounds.origin.y));
    if (x < video_x || x > video_x + video_w || y < video_y ||
        y > video_y + video_h) {
      return false;
    }
    if (out_x) *out_x = static_cast<float>(x - video_x);
    if (out_y) *out_y = static_cast<float>(y - video_y);
    return true;
  }

  void CancelActivePinch() {
    if (!pinch_active) return;
    pinch_active = false;
    if (callbacks.on_control_pinch) {
      callbacks.on_control_pinch(PinchPhase::kEnd, 0.0, 0.0f, 0.0f);
    }
  }

  void Detach() {
    @autoreleasepool {
      CancelActivePinch();
      suppress_momentum = false;
      if (event_monitor) {
        [NSEvent removeMonitor:event_monitor];
        event_monitor = nil;
      }
      if (resign_observer) {
        [[NSNotificationCenter defaultCenter] removeObserver:resign_observer];
        resign_observer = nil;
      }
      if (close_observer) {
        [[NSNotificationCenter defaultCenter] removeObserver:close_observer];
        close_observer = nil;
      }
      view = nil;
      window = nil;
      callbacks = {};
    }
  }
};

MacTrackpadBridge::MacTrackpadBridge() : impl_(std::make_unique<Impl>()) {}
MacTrackpadBridge::~MacTrackpadBridge() = default;

void MacTrackpadBridge::Attach(void* appkit_view, Callbacks callbacks) {
  if (!appkit_view) return;
  @autoreleasepool {
    NSView* view = (__bridge NSView*)appkit_view;
    NSWindow* window = view.window;
    if (!window) return;
    if (impl_->view == view && impl_->window == window && impl_->event_monitor) {
      impl_->callbacks = std::move(callbacks);
      return;
    }
    impl_->Detach();
    impl_->view = view;
    impl_->window = window;
    impl_->callbacks = std::move(callbacks);

    Impl* raw = impl_.get();
    const NSEventMask mask = NSEventMaskMagnify | NSEventMaskSmartMagnify |
                             NSEventMaskSwipe | NSEventMaskScrollWheel;
    impl_->event_monitor = [NSEvent
        addLocalMonitorForEventsMatchingMask:mask
                                     handler:^NSEvent*(NSEvent* event) {
                                       if (event.window != raw->window) {
                                         return event;
                                       }
                                       if (raw->callbacks.is_game_mode &&
                                           raw->callbacks.is_game_mode()) {
                                         raw->CancelActivePinch();
                                         return event;
                                       }

                                       const NSEventType type = event.type;
                                       if (type == NSEventTypeScrollWheel) {
                                         const NSEventPhase phase = event.phase;
                                         const NSEventPhase momentum =
                                             event.momentumPhase;
                                         if (phase == NSEventPhaseBegan ||
                                             phase == NSEventPhaseMayBegin) {
                                           raw->suppress_momentum = false;
                                         }
                                         if (raw->suppress_momentum &&
                                             momentum != NSEventPhaseNone) {
                                           if (momentum == NSEventPhaseEnded ||
                                               momentum == NSEventPhaseCancelled) {
                                             raw->suppress_momentum = false;
                                           }
                                           return nil;
                                         }
                                         return event;
                                       }

                                       float vx = 0.0f, vy = 0.0f;
                                       if (!raw->EventPointInVideo(event, &vx,
                                                                   &vy)) {
                                         if (type == NSEventTypeMagnify &&
                                             (event.phase == NSEventPhaseEnded ||
                                              event.phase == NSEventPhaseCancelled)) {
                                           raw->CancelActivePinch();
                                         }
                                         return event;
                                       }

                                       if (type == NSEventTypeMagnify) {
                                         const bool watch =
                                             raw->callbacks.is_watch_mode &&
                                             raw->callbacks.is_watch_mode();
                                         if (watch) {
                                           raw->CancelActivePinch();
                                           const double mag = event.magnification;
                                           if (std::isfinite(mag) &&
                                               std::abs(mag) > 1e-4 &&
                                               raw->callbacks.on_watch_zoom) {
                                             const float factor =
                                                 static_cast<float>(std::clamp(
                                                     1.0 + mag, 0.5, 2.0));
                                             raw->callbacks.on_watch_zoom(
                                                 factor, vx, vy);
                                           }
                                           return nil;
                                         }

                                         const bool controlling =
                                             raw->callbacks.is_controlling &&
                                             raw->callbacks.is_controlling();
                                         const bool pinch_enabled =
                                             !raw->callbacks.pinch_zoom_enabled ||
                                             raw->callbacks.pinch_zoom_enabled();
                                         if (!controlling || !pinch_enabled) {
                                           raw->CancelActivePinch();
                                           return event;
                                         }

                                         PinchPhase p = PinchPhase::kChanged;
                                         if (event.phase == NSEventPhaseBegan) {
                                           p = PinchPhase::kBegin;
                                           raw->pinch_active = true;
                                         } else if (event.phase ==
                                                        NSEventPhaseEnded ||
                                                    event.phase ==
                                                        NSEventPhaseCancelled) {
                                           p = PinchPhase::kEnd;
                                           raw->pinch_active = false;
                                         } else {
                                           raw->pinch_active = true;
                                         }
                                         if (raw->callbacks.on_control_pinch) {
                                           raw->callbacks.on_control_pinch(
                                               p, event.magnification, vx, vy);
                                         }
                                         return nil;
                                       }

                                       if (type == NSEventTypeSmartMagnify) {
                                         const bool watch =
                                             raw->callbacks.is_watch_mode &&
                                             raw->callbacks.is_watch_mode();
                                         if (watch &&
                                             raw->callbacks.on_watch_smart_magnify) {
                                           raw->callbacks.on_watch_smart_magnify(
                                               vx, vy);
                                           return nil;
                                         }
                                         return event;
                                       }

                                       if (type == NSEventTypeSwipe) {
                                         const bool controlling =
                                             raw->callbacks.is_controlling &&
                                             raw->callbacks.is_controlling();
                                         if (controlling &&
                                             raw->callbacks
                                                 .on_control_swipe_horizontal) {
                                           const CGFloat dx = event.deltaX;
                                           if (dx > 0.5) {
                                             raw->callbacks
                                                 .on_control_swipe_horizontal(-1);
                                             return nil;
                                           }
                                           if (dx < -0.5) {
                                             raw->callbacks
                                                 .on_control_swipe_horizontal(1);
                                             return nil;
                                           }
                                         }
                                         return event;
                                       }

                                       return event;
                                     }];

    impl_->resign_observer = [[NSNotificationCenter defaultCenter]
        addObserverForName:NSWindowDidResignKeyNotification
                    object:window
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification*) {
                  raw->suppress_momentum = true;
                  raw->CancelActivePinch();
                }];
    impl_->close_observer = [[NSNotificationCenter defaultCenter]
        addObserverForName:NSWindowWillCloseNotification
                    object:window
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification*) {
                  raw->suppress_momentum = true;
                  raw->CancelActivePinch();
                }];
  }
}

void MacTrackpadBridge::Detach() { impl_->Detach(); }

void MacTrackpadBridge::SetVideoSurfaceRect(float x, float y, float width,
                                            float height) {
  impl_->video_x = x;
  impl_->video_y = y;
  impl_->video_w = width;
  impl_->video_h = height;
  impl_->video_rect_valid = width > 0.0f && height > 0.0f;
}

void MacTrackpadBridge::SuppressMomentumScroll() {
  impl_->suppress_momentum = true;
}

void MacTrackpadBridge::CancelActivePinch() { impl_->CancelActivePinch(); }

}  // namespace crossdesk

#endif

/*
 * Copyright (c) 2026 Farlink Contributors.
 */

#include "platform/macos/gui/macos_cursor_sync.h"

#if defined(__APPLE__)

#import <AppKit/AppKit.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <unordered_map>

namespace crossdesk {
namespace {

constexpr std::size_t kMaxCachedMacCursors = 64;

NSCursor* InvisibleMacCursor() {
  static NSCursor* cursor = [] {
    NSImage* image = [[NSImage alloc] initWithSize:NSMakeSize(1, 1)];
    [image lockFocus];
    [[NSColor clearColor] set];
    NSRectFill(NSMakeRect(0, 0, 1, 1));
    [image unlockFocus];
    return [[NSCursor alloc] initWithImage:image hotSpot:NSZeroPoint];
  }();
  return cursor;
}

NSCursor* StandardMacCursorForShape(RemoteCursorShape shape) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  switch (shape) {
    case RemoteCursorShape::none:
      return InvisibleMacCursor();
    case RemoteCursorShape::pointer:
      return NSCursor.pointingHandCursor;
    case RemoteCursorShape::crosshair:
      return NSCursor.crosshairCursor;
    case RemoteCursorShape::text:
      return NSCursor.IBeamCursor;
    case RemoteCursorShape::alias:
      return NSCursor.dragLinkCursor;
    case RemoteCursorShape::copy:
      return NSCursor.dragCopyCursor;
    case RemoteCursorShape::no_drop:
    case RemoteCursorShape::not_allowed:
      return NSCursor.operationNotAllowedCursor;
    case RemoteCursorShape::grab:
      return NSCursor.openHandCursor;
    case RemoteCursorShape::grabbing:
    case RemoteCursorShape::move:
      return NSCursor.closedHandCursor;
    case RemoteCursorShape::col_resize:
    case RemoteCursorShape::ew_resize:
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
      if (@available(macOS 15.0, *)) {
        return [NSCursor
            frameResizeCursorFromPosition:NSCursorFrameResizePositionLeft
                             inDirections:NSCursorFrameResizeDirectionsAll];
      }
#endif
      return NSCursor.resizeLeftRightCursor;
    case RemoteCursorShape::row_resize:
    case RemoteCursorShape::ns_resize:
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
      if (@available(macOS 15.0, *)) {
        return [NSCursor
            frameResizeCursorFromPosition:NSCursorFrameResizePositionTop
                             inDirections:NSCursorFrameResizeDirectionsAll];
      }
#endif
      return NSCursor.resizeUpDownCursor;
    case RemoteCursorShape::n_resize:
      return NSCursor.resizeUpCursor;
    case RemoteCursorShape::e_resize:
      return NSCursor.resizeRightCursor;
    case RemoteCursorShape::s_resize:
      return NSCursor.resizeDownCursor;
    case RemoteCursorShape::w_resize:
      return NSCursor.resizeLeftCursor;
    case RemoteCursorShape::ne_resize:
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
      if (@available(macOS 15.0, *)) {
        return [NSCursor
            frameResizeCursorFromPosition:NSCursorFrameResizePositionTopRight
                             inDirections:NSCursorFrameResizeDirectionsOutward];
      }
#endif
      return NSCursor.resizeLeftRightCursor;
    case RemoteCursorShape::sw_resize:
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
      if (@available(macOS 15.0, *)) {
        return [NSCursor
            frameResizeCursorFromPosition:NSCursorFrameResizePositionBottomLeft
                             inDirections:NSCursorFrameResizeDirectionsOutward];
      }
#endif
      return NSCursor.resizeLeftRightCursor;
    case RemoteCursorShape::nesw_resize:
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
      if (@available(macOS 15.0, *)) {
        return [NSCursor
            frameResizeCursorFromPosition:NSCursorFrameResizePositionTopRight
                             inDirections:NSCursorFrameResizeDirectionsAll];
      }
#endif
      return NSCursor.resizeLeftRightCursor;
    case RemoteCursorShape::nw_resize:
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
      if (@available(macOS 15.0, *)) {
        return [NSCursor
            frameResizeCursorFromPosition:NSCursorFrameResizePositionTopLeft
                             inDirections:NSCursorFrameResizeDirectionsOutward];
      }
#endif
      return NSCursor.resizeLeftRightCursor;
    case RemoteCursorShape::se_resize:
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
      if (@available(macOS 15.0, *)) {
        return [NSCursor
            frameResizeCursorFromPosition:NSCursorFrameResizePositionBottomRight
                             inDirections:NSCursorFrameResizeDirectionsOutward];
      }
#endif
      return NSCursor.resizeLeftRightCursor;
    case RemoteCursorShape::nwse_resize:
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
      if (@available(macOS 15.0, *)) {
        return [NSCursor
            frameResizeCursorFromPosition:NSCursorFrameResizePositionTopLeft
                             inDirections:NSCursorFrameResizeDirectionsAll];
      }
#endif
      return NSCursor.resizeLeftRightCursor;
    case RemoteCursorShape::help:
    case RemoteCursorShape::progress:
    case RemoteCursorShape::wait:
    case RemoteCursorShape::default_cursor:
    default:
      return NSCursor.arrowCursor;
  }
#pragma clang diagnostic pop
}

NSCursor* CreateMacCursorFromRgba(uint16_t width, uint16_t height,
                                  int16_t hotspot_x, int16_t hotspot_y,
                                  float scale, const uint8_t* rgba,
                                  std::size_t rgba_size) {
  if (!rgba || width == 0 || height == 0 ||
      rgba_size != static_cast<std::size_t>(width) * height * 4) {
    return nil;
  }
  const float effective_scale =
      (std::isfinite(scale) && scale >= 0.25f && scale <= 8.0f) ? scale : 1.0f;

  NSBitmapImageRep* rep = [[NSBitmapImageRep alloc]
      initWithBitmapDataPlanes:nullptr
                    pixelsWide:width
                    pixelsHigh:height
                 bitsPerSample:8
               samplesPerPixel:4
                      hasAlpha:YES
                      isPlanar:NO
                colorSpaceName:NSDeviceRGBColorSpace
                  bitmapFormat:NSBitmapFormatAlphaNonpremultiplied
                   bytesPerRow:static_cast<NSInteger>(width) * 4
                  bitsPerPixel:32];
  if (!rep || !rep.bitmapData) return nil;
  std::memcpy(rep.bitmapData, rgba, rgba_size);

  const CGFloat logical_w =
      std::max<CGFloat>(1.0, static_cast<CGFloat>(width) / effective_scale);
  const CGFloat logical_h =
      std::max<CGFloat>(1.0, static_cast<CGFloat>(height) / effective_scale);
  NSImage* image = [[NSImage alloc] initWithSize:NSMakeSize(logical_w, logical_h)];
  [image addRepresentation:rep];

  const CGFloat hot_x = std::clamp<CGFloat>(
      static_cast<CGFloat>(hotspot_x) / effective_scale, 0.0, logical_w);
  const CGFloat hot_y = std::clamp<CGFloat>(
      static_cast<CGFloat>(hotspot_y) / effective_scale, 0.0, logical_h);
  return [[NSCursor alloc] initWithImage:image hotSpot:NSMakePoint(hot_x, hot_y)];
}

}  // namespace

bool MacNativePointerPosition(void* appkit_view, float* out_x, float* out_y) {
  if (!appkit_view || !out_x || !out_y) return false;
  @autoreleasepool {
    NSView* view = (__bridge NSView*)appkit_view;
    NSWindow* window = view.window;
    if (!window || !window.isVisible || window.isMiniaturized) return false;
    const NSPoint screen_pt = NSEvent.mouseLocation;
    const NSInteger top_window =
        [NSWindow windowNumberAtPoint:screen_pt belowWindowWithWindowNumber:0];
    if (top_window != window.windowNumber) return false;
    const NSPoint window_pt = [window convertPointFromScreen:screen_pt];
    const NSPoint view_pt = [view convertPoint:window_pt fromView:nil];
    const NSRect bounds = view.bounds;
    if (!NSPointInRect(view_pt, bounds)) return false;
    const CGFloat x = view_pt.x - bounds.origin.x;
    const CGFloat y = view.isFlipped
                          ? (view_pt.y - bounds.origin.y)
                          : (bounds.size.height - (view_pt.y - bounds.origin.y));
    *out_x = static_cast<float>(x);
    *out_y = static_cast<float>(y);
    return true;
  }
}

struct MacCursorSync::Impl {
  NSView* view = nil;
  NSWindow* window = nil;
  id event_monitor = nil;
  id resign_observer = nil;

  bool video_rect_valid = false;
  float video_x = 0.0f;
  float video_y = 0.0f;
  float video_w = 0.0f;
  float video_h = 0.0f;

  bool override_active = false;
  bool has_applied = false;
  RemoteCursorShape active_shape = RemoteCursorShape::default_cursor;
  uint64_t active_hash = 0;
  NSCursor* active_cursor = nil;

  std::unordered_map<uint64_t, CFTypeRef> cache;
  std::deque<uint64_t> cache_order;

  ~Impl() { Detach(); }

  bool PointerInVideoRect() const {
    if (!view || !window || !window.isVisible || window.isMiniaturized ||
        !video_rect_valid || video_w <= 0.0f || video_h <= 0.0f) {
      return false;
    }
    float x = 0.0f, y = 0.0f;
    if (!MacNativePointerPosition((__bridge void*)view, &x, &y)) return false;
    return x >= video_x && x <= video_x + video_w &&
           y >= video_y && y <= video_y + video_h;
  }

  void ClearCache() {
    for (auto& [_, ref] : cache) {
      if (ref) CFRelease(ref);
    }
    cache.clear();
    cache_order.clear();
  }

  void RestoreDefault() {
    const bool was_active = override_active;
    override_active = false;
    has_applied = false;
    active_hash = 0;
    active_shape = RemoteCursorShape::default_cursor;
    active_cursor = nil;
    if (was_active) {
      @autoreleasepool {
        [NSCursor.arrowCursor set];
      }
    }
  }

  void Detach() {
    @autoreleasepool {
      RestoreDefault();
      if (event_monitor) {
        [NSEvent removeMonitor:event_monitor];
        event_monitor = nil;
      }
      if (resign_observer) {
        [[NSNotificationCenter defaultCenter] removeObserver:resign_observer];
        resign_observer = nil;
      }
      ClearCache();
      view = nil;
      window = nil;
    }
  }
};

MacCursorSync::MacCursorSync() : impl_(std::make_unique<Impl>()) {}
MacCursorSync::~MacCursorSync() = default;

void MacCursorSync::Attach(void* appkit_view) {
  if (!appkit_view) return;
  @autoreleasepool {
    NSView* view = (__bridge NSView*)appkit_view;
    NSWindow* window = view.window;
    if (!window) return;
    if (impl_->view == view && impl_->window == window && impl_->event_monitor) {
      return;
    }
    impl_->Detach();
    impl_->view = view;
    impl_->window = window;

    Impl* raw = impl_.get();
    const NSEventMask mask = NSEventMaskMouseMoved |
                             NSEventMaskLeftMouseDragged |
                             NSEventMaskRightMouseDragged |
                             NSEventMaskOtherMouseDragged |
                             NSEventMaskCursorUpdate;
    impl_->event_monitor = [NSEvent
        addLocalMonitorForEventsMatchingMask:mask
                                     handler:^NSEvent*(NSEvent* event) {
                                       if (event.window != raw->window) {
                                         return event;
                                       }
                                       if (raw->override_active &&
                                           raw->active_cursor != nil) {
                                         if (raw->PointerInVideoRect()) {
                                           [raw->active_cursor set];
                                         } else {
                                           [NSCursor.arrowCursor set];
                                         }
                                       }
                                       return event;
                                     }];
    impl_->resign_observer = [[NSNotificationCenter defaultCenter]
        addObserverForName:NSWindowDidResignKeyNotification
                    object:window
                     queue:NSOperationQueue.mainQueue
                usingBlock:^(NSNotification*) {
                  raw->RestoreDefault();
                }];
  }
}

void MacCursorSync::Detach() { impl_->Detach(); }

void MacCursorSync::SetVideoSurfaceRect(float x, float y, float width,
                                        float height) {
  impl_->video_x = x;
  impl_->video_y = y;
  impl_->video_w = width;
  impl_->video_h = height;
  impl_->video_rect_valid = width > 0.0f && height > 0.0f;
}

void MacCursorSync::UpdateCursor(bool active, RemoteCursorShape shape,
                                 uint64_t image_hash, uint16_t width,
                                 uint16_t height, int16_t hotspot_x,
                                 int16_t hotspot_y, float scale,
                                 const uint8_t* rgba, std::size_t rgba_size) {
  if (!active || !impl_->window || !impl_->window.isKeyWindow ||
      !impl_->PointerInVideoRect()) {
    impl_->RestoreDefault();
    return;
  }

  @autoreleasepool {
    NSCursor* resolved = nil;
    uint64_t effective_hash = 0;
    if (shape == RemoteCursorShape::none) {
      resolved = InvisibleMacCursor();
    } else if (image_hash != 0) {
      auto it = impl_->cache.find(image_hash);
      if (it != impl_->cache.end()) {
        resolved = (__bridge NSCursor*)it->second;
        effective_hash = image_hash;
      } else if (rgba && rgba_size > 0) {
        NSCursor* created = CreateMacCursorFromRgba(
            width, height, hotspot_x, hotspot_y, scale, rgba, rgba_size);
        if (created) {
          while (impl_->cache_order.size() >= kMaxCachedMacCursors) {
            const uint64_t oldest = impl_->cache_order.front();
            impl_->cache_order.pop_front();
            if (auto old_it = impl_->cache.find(oldest);
                old_it != impl_->cache.end()) {
              if (old_it->second) CFRelease(old_it->second);
              impl_->cache.erase(old_it);
            }
          }
          impl_->cache.emplace(image_hash, CFBridgingRetain(created));
          impl_->cache_order.push_back(image_hash);
          resolved = created;
          effective_hash = image_hash;
        }
      }
    }
    if (!resolved) {
      resolved = StandardMacCursorForShape(shape);
    }

    const bool unchanged = impl_->has_applied && impl_->override_active &&
                           impl_->active_shape == shape &&
                           impl_->active_hash == effective_hash &&
                           impl_->active_cursor == resolved;
    impl_->override_active = true;
    impl_->has_applied = true;
    impl_->active_shape = shape;
    impl_->active_hash = effective_hash;
    impl_->active_cursor = resolved;
    if (!unchanged && resolved) {
      [resolved set];
    }
  }
}

void MacCursorSync::RestoreDefault() { impl_->RestoreDefault(); }

}  // namespace crossdesk

#endif

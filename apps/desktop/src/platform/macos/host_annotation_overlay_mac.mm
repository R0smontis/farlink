/*
 * @Author: Farlink contributors
 * @Date: 2026-12-16
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * macOS host overlay for remote annotation strokes.
 *
 * UI work is dispatched to the main queue, where a borderless transparent
 * NSWindow (ignores mouse events, cannot become key/main, joins all spaces and
 * full-screen auxiliary) hosts a custom NSView. The view draws every active
 * stroke with round-capped/joined NSBezierPath geometry, mapping each
 * stroke's normalized top-left coordinates into the target display's Cocoa
 * bottom-left view space.
 */

#include "platform/host_annotation_overlay.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <dispatch/dispatch.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t kMaxHostAnnotationStrokes = 256;

struct StrokeEntry {
  int left = 0;
  int top = 0;
  int width = 0;
  int height = 0;
  crossdesk::HostAnnotationStroke stroke;
};

struct OverlayState {
  std::vector<StrokeEntry> strokes;
  __strong NSWindow* window = nil;
  __strong NSView* view = nil;
};

OverlayState& State() {
  static OverlayState* state = new OverlayState();
  return *state;
}

NSRect DisplayFrameInAppKit(int left, int top, int width, int height) {
  // Desktop bounds use CoreGraphics top-left coordinates with the primary
  // display at the origin; AppKit screen coordinates are bottom-left based
  // off the primary display's bottom edge.
  const CGRect primary = CGDisplayBounds(CGMainDisplayID());
  const CGFloat primary_height = primary.size.height;
  return NSMakeRect(static_cast<CGFloat>(left),
                    primary_height - static_cast<CGFloat>(top) -
                        static_cast<CGFloat>(height),
                    static_cast<CGFloat>(width),
                    static_cast<CGFloat>(height));
}

NSColor* ColorFromArgb(uint32_t argb) {
  const CGFloat alpha = static_cast<CGFloat>((argb >> 24) & 0xFFu) / 255.0;
  const CGFloat red = static_cast<CGFloat>((argb >> 16) & 0xFFu) / 255.0;
  const CGFloat green = static_cast<CGFloat>((argb >> 8) & 0xFFu) / 255.0;
  const CGFloat blue = static_cast<CGFloat>(argb & 0xFFu) / 255.0;
  return [NSColor colorWithSRGBRed:red green:green blue:blue alpha:alpha];
}

}  // namespace

@interface FarlinkHostAnnotationWindow : NSWindow
@end

@implementation FarlinkHostAnnotationWindow
- (BOOL)canBecomeKeyWindow {
  return NO;
}
- (BOOL)canBecomeMainWindow {
  return NO;
}
@end

@interface FarlinkHostAnnotationView : NSView
@end

@implementation FarlinkHostAnnotationView
- (BOOL)isOpaque {
  return NO;
}
- (BOOL)isFlipped {
  return NO;
}
- (void)drawRect:(NSRect)dirtyRect {
  NSGraphicsContext* graphics = NSGraphicsContext.currentContext;
  if (graphics) {
    CGContextClearRect(graphics.CGContext, dirtyRect);
  }
  OverlayState& state = State();
  NSWindow* window = self.window;
  if (!window || state.strokes.empty()) return;
  const NSRect window_frame = window.frame;
  const NSRect view_frame = self.frame;
  const CGFloat origin_x = window_frame.origin.x + view_frame.origin.x;
  const CGFloat origin_y = window_frame.origin.y + view_frame.origin.y;
  const CGFloat primary_height = CGDisplayBounds(CGMainDisplayID()).size.height;

  for (const auto& entry : state.strokes) {
    if (entry.width <= 0 || entry.height <= 0 ||
        entry.stroke.points.empty()) {
      continue;
    }
    NSColor* color = ColorFromArgb(entry.stroke.color_argb);
    if (color.alphaComponent <= 0.0) continue;
    CGFloat line_width = static_cast<CGFloat>(entry.stroke.width);
    if (!(line_width > 0.0)) line_width = 1.0;
    line_width = std::max<CGFloat>(line_width, static_cast<CGFloat>(0.5));

    // Convert the target display rect from CoreGraphics top-left desktop
    // coordinates into this view's bottom-left coordinate space.
    const CGFloat display_x = static_cast<CGFloat>(entry.left) - origin_x;
    const CGFloat display_y =
        primary_height - static_cast<CGFloat>(entry.top) -
        static_cast<CGFloat>(entry.height) - origin_y;
    const CGFloat span_x = static_cast<CGFloat>(entry.width);
    const CGFloat span_y = static_cast<CGFloat>(entry.height);

    std::vector<NSPoint> mapped;
    mapped.reserve(entry.stroke.points.size());
    for (const auto& point : entry.stroke.points) {
      if (!std::isfinite(point.x) || !std::isfinite(point.y)) continue;
      const CGFloat nx =
          static_cast<CGFloat>(std::clamp(point.x, 0.0, 1.0));
      const CGFloat ny =
          static_cast<CGFloat>(std::clamp(point.y, 0.0, 1.0));
      mapped.push_back(NSMakePoint(
          display_x + nx * span_x,
          display_y + (static_cast<CGFloat>(1.0) - ny) * span_y));
    }
    if (mapped.empty()) continue;

    if (mapped.size() == 1) {
      const CGFloat radius = line_width * 0.5;
      const NSPoint center = mapped.front();
      NSBezierPath* dot = [NSBezierPath
          bezierPathWithOvalInRect:NSMakeRect(center.x - radius,
                                              center.y - radius,
                                              radius * 2.0, radius * 2.0)];
      [color setFill];
      [dot fill];
      continue;
    }

    NSBezierPath* path = [NSBezierPath bezierPath];
    [path setLineWidth:line_width];
    [path setLineCapStyle:NSLineCapStyleRound];
    [path setLineJoinStyle:NSLineJoinStyleRound];
    [path moveToPoint:mapped.front()];
    for (std::size_t i = 1; i < mapped.size(); ++i) {
      [path lineToPoint:mapped[i]];
    }
    [color setStroke];
    [path stroke];
  }
}
@end

namespace {

NSWindow* EnsureOverlayWindow() {
  OverlayState& state = State();
  if (state.window) return state.window;
  FarlinkHostAnnotationWindow* window = [[FarlinkHostAnnotationWindow alloc]
      initWithContentRect:NSMakeRect(0, 0, 1, 1)
                styleMask:NSWindowStyleMaskBorderless
                  backing:NSBackingStoreBuffered
                    defer:NO];
  window.opaque = NO;
  window.backgroundColor = NSColor.clearColor;
  window.hasShadow = NO;
  window.ignoresMouseEvents = YES;
  window.level = NSScreenSaverWindowLevel;
  window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
                              NSWindowCollectionBehaviorFullScreenAuxiliary |
                              NSWindowCollectionBehaviorStationary |
                              NSWindowCollectionBehaviorIgnoresCycle;
  window.releasedWhenClosed = NO;
  window.hidesOnDeactivate = NO;
  window.animationBehavior = NSWindowAnimationBehaviorNone;
  FarlinkHostAnnotationView* view = [[FarlinkHostAnnotationView alloc]
      initWithFrame:NSMakeRect(0, 0, 1, 1)];
  view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
  window.contentView = view;
  state.window = window;
  state.view = view;
  return window;
}

void AddStrokeOnMainThread(const StrokeEntry& entry) {
  OverlayState& state = State();
  if (state.strokes.size() >= kMaxHostAnnotationStrokes) {
    state.strokes.erase(state.strokes.begin());
  }
  state.strokes.push_back(entry);
  NSWindow* window = EnsureOverlayWindow();
  if (!window || !state.view) return;
  [window setFrame:DisplayFrameInAppKit(entry.left, entry.top, entry.width,
                                        entry.height)
           display:NO];
  [state.view setNeedsDisplay:YES];
  [window orderFrontRegardless];
}

void UndoOnMainThread() {
  OverlayState& state = State();
  if (state.strokes.empty()) return;
  state.strokes.pop_back();
  if (state.strokes.empty()) {
    [state.window orderOut:nil];
    if (state.view) [state.view setNeedsDisplay:YES];
    return;
  }
  const StrokeEntry& last = state.strokes.back();
  NSWindow* window = EnsureOverlayWindow();
  if (!window || !state.view) return;
  [window setFrame:DisplayFrameInAppKit(last.left, last.top, last.width,
                                        last.height)
           display:NO];
  [state.view setNeedsDisplay:YES];
}

void ClearOnMainThread() {
  OverlayState& state = State();
  state.strokes.clear();
  if (state.view) [state.view setNeedsDisplay:YES];
  if (state.window) [state.window orderOut:nil];
}

}  // namespace

namespace crossdesk {

void HostAnnotationAddStroke(int display_left, int display_top,
                             int display_width, int display_height,
                             const HostAnnotationStroke& stroke) {
  if (display_width <= 0 || display_height <= 0 || stroke.points.empty()) {
    return;
  }
  StrokeEntry entry;
  entry.left = display_left;
  entry.top = display_top;
  entry.width = display_width;
  entry.height = display_height;
  entry.stroke = stroke;
  dispatch_async(dispatch_get_main_queue(), ^{
    AddStrokeOnMainThread(entry);
  });
}

void HostAnnotationUndo() {
  dispatch_async(dispatch_get_main_queue(), ^{
    UndoOnMainThread();
  });
}

void HostAnnotationClear() {
  dispatch_async(dispatch_get_main_queue(), ^{
    ClearOnMainThread();
  });
}

}  // namespace crossdesk

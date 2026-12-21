/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "runtime/cursor_presentation.h"
#include "../src/platform/windows/input/pointer_capture_evidence.h"

#include <iostream>

namespace {

using crossdesk::CursorHiddenReason;
using crossdesk::CursorPresentation;
using crossdesk::CursorRenderMode;
using crossdesk::CursorState;
using crossdesk::HostPlatform;
using crossdesk::RemoteCursorShape;
using Mode = CursorRenderMode;
using Shape = RemoteCursorShape;

CursorState Sample(Mode mode, Shape shape = Shape::none,
                   CursorHiddenReason reason = CursorHiddenReason::unspecified) {
  CursorState sample{};
  sample.visible = shape != Shape::none;
  sample.shape = shape;
  sample.render_mode = mode;
  sample.hidden_reason = reason;
  return sample;
}

bool Expect(Shape actual, Shape expected, const char* message) {
  if (actual == expected) return true;
  std::cerr << message << '\n';
  return false;
}

}  // namespace

int main() {
  CursorPresentation cursor;
  const auto resolve = [&](uint64_t now) {
    return cursor.ResolveForWindowsStream(now, HostPlatform::Windows);
  };
  bool ok = true;
  crossdesk::PointerCaptureEvidence evidence;
  crossdesk::PointerDestinations moves;
  const auto hidden = [&](uint64_t ms, int x, uintptr_t window = 1, bool clip = false) {
    return evidence.Observe(window, clip, x, 540, 960, 540, ms, moves.Latest());
  };
  // A player can idle at center indefinitely and stay hidden during the
  // first few moves. No actual warp occurred.
  ok &= !hidden(10, 960) && !hidden(5000, 960);
  for (int i = 0; i < 6; ++i) {
    moves.Sent(5100 + 80 * i, 1000 + i * 5, 540);
    ok &= !hidden(5110 + 80 * i, 1000 + i * 5);
  }
  ok &= !hidden(5600, 960, 0, true);
  // An immediate recenter can hide every away position between two samples.
  ok &= !hidden(5700, 960);
  moves.Sent(5720, 1020, 540);
  ok &= !hidden(5730, 960) && !hidden(5740, 960);
  moves.Sent(5750, 1050, 540);
  ok &= hidden(5760, 960) && hidden(5770, 1020) && !hidden(5780, 960, 2);
  ok &= hidden(5790, 1020, 2, true) && !hidden(5800, 960, 0);
  // A raw-input game can let the system pointer move without ever warping.
  for (int i = 0; i <= 10; ++i) {
    moves.Sent(6000 + i * 100, 1320 + i, 540);
    const bool locked = hidden(6010 + i * 100, 1320 + i);
    if (i == 10) ok &= locked;
  }
  // A windowed game warps to its old off-center menu point. Three real
  // destinations are needed; duplicate samples do not count.
  ok &= !hidden(7200, 420, 3);
  moves.Sent(7210, 630, 540);
  ok &= !hidden(7220, 420, 3) && !hidden(7230, 420, 3);
  moves.Sent(7250, 650, 540);
  ok &= !hidden(7260, 421, 3);
  moves.Sent(7310, 690, 540);
  ok &= hidden(7320, 420, 3) && !hidden(7330, 420, 0);
  // A hidden desktop cursor following the requested destination stays free.
  for (int i = 0; i < 5; ++i) {
    moves.Sent(7500 + i * 80, 600 + i * 10, 540);
    ok &= !hidden(7510 + i * 80, 601 + i * 10, 4);
  }
  if (!ok) std::cerr << "hidden cursor evidence confused player idle and game input\n";
  ok &= Expect(resolve(0), Shape::default_cursor, "Startup must have a locator");
  cursor.Observe(Sample(Mode::separate, Shape::text), 100);
  ok &= Expect(resolve(100), Shape::text, "Fresh separate frames use the current shape");
  cursor.Observe(Sample(Mode::embedded), 200);
  ok &= Expect(resolve(200), Shape::none, "An embedded sample suppresses the second cursor");
  cursor.Observe(Sample(Mode::separate, Shape::crosshair), 300);
  ok &= Expect(resolve(300), Shape::crosshair, "A separate sample restores the current shape");
  const uint64_t shape_expiry = 300 + CursorPresentation::kStateTimeoutMs;
  cursor.Observe(Sample(Mode::unknown), shape_expiry - 1);
  ok &= Expect(resolve(shape_expiry - 1), Shape::crosshair,
               "A short sampling failure keeps the last live shape");
  ok &= Expect(resolve(shape_expiry), Shape::default_cursor,
               "A stale shape expires without physical movement");
  cursor.Observe(Sample(Mode::unknown), shape_expiry + 100);
  ok &= Expect(resolve(shape_expiry + 100), Shape::default_cursor,
               "Repeated unknown samples cannot revive a stale shape");

  const uint64_t embedded_at = shape_expiry + 200;
  cursor.Observe(Sample(Mode::embedded), embedded_at);
  ok &= Expect(resolve(embedded_at), Shape::none, "A new embedded sample takes over again");
  const uint64_t embedded_expiry = embedded_at + CursorPresentation::kStateTimeoutMs;
  cursor.Observe(Sample(Mode::unknown), embedded_expiry);
  ok &= Expect(resolve(embedded_expiry), Shape::default_cursor,
               "Sampling failure after embedding cannot keep the controller invisible");
  cursor.Observe(Sample(Mode::hidden, Shape::none, CursorHiddenReason::system_suppressed), embedded_expiry + 100);
  ok &= Expect(resolve(embedded_expiry + 100), Shape::none, "A fresh suppression sample still hides the cursor");

  CursorPresentation no_device;
  no_device.Observe(Sample(Mode::hidden, Shape::none, CursorHiddenReason::no_pointing_device), 100);
  no_device.NoteInput(110);
  ok &= Expect(no_device.ResolveForWindowsStream(110, HostPlatform::Windows), Shape::default_cursor,
               "A Windows host without a pointing device has a local locator during control");

  CursorPresentation mac;
  mac.Observe(Sample(Mode::separate, Shape::text), 100);
  mac.Observe(Sample(Mode::hidden, Shape::none, CursorHiddenReason::system_hidden), 200);
  ok &= Expect(mac.Resolve(2000, HostPlatform::MacOS), Shape::text,
               "The existing Mac locator survives system-hidden samples");

  // 06-04 regression: unconfined hidden cursors (web/desktop video players and
  // background game windows hovering under another foreground window) report
  // CursorHiddenReason::unspecified and must NEVER trigger pointer lock.
  if (crossdesk::CursorHiddenByHost(
          Sample(Mode::hidden, Shape::none, CursorHiddenReason::unspecified))) {
    std::cerr << "Unconfined hidden cursor must not trigger pointer lock\n";
    ok = false;
  }
  if (crossdesk::CursorHiddenByHost(
          Sample(Mode::hidden, Shape::none, CursorHiddenReason::system_suppressed))) {
    std::cerr << "Touch-suppressed cursor must not trigger pointer lock\n";
    ok = false;
  }
  if (!crossdesk::CursorHiddenByHost(
          Sample(Mode::hidden, Shape::none, CursorHiddenReason::system_hidden))) {
    std::cerr << "Confined foreground game cursor must trigger pointer lock\n";
    ok = false;
  }
  if (!ok) return 1;
  std::cout << "Cursor presentation handoff and expiry passed.\n";
}

/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "runtime/cursor_presentation.h"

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

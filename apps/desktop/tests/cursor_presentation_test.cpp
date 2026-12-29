/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "runtime/cursor_presentation.h"
#include "../src/platform/windows/input/pointer_capture_evidence.h"
#include "../src/platform/windows/input/relative_mouse_counts.h"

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
  // In the Cyberpunk menu the system cursor is hidden but follows every
  // destination, even through long runs of uninterrupted movement.
  for (int i = 0; i <= 10; ++i) {
    moves.Sent(6000 + i * 100, 1320 + i, 540);
    const bool locked = hidden(6010 + i * 100, 1320 + i);
    ok &= !locked;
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
  // Alt frees a captured pointer. A menu click may hide the OS cursor
  // again without moving it. The click location must stay absolute.
  ok &= hidden(8000, 960, 4, true);
  moves.Sent(8010, 1500, 540);
  evidence.Shown(4, 1500, 540, 8020);
  ok &= !moves.Recentered(4, 1500, 540, 960, 540, 8030);
  ok &= !hidden(8040, 1500, 4) && !hidden(8100, 1500, 4);
  // Endfield / ZZZ: a single warp, then the engine holds within one pixel.
  evidence.Shown(4, 342, 130, 8200);
  ok &= evidence.Observe(4, false, 959, 539, 960, 540, 8260, {});
  ok &= evidence.Observe(4, false, 960, 540, 960, 540, 8400, {});
  evidence.Shown(4, 960, 540, 8500);
  ok &= !evidence.Observe(4, false, 960, 540, 960, 540, 8560, {});
  evidence.Shown(4, 300, 150, 8700);
  ok &= !evidence.Observe(5, false, 960, 540, 960, 540, 8760, {});
  // A real request to move to the center is not a host warp.
  evidence.Shown(4, 300, 150, 8800);
  moves.Sent(8840, 960, 540);
  ok &= !hidden(8860, 960, 4);
  // WW returns between polls. Late positions must not move it back out.
  moves.Sent(8900, 1640, 980);
  ok &= !moves.Recentered(4, 1640, 980, 960, 540, 8904);
  ok &= moves.Recentered(4, 960, 540, 960, 540, 8910);
  ok &= moves.Recentered(4, 962, 552, 960, 540, 8960);
  ok &= hidden(8960, 962, 4);
  ok &= !moves.Recentered(4, 960, 540, 960, 540, 9150);
  moves.ClearWarp();
  ok &= !moves.Latest().AtWarp(4, 8960);
  // Sampling can start *after* a focus change. Exact center held at idle
  // remains free; oscillation between the two center pixels is different.
  evidence = {};
  ok &= !evidence.Observe(4, false, 960, 540, 960, 540, 9200, {});
  ok &= !evidence.Observe(4, false, 959, 540, 960, 540, 9260, {});
  ok &= evidence.Observe(4, false, 959, 539, 960, 540, 9320, {});
  ok &= !evidence.Observe(0, false, 960, 540, 960, 540, 9380, {}, true);
  ok &= evidence.Observe(5, false, 960, 540, 960, 540, 9440, {}, true);
  ok &= moves.Recentered(5, 960, 540, 960, 540, 9440, true);
  ok &= !moves.Recentered(5, 960, 540, 960, 540, 9740, true);
  // Switch from gameplay to a hidden software menu without ever reporting
  // a visible cursor or changing foreground windows. No absolute input is
  // available to prove free motion while the controller is still locked.
  for (int i = 0; i < 20; ++i) ok &= hidden(9800 + 60 * i, 424, 5);
  for (int i = 0; i < 7; ++i) ok &= hidden(11000 + 60 * i, 500 + 25 * i, 5);
  ok &= hidden(11420, 960, 5);
  for (int i = 0; i < 10; ++i) {
    ok &= hidden(11480 + 60 * i, 500 + 25 * i, 5, true);
  }
  for (int i = 0; i < 20; ++i) ok &= hidden(12080 + 60 * i, 500 + 10 * i, 5);
  ok &= !hidden(13280, 700, 5) && !hidden(13340, 710, 5);
  ok &= hidden(13400, 960, 5);
  if (!ok) std::cerr << "hidden cursor evidence confused player idle and game input\n";
  {
    crossdesk::RelativeMouseCounts counts;
    using namespace std::chrono;
    const auto t = steady_clock::now();
    int x = 0, y = 0;
    for (int i = 0; i < 100; ++i) {
      auto step = counts.Consume(0.25 / 3840, -0.125 / 2160, 3840, 2160, t);
      x += step.first;
      y += step.second;
    }
    ok &= x == 25 && y == -13;
    ok &= counts.Consume(0.001, 0, 3840, 2160, t).second == 0;
    ok &= counts.Consume(0, 0.3 / 2160, 3840, 2160, t + seconds(1)).second == 0;
    ok &= counts.Consume(0, 0.3 / 1080, 1920, 1080, t + seconds(1)).second == 0;
    ok &= counts.Consume(1000, -1000, 1920, 1080, t + seconds(1)) ==
          std::make_pair(32767, -32767);
  }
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

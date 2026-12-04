#include <iostream>
#include <vector>

#include <remote_action.h>

#include "cursor_position.h"
#include "display_info.h"
#include "features/input/pointer_motion.h"

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << message << '\n';
  return false;
}

}  // namespace

int main() {
  const std::vector<crossdesk::DisplayInfo> displays = {
      crossdesk::DisplayInfo("Test Display", 0, 0, 1920, 1080)};
  crossdesk::CursorState normalized_cursor{};
  const bool ok = Expect(
      crossdesk::NormalizeCursorPosition(960.0, 540.0, displays, 0,
                                         &normalized_cursor) &&
          normalized_cursor.position_valid &&
          normalized_cursor.x == 0.5f && normalized_cursor.y == 0.5f,
      "cursor position should use continuous display extents");
  const auto rect = crossdesk::VideoContentRect::Fit(800, 600, 1600, 900).value();
  const auto hotspot = rect.Local({0.75f, 0.25f});
  const auto normalized = rect.Normalize(hotspot.x, hotspot.y);
  crossdesk::PointerMotion local;
  local.Align({100, 200}, {800, 600}, hotspot);
  const auto next = local.Update({105, 194}, {800, 600}, 100);
  crossdesk::RelativePointerMotion relative;
  const auto entry = relative.Update({200, 100}, rect, 200);
  const auto drag = relative.Update({240, 145}, rect, 200);
  const auto resize = relative.Update({240, 145},
      crossdesk::VideoContentRect::Fit(1024, 768, 1600, 900).value(), 100);
  relative.Reset();
  const auto reentry = relative.Update({600, 300}, rect, 100);
  local.Reset();
  const auto after_reset = local.Update({320, 180}, {800, 600}, 100);
  return ok && Expect(normalized && normalized->x == 0.75f && normalized->y == 0.25f &&
                      !rect.Normalize(400, 20), "hotspot round-trip through letterboxing") &&
         Expect(next.x == hotspot.x + 5 && next.y == hotspot.y - 6,
                "first absolute movement resumes at the host hotspot") &&
         Expect(after_reset.x == 320 && after_reset.y == 180,
                "PointerMotion::Reset clears stale offset so absolute input matches local cursor") &&
         Expect(entry.x == 0 && entry.y == 0 && drag.x == 0.1f && drag.y == 0.2f &&
                resize.x == 0 && resize.y == 0 && reentry.x == 0 && reentry.y == 0,
                "relative motion must not jump after entry, resize or leave") ? 0 : 1;
}

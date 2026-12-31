#include <iostream>
#include <vector>

#include <remote_action.h>

#include "absolute_mouse_position.h"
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
  {
    std::vector<crossdesk::DisplayInfo> layout{
        {"Primary", 0, 0, 1440, 900}, {"Tablet", -1600, 0, 0, 1068}};
    layout[1].session_binding = crossdesk::DisplayInfo::NewSessionBinding();
    crossdesk::CursorState pointer{};
    if (!Expect(crossdesk::NormalizeCursorPosition(-950, 320, layout, 0, &pointer), "session cursor visibility")) return 1;
    if (!Expect(crossdesk::OnSessionDisplay(layout, pointer), "session cursor visibility")) return 1;
    if (!Expect(crossdesk::MacSeparateCursorVisible(false, false, true, true), "session cursor visibility")) return 1;
    if (!Expect(!crossdesk::MacSeparateCursorVisible(false, false, true, false), "session cursor visibility")) return 1;
    if (!Expect(crossdesk::NormalizeCursorPosition(0, 1, layout, 1, &pointer), "session cursor visibility")) return 1;
    if (!Expect(!crossdesk::OnSessionDisplay(layout, pointer), "session cursor visibility")) return 1;
    if (!Expect(!crossdesk::MacSeparateCursorVisible(false, false, false, true), "session cursor visibility")) return 1;
    if (!Expect(crossdesk::MacSeparateCursorVisible(false, true, false, false), "session cursor visibility")) return 1;
    if (!Expect(!crossdesk::NormalizeCursorPosition(-9999, 9999, layout, -1, &pointer), "session cursor visibility")) return 1;
    if (!Expect(!crossdesk::OnSessionDisplay(layout, pointer), "session cursor visibility")) return 1;
  }
  int absolute_x = 0;
  int absolute_y = 0;
  const std::vector<crossdesk::DisplayInfo> edge_displays = {
      crossdesk::DisplayInfo("Offset Display", 100, -40, 110, 20)};
  const auto absolute = [&](float x, float y, int expected_x, int expected_y,
                            const char* message) {
    return Expect(crossdesk::BuildAbsoluteMousePosition(
                      edge_displays, 0, x, y, &absolute_x, &absolute_y) &&
                      absolute_x == expected_x && absolute_y == expected_y,
                  message);
  };
  bool absolute_ok = absolute(0.0f, 0.0f, 100, -40,
                              "absolute mapping must include the top-left pixel");
  absolute_ok = absolute_ok &&
                absolute(1.0f, 1.0f, 109, 19,
                         "absolute mapping must include the bottom-right pixel");
  absolute_ok = absolute_ok &&
                absolute(-1.0f, 2.0f, 100, 19,
                         "absolute mapping must clamp outside normalized bounds");

  const bool ok = Expect(
      crossdesk::NormalizeCursorPosition(960.0, 540.0, displays, 0,
                                         &normalized_cursor) &&
          normalized_cursor.position_valid &&
          normalized_cursor.x == static_cast<float>(960.0 / 1919.0) &&
          normalized_cursor.y == static_cast<float>(540.0 / 1079.0),
      "cursor position should use inclusive display extents");
  const bool edge_round_trip =
      Expect(crossdesk::NormalizeCursorPosition(1919.0, 1079.0, displays, 0,
                                                &normalized_cursor) &&
                 normalized_cursor.position_valid &&
                 normalized_cursor.x == 1.0f && normalized_cursor.y == 1.0f &&
                 crossdesk::BuildAbsoluteMousePosition(
                     displays, 0, normalized_cursor.x, normalized_cursor.y,
                     &absolute_x, &absolute_y) &&
                 absolute_x == 1919 && absolute_y == 1079,
             "cursor hand-off must round-trip the bottom-right pixel");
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
  return ok && absolute_ok && edge_round_trip &&
         Expect(normalized && normalized->x == 0.75f && normalized->y == 0.25f &&
                    !rect.Normalize(400, 20),
                "hotspot round-trip through letterboxing") &&
         Expect(next.x == hotspot.x + 5 && next.y == hotspot.y - 6,
                "first absolute movement resumes at the host hotspot") &&
         Expect(after_reset.x == 320 && after_reset.y == 180,
                "PointerMotion::Reset clears stale offset so absolute input matches local cursor") &&
         Expect(entry.x == 0 && entry.y == 0 && drag.x == 0.1f && drag.y == 0.2f &&
                    resize.x == 0 && resize.y == 0 && reentry.x == 0 && reentry.y == 0,
                "relative motion must not jump after entry, resize or leave")
             ? 0
             : 1;
}

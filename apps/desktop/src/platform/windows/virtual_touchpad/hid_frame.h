#pragma once
#include <trackpad_contacts.h>

#include <array>

#include "reports.h"
namespace crossdesk::trackpad {
static_assert(PAD_WIDTH == kWidth && PAD_HEIGHT == kHeight &&
              PAD_FINGERS == kMax);
using HidReport = std::array<uint8_t, PAD_BYTES>;
inline HidReport Encode(const Points& previous, const Points& next,
                        uint16_t scan) {
  HidReport report{};
  report[0] = PAD_CONTROL;
  report[PAD_SCAN] = uint8_t(scan);
  report[PAD_SCAN + 1] = uint8_t(scan >> 8);
  Transitions(previous, next, [&](int slot, Point point, Frame::Phase phase) {
    auto* p = report.data() + 1 + 5 * report[PAD_COUNT]++;
    p[0] = uint8_t((slot << 2) | 1 | (phase == Frame::end ? 0 : 2));
    p[1] = uint8_t(point.x);
    p[2] = uint8_t(point.x >> 8);
    p[3] = uint8_t(point.y);
    p[4] = uint8_t(point.y >> 8);
  });
  return report;
}
}  // namespace crossdesk::trackpad

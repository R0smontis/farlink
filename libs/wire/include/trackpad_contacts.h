#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace crossdesk::trackpad {
// Full contact frames on the ordered control stream. Coordinates in 0.01 mm,
// top-left origin, on a 130 x 80 mm reference pad. Slot numbers are stable
// for the lifetime of each touch. Single and two-finger taps stay on the mouse
// channel.
constexpr int kWidth = 13000, kHeight = 8000, kMax = 5;
enum class Backend : uint8_t { legacy = 0, synthetic = 1, hid = 2 };
struct Point {
  uint16_t x = 0, y = 0;
  bool active = false;
};
using Points = std::array<Point, kMax>;
struct Frame {
  enum Phase { begin, update, end, cancel, multi_tap } phase = cancel;
  Points points{};
};

template <typename Json>
bool Parse(const Json& payload, Frame& frame) {
  if (!payload.is_object()) return false;
  const auto phase = payload.find("phase"), points = payload.find("points");
  if (phase == payload.end() || !phase->is_number_integer() || *phase < 0 ||
      *phase > static_cast<int>(Frame::multi_tap) || points == payload.end() ||
      !points->is_array() || points->size() > kMax)
    return false;
  Frame next{};
  next.phase = static_cast<Frame::Phase>(phase->template get<int>());
  if (next.phase == Frame::multi_tap ? points->size() < 3
      : next.phase >= Frame::end     ? !points->empty()
                                     : points->size() < 2)
    return false;
  for (const auto& p : *points) {
    if (!p.is_array() || p.size() != 3 || !p[0].is_number_integer() ||
        !p[1].is_number_integer() || !p[2].is_number_integer() || p[0] < 0 ||
        p[0] >= kMax || p[1] < 0 || p[1] >= kWidth || p[2] < 0 ||
        p[2] >= kHeight)
      return false;
    auto& contact = next.points[p[0].template get<int>()];
    if (contact.active) return false;
    contact = {p[1].template get<uint16_t>(), p[2].template get<uint16_t>(),
               true};
  }
  frame = next;
  return true;
}

// Windows requires an explicit lift at the previous coordinates even when
// other fingers are still down. An inactive slot never counts as a contact.
template <typename Emit>
void Transitions(const Points& previous, const Points& current, Emit emit) {
  for (int slot = 0; slot < kMax; ++slot) {
    auto& old = previous[slot];
    auto& now = current[slot];
    if (old.active || now.active)
      emit(slot, now.active ? now : old,
           !old.active  ? Frame::begin
           : now.active ? Frame::update
                        : Frame::end);
  }
}
}  // namespace crossdesk::trackpad

// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstdint>
#include <cstring>

namespace crossdesk::pad {
// FGP1 uses physical button positions and XInput polarity (+Y = up).
// All fields are little-endian, independent of compiler packing.
constexpr unsigned kSlots = 4;
constexpr uint16_t kButtons = 0xf7ff;
struct State {
  uint16_t buttons = 0;
  uint8_t lt = 0, rt = 0;
  int16_t lx = 0, ly = 0, rx = 0, ry = 0;
  bool operator==(const State& b) const {
    return buttons == b.buttons && lt == b.lt && rt == b.rt &&
        lx == b.lx && ly == b.ly && rx == b.rx && ry == b.ry;
  }
};
struct Frame {
  uint64_t ticket = 0;
  uint32_t sequence = 0;
  uint8_t slot = 0;
  bool attached = false;
  State state{};
};
using Packet = std::array<char, 32>;
inline bool Match(const char* data, size_t size) {
  return size >= 4 && data && !std::memcmp(data, "FGP1", 4);
}
inline Packet Encode(const Frame& frame) {
  Packet packet{'F', 'G', 'P', '1', static_cast<char>(frame.slot), static_cast<char>(frame.attached)};
  const auto put = [&](int p, uint64_t v, int n) {
    for (int i = 0; i < n; ++i) packet[p+i] = static_cast<char>(v >> (i * 8));
  };
  put(8, frame.ticket, 8);
  put(16, frame.sequence, 4);
  if (frame.attached) {
    const auto& s = frame.state;
    put(20, s.buttons, 2);
    put(22, s.lt, 1);
    put(23, s.rt, 1);
    put(24, static_cast<uint16_t>(s.lx), 2);
    put(26, static_cast<uint16_t>(s.ly), 2);
    put(28, static_cast<uint16_t>(s.rx), 2);
    put(30, static_cast<uint16_t>(s.ry), 2);
  }
  return packet;
}
inline bool Decode(const char* data, size_t size, Frame& frame) {
  if (size != Packet{}.size() || !Match(data, size)) return false;
  const auto* bytes = reinterpret_cast<const uint8_t*>(data);
  if (bytes[4] >= kSlots || bytes[5] > 1 || bytes[6] || bytes[7]) return false;
  const auto get = [&](int p, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n; ++i) v |= uint64_t(bytes[p+i]) << (8 * i);
    return v;
  };
  frame = {get(8, 8), static_cast<uint32_t>(get(16, 4)), bytes[4], bytes[5] != 0,
           {static_cast<uint16_t>(get(20, 2)), bytes[22], bytes[23],
            static_cast<int16_t>(get(24, 2)), static_cast<int16_t>(get(26, 2)),
            static_cast<int16_t>(get(28, 2)), static_cast<int16_t>(get(30, 2))}};
  return frame.ticket && !(frame.state.buttons & ~kButtons) && (frame.attached || frame.state == State{});
}
inline int16_t FlipY(int16_t value) {
  return value == INT16_MIN ? INT16_MAX : static_cast<int16_t>(-value);
}
}  // namespace crossdesk::pad

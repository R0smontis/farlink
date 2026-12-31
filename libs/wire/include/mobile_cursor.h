// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "remote_action.h"

namespace crossdesk::mobile_cursor {

// Host -> viewer only. A self-contained sample fits in one unreliable data
// packet. Reliable artwork uses the existing cursor_state protocol. Both
// share the same sequence space; the viewer advances them independently.
constexpr size_t kPositionBytes = 16;
constexpr size_t kAppearanceBytes = 28;
using Position = std::array<char, kPositionBytes>;

inline void Put(char* dst, uint64_t value, int count) {
  for (int i = 0; i < count; ++i) dst[i] = static_cast<char>(value >> (8 * i));
}

inline Position Encode(const CursorState& s, int slot, uint32_t sequence) {
  Position p{'F', 'C', 1, 0};
  Put(p.data() + 4, sequence, 4);
  const bool valid = slot >= 0 && slot < 32;
  p[8] = valid ? static_cast<char>(slot) : static_cast<char>(0xff);
  // An off-display point is a hide event, never another monitor's coordinates.
  if (!valid || !s.position_valid || s.display_id != slot || !s.visible ||
      !std::isfinite(s.x) || !std::isfinite(s.y) ||
      s.render_mode == CursorRenderMode::embedded ||
      s.render_mode == CursorRenderMode::hidden ||
      s.render_mode == CursorRenderMode::unknown) return p;
  p[9] = 1;
  const auto norm = [](float x) {
    return static_cast<uint16_t>(std::lround(std::clamp(x, 0.f, 1.f) * 65535.f));
  };
  Put(p.data() + 10, norm(s.x), 2);
  Put(p.data() + 12, norm(s.y), 2);
  return p;
}

inline bool IsPosition(std::string_view packet) {
  return packet.size() == kPositionBytes && packet[0] == 'F' &&
         packet[1] == 'C' && packet[2] == 1 && packet[3] == 0 &&
         static_cast<uint8_t>(packet[8]) < 32 && (packet[9] == 0 || packet[9] == 1) &&
         packet[14] == 0 && packet[15] == 0;
}

// Local bridge -> Flutter. Never pass unverified RLE or arbitrary pixel
// dimensions to the Flutter rasterizer. Absence of pixels reuses the hash.
inline std::string Appearance(const RemoteAction& a) {
  if (a.type != ControlType::cursor_state) return {};
  const auto& c = a.cs;
  const auto position = Encode(c, c.display_id, c.seq);
  std::string out(position.data(), position.size());
  out.resize(kAppearanceBytes);
  out[3] = 1;
  out[14] = static_cast<char>(c.shape);
  out[15] = static_cast<char>(c.position_update || !c.visible ||
      c.render_mode == CursorRenderMode::embedded || c.render_mode == CursorRenderMode::hidden);
  if (!c.image_hash || !c.visible || !c.image_width || !c.image_height ||
      c.image_width > kMaxCursorImageDim || c.image_height > kMaxCursorImageDim ||
      c.hotspot_x < 0 || c.hotspot_y < 0 || c.hotspot_x >= c.image_width ||
      c.hotspot_y >= c.image_height) return out;
  out[16] = static_cast<char>(c.image_width);
  out[17] = static_cast<char>(c.image_height);
  out[18] = static_cast<char>(c.hotspot_x);
  out[19] = static_cast<char>(c.hotspot_y);
  Put(out.data() + 20, c.image_hash, 8);
  if (!a.cursor_image_rgba_rle_b64.empty()) {
    std::vector<uint8_t> rgba;
    if (!DecodeCursorRgbaRleBase64(a.cursor_image_rgba_rle_b64, c.image_width,
                                   c.image_height, &rgba) ||
        HashCursorImage(c.image_width, c.image_height, c.hotspot_x, c.hotspot_y,
                        c.image_scale, rgba.data(), rgba.size()) != c.image_hash) return {};
    out.append(reinterpret_cast<const char*>(rgba.data()), rgba.size());
  }
  return out;
}

}  // namespace crossdesk::mobile_cursor

// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

namespace crossdesk::clipboard_dib {

// CF_DIB is a packed DIB without a BITMAPFILEHEADER. PixPin uses the
// 40-byte header followed by three DWORD masks. In V4/V5 those fields
// are already inside the header. All input here is untrusted.
inline constexpr size_t kMaxPixels = 32u * 1024 * 1024;
inline constexpr size_t kMaxBytes = 4 * kMaxPixels + 4096;

struct Raster {
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<uint8_t> bgra;
};

inline std::optional<Raster> Decode(const void* data, size_t bytes) {
  if (!data || bytes < 40 || bytes > kMaxBytes) return {};
  const auto* src = static_cast<const uint8_t*>(data);
  const auto word = [](const uint8_t* p) -> uint32_t {
    return p[0] | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
  };
  const uint32_t header = word(src);
  if ((header != 40 && header != 52 && header != 56 && header != 108 && header != 124) ||
      header > bytes || src[12] != 1 || src[13] != 0) return {};
  const uint32_t width = word(src + 4);
  const uint32_t raw_height = word(src + 8);
  const bool top_down = (raw_height & 0x80000000u) != 0;
  const uint32_t height = top_down ? 0u - raw_height : raw_height;
  if (!width || width > 32768 || !height || height > 32768 || width > kMaxPixels / height)
    return {};
  const unsigned depth = src[14] | (unsigned(src[15]) << 8);
  const uint32_t compression = word(src + 16);
  const bool fields = compression == 3 || compression == 6;  // BITFIELDS, ALPHABITFIELDS
  if ((depth != 32 && depth != 24) || (compression && (!fields || depth != 32))) return {};
  const uint32_t colors = word(src + 32);
  if (colors > 256) return {};
  size_t offset = header + 4 * colors;
  if (fields && header == 40) offset += compression == 6 ? 16 : 12;
  const size_t stride = (size_t(width) * (depth / 8) + 3) & ~size_t(3);
  if (offset > bytes || (bytes - offset) / stride < height) return {};
  // Do not interpret an overlapping V5 color profile as pixel data.
  if (header == 124 && word(src + 116) && word(src + 112) < offset + stride * height) return {};

  unsigned red = 2, green = 1, blue = 0, alpha = 3;
  bool explicit_alpha = false;
  if (fields) {
    const auto index = [](uint32_t mask) -> unsigned {
      for (unsigned i = 0; i < 4; ++i)
        if (mask == (0xffu << (i * 8))) return i;
      return 4;
    };
    red = index(word(src + 40));
    green = index(word(src + 44));
    blue = index(word(src + 48));
    if (red >= 4 || green >= 4 || blue >= 4 || red == green || red == blue || green == blue)
      return {};
    alpha = 6 - red - green - blue;
    const bool alpha_mask = header >= 56 || (header == 40 && compression == 6);
    if (alpha_mask && word(src + 52)) {
      if (index(word(src + 52)) != alpha) return {};
      explicit_alpha = true;
    }
    if (compression == 6 && !explicit_alpha) return {};
  }

  Raster out{width, height, {}};
  out.bgra.resize(size_t(width) * height * 4);
  bool any_alpha = false;
  for (uint32_t y = 0; y < height; ++y) {
    const auto* row = src + offset + (top_down ? y : height - 1 - y) * stride;
    auto* dest = out.bgra.data() + size_t(y) * width * 4;
    for (uint32_t x = 0; x < width; ++x, row += depth / 8, dest += 4) {
      dest[0] = row[blue];
      dest[1] = row[green];
      dest[2] = row[red];
      // BI_BITFIELDS without an alpha mask has a reserved fourth byte.
      dest[3] = depth == 24 || (fields && !explicit_alpha) ? 255 : row[alpha];
      any_alpha |= dest[3] != 0;
    }
  }
  // BI_RGB is often BGRX. Keep non-zero alpha from editors, but convert
  // the all-zero padding of classic screenshots into opaque pixels.
  if (!fields && !any_alpha)
    for (size_t i = 3; i < out.bgra.size(); i += 4) out.bgra[i] = 255;
  return out;
}

}  // namespace crossdesk::clipboard_dib

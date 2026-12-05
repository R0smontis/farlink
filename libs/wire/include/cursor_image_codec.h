/*
 * Copyright (c) 2026 Farlink Contributors.
 */

#ifndef _CURSOR_IMAGE_CODEC_H_
#define _CURSOR_IMAGE_CODEC_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace crossdesk {

inline constexpr uint16_t kMaxCursorImageDim = 128;
inline constexpr std::size_t kMaxCursorImagePixels =
    static_cast<std::size_t>(kMaxCursorImageDim) * kMaxCursorImageDim;
inline constexpr std::size_t kMaxCursorImageRgbaBytes = kMaxCursorImagePixels * 4;
inline constexpr std::size_t kMaxCursorImageEncodedBytes = 128 * 1024;

inline uint64_t HashCursorImage(uint16_t width, uint16_t height,
                                int16_t hotspot_x, int16_t hotspot_y,
                                float scale, const uint8_t* rgba,
                                std::size_t rgba_size) {
  if (!rgba || width == 0 || height == 0 || width > kMaxCursorImageDim ||
      height > kMaxCursorImageDim) {
    return 0;
  }
  const std::size_t expected =
      static_cast<std::size_t>(width) * height * 4;
  if (rgba_size != expected) return 0;
  constexpr uint64_t kFnvOffsetBasis = 1469598103934665603ULL;
  constexpr uint64_t kFnvPrime = 1099511628211ULL;
  uint64_t hash = kFnvOffsetBasis;
  const auto feed = [&](const void* data, std::size_t len) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (std::size_t i = 0; i < len; ++i) {
      hash ^= bytes[i];
      hash *= kFnvPrime;
    }
  };
  const int32_t scale_milli = static_cast<int32_t>(
      std::lround(std::clamp(std::isfinite(scale) ? scale : 1.0f, 0.25f, 8.0f) *
                  1000.0f));
  feed(&width, sizeof(width));
  feed(&height, sizeof(height));
  feed(&hotspot_x, sizeof(hotspot_x));
  feed(&hotspot_y, sizeof(hotspot_y));
  feed(&scale_milli, sizeof(scale_milli));
  feed(rgba, rgba_size);
  return hash == 0 ? 1ULL : hash;
}

inline std::string EncodeCursorRgbaRleBase64(const uint8_t* rgba,
                                             std::size_t pixel_count) {
  if (!rgba || pixel_count == 0 || pixel_count > kMaxCursorImagePixels) {
    return {};
  }
  // PackBits-style 4-byte-pixel RLE:
  //   ctrl < 128  -> (ctrl + 1) literal pixels follow (4 * n bytes)
  //   ctrl >= 128 -> (ctrl - 128 + 2) repeats of next 4-byte pixel
  std::vector<uint8_t> rle;
  rle.reserve(pixel_count * 2);
  std::size_t i = 0;
  while (i < pixel_count) {
    std::size_t run = 1;
    while (i + run < pixel_count && run < 129 &&
           std::memcmp(rgba + i * 4, rgba + (i + run) * 4, 4) == 0) {
      ++run;
    }
    if (run >= 2) {
      rle.push_back(static_cast<uint8_t>(128 + (run - 2)));
      rle.insert(rle.end(), rgba + i * 4, rgba + i * 4 + 4);
      i += run;
    } else {
      const std::size_t start = i;
      std::size_t lit = 1;
      ++i;
      while (i < pixel_count && lit < 128) {
        if (i + 1 < pixel_count &&
            std::memcmp(rgba + i * 4, rgba + (i + 1) * 4, 4) == 0) {
          break;
        }
        ++lit;
        ++i;
      }
      rle.push_back(static_cast<uint8_t>(lit - 1));
      rle.insert(rle.end(), rgba + start * 4, rgba + (start + lit) * 4);
    }
  }

  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((rle.size() + 2) / 3) * 4);
  for (std::size_t pos = 0; pos < rle.size(); pos += 3) {
    const uint32_t a = rle[pos];
    const uint32_t b = pos + 1 < rle.size() ? rle[pos + 1] : 0;
    const uint32_t c = pos + 2 < rle.size() ? rle[pos + 2] : 0;
    const uint32_t triple = (a << 16) | (b << 8) | c;
    out.push_back(kAlphabet[(triple >> 18) & 0x3F]);
    out.push_back(kAlphabet[(triple >> 12) & 0x3F]);
    out.push_back(pos + 1 < rle.size() ? kAlphabet[(triple >> 6) & 0x3F] : '=');
    out.push_back(pos + 2 < rle.size() ? kAlphabet[triple & 0x3F] : '=');
  }
  return out;
}

inline bool DecodeCursorRgbaRleBase64(std::string_view b64, uint16_t width,
                                      uint16_t height,
                                      std::vector<uint8_t>* out_rgba) {
  if (!out_rgba || width == 0 || height == 0 || width > kMaxCursorImageDim ||
      height > kMaxCursorImageDim || b64.empty() ||
      b64.size() > kMaxCursorImageEncodedBytes || (b64.size() % 4) != 0) {
    return false;
  }

  static const std::array<int8_t, 256> kDecode = [] {
    std::array<int8_t, 256> table{};
    table.fill(-1);
    for (int i = 'A'; i <= 'Z'; ++i) table[i] = static_cast<int8_t>(i - 'A');
    for (int i = 'a'; i <= 'z'; ++i) table[i] = static_cast<int8_t>(i - 'a' + 26);
    for (int i = '0'; i <= '9'; ++i) table[i] = static_cast<int8_t>(i - '0' + 52);
    table[static_cast<unsigned char>('+')] = 62;
    table[static_cast<unsigned char>('/')] = 63;
    return table;
  }();

  std::vector<uint8_t> rle;
  rle.reserve((b64.size() / 4) * 3);
  for (std::size_t i = 0; i < b64.size(); i += 4) {
    const unsigned char c0 = static_cast<unsigned char>(b64[i]);
    const unsigned char c1 = static_cast<unsigned char>(b64[i + 1]);
    const unsigned char c2 = static_cast<unsigned char>(b64[i + 2]);
    const unsigned char c3 = static_cast<unsigned char>(b64[i + 3]);
    const int8_t v0 = kDecode[c0];
    const int8_t v1 = kDecode[c1];
    if (v0 < 0 || v1 < 0) return false;
    const bool pad2 = (c2 == '=');
    const bool pad3 = (c3 == '=');
    if (pad2 && !pad3) return false;
    if ((pad2 || pad3) && i + 4 != b64.size()) return false;
    const int8_t v2 = pad2 ? 0 : kDecode[c2];
    const int8_t v3 = pad3 ? 0 : kDecode[c3];
    if ((!pad2 && v2 < 0) || (!pad3 && v3 < 0)) return false;
    const uint32_t triple = (static_cast<uint32_t>(v0) << 18) |
                            (static_cast<uint32_t>(v1) << 12) |
                            (static_cast<uint32_t>(v2) << 6) |
                            static_cast<uint32_t>(v3);
    rle.push_back(static_cast<uint8_t>((triple >> 16) & 0xFF));
    if (!pad2) rle.push_back(static_cast<uint8_t>((triple >> 8) & 0xFF));
    if (!pad3) rle.push_back(static_cast<uint8_t>(triple & 0xFF));
  }

  const std::size_t expected_pixels =
      static_cast<std::size_t>(width) * height;
  out_rgba->clear();
  out_rgba->reserve(expected_pixels * 4);
  std::size_t pos = 0;
  std::size_t pixels = 0;
  while (pos < rle.size()) {
    const uint8_t ctrl = rle[pos++];
    if (ctrl < 128) {
      const std::size_t count = static_cast<std::size_t>(ctrl) + 1;
      const std::size_t bytes = count * 4;
      if (pos + bytes > rle.size() || pixels + count > expected_pixels) {
        out_rgba->clear();
        return false;
      }
      out_rgba->insert(out_rgba->end(), rle.begin() + pos,
                       rle.begin() + pos + bytes);
      pos += bytes;
      pixels += count;
    } else {
      const std::size_t count = static_cast<std::size_t>(ctrl - 128) + 2;
      if (pos + 4 > rle.size() || pixels + count > expected_pixels) {
        out_rgba->clear();
        return false;
      }
      const uint8_t px[4] = {rle[pos], rle[pos + 1], rle[pos + 2], rle[pos + 3]};
      pos += 4;
      for (std::size_t r = 0; r < count; ++r) {
        out_rgba->insert(out_rgba->end(), px, px + 4);
      }
      pixels += count;
    }
  }
  if (pixels != expected_pixels) {
    out_rgba->clear();
    return false;
  }
  return true;
}

}  // namespace crossdesk

#endif  // _CURSOR_IMAGE_CODEC_H_

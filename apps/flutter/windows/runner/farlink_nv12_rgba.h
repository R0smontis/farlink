#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#if !defined(_M_ARM64EC) && \
    (defined(_M_X64) || (defined(__SSE2__) && \
                        (defined(__x86_64__) || defined(__i386__))))
#include <emmintrin.h>
#define FARLINK_NV12_RGBA_SSE2
#endif

namespace farlink::windows_runner {
namespace nv12_rgba_detail {

inline uint8_t ClampByte(int value) {
  return static_cast<uint8_t>(value < 0 ? 0 : value > 255 ? 255 : value);
}

inline void StorePixel(uint8_t y, int r, int g, int b, uint8_t* dst) {
  const int y_term = (y < 16 ? 0 : y - 16) * 298 + 128;
  dst[0] = ClampByte((y_term + r) >> 8);
  dst[1] = ClampByte((y_term + g) >> 8);
  dst[2] = ClampByte((y_term + b) >> 8);
  dst[3] = 255;
}

#ifdef FARLINK_NV12_RGBA_SSE2
struct Chroma8 {
  __m128i r0, r1, g0, g1, b0, b1;
};

// Load exactly eight bytes from the potentially unaligned packed planes.
inline __m128i Load8(const uint8_t* src) {
  auto bytes = _mm_setzero_si128();
  std::memcpy(&bytes, src, 8);
  return bytes;
}

inline Chroma8 LoadChroma8(const uint8_t* uv) {
  auto chroma = _mm_unpacklo_epi8(Load8(uv), _mm_setzero_si128());
  chroma = _mm_sub_epi16(chroma, _mm_set1_epi16(128));

  // Each 32-bit lane combines one (u,v) pair, then duplicates horizontally.
  const auto red =
      _mm_madd_epi16(chroma, _mm_setr_epi16(0, 409, 0, 409, 0, 409, 0, 409));
  const auto green = _mm_madd_epi16(
      chroma, _mm_setr_epi16(-100, -208, -100, -208, -100, -208, -100, -208));
  const auto blue =
      _mm_madd_epi16(chroma, _mm_setr_epi16(516, 0, 516, 0, 516, 0, 516, 0));

  return {_mm_unpacklo_epi32(red, red), _mm_unpackhi_epi32(red, red),
          _mm_unpacklo_epi32(green, green), _mm_unpackhi_epi32(green, green),
          _mm_unpacklo_epi32(blue, blue), _mm_unpackhi_epi32(blue, blue)};
}

inline __m128i ConvertChannel8(__m128i y0, __m128i y1,
                               __m128i chroma0, __m128i chroma1) {
  // Same 32-bit sums and rounding as scalar. Saturate only after shifting.
  const auto low = _mm_srai_epi32(_mm_add_epi32(y0, chroma0), 8);
  const auto high = _mm_srai_epi32(_mm_add_epi32(y1, chroma1), 8);
  const auto values = _mm_packs_epi32(low, high);
  return _mm_packus_epi16(values, values);
}

inline void StoreRow8(const uint8_t* y, const Chroma8& c, uint8_t* dst) {
  const auto zero = _mm_setzero_si128();
  const auto y_bytes = _mm_subs_epu8(Load8(y), _mm_set1_epi8(16));
  const auto y_words = _mm_unpacklo_epi8(y_bytes, zero);
  const auto y0 = _mm_add_epi32(
      _mm_madd_epi16(_mm_unpacklo_epi16(y_words, zero), _mm_set1_epi32(298)),
      _mm_set1_epi32(128));
  const auto y1 = _mm_add_epi32(
      _mm_madd_epi16(_mm_unpackhi_epi16(y_words, zero), _mm_set1_epi32(298)),
      _mm_set1_epi32(128));
  const auto red = ConvertChannel8(y0, y1, c.r0, c.r1);
  const auto green = ConvertChannel8(y0, y1, c.g0, c.g1);
  const auto blue = ConvertChannel8(y0, y1, c.b0, c.b1);
  const auto rg = _mm_unpacklo_epi8(red, green);
  const auto ba = _mm_unpacklo_epi8(blue, _mm_set1_epi32(-1));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_unpacklo_epi16(rg, ba));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 16), _mm_unpackhi_epi16(rg, ba));
}
#endif

}  // namespace nv12_rgba_detail

// The ABI supplies packed studio-range NV12, and Flutter expects RGBA bytes.
// The caller validates buffer sizes and positive even dimensions. NV12 chroma
// is shared across a 2x2 luma block; compute its contributions once per block.
inline void ConvertNv12ToRgba(const uint8_t* nv12, size_t width, size_t height,
                             uint8_t* rgba) {
  using namespace nv12_rgba_detail;
  const size_t rgba_stride = width * 4;
  const uint8_t* uv = nv12 + width * height;
  for (size_t row = 0; row < height; row += 2) {
    const uint8_t* y0 = nv12 + row * width;
    const uint8_t* y1 = y0 + width;
    uint8_t* dst0 = rgba + row * rgba_stride;
    uint8_t* dst1 = dst0 + rgba_stride;
    size_t col = 0;
#ifdef FARLINK_NV12_RGBA_SSE2
    for (; col + 8 <= width; col += 8) {
      const auto chroma = LoadChroma8(uv + col);
      StoreRow8(y0 + col, chroma, dst0 + col * 4);
      StoreRow8(y1 + col, chroma, dst1 + col * 4);
    }
#endif
    for (; col < width; col += 2) {
      const int u = static_cast<int>(uv[col]) - 128;
      const int v = static_cast<int>(uv[col + 1]) - 128;
      const int r = 409 * v;
      const int g = -100 * u - 208 * v;
      const int b = 516 * u;
      const size_t offset = col * 4;
      StorePixel(y0[col], r, g, b, dst0 + offset);
      StorePixel(y0[col + 1], r, g, b, dst0 + offset + 4);
      StorePixel(y1[col], r, g, b, dst1 + offset);
      StorePixel(y1[col + 1], r, g, b, dst1 + offset + 4);
    }
    uv += width;
  }
}

}  // namespace farlink::windows_runner

#undef FARLINK_NV12_RGBA_SSE2

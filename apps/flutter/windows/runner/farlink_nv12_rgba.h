#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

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

namespace nv12_rgba_detail {

// Persistent 3-worker horizontal stripe pool (4 threads total with caller)
// so 2K/4K 120Hz frame conversion never spawns threads per frame and stays
// well inside an 8 ms frame budget on Windows controllers.
class StripePool {
 public:
  static StripePool& Instance() {
    static StripePool pool;
    return pool;
  }

  void Run(size_t rows, size_t step,
           const std::function<void(size_t, size_t)>& fn) {
    const size_t chunks = worker_count_ + 1;
    if (chunks <= 1 || rows < step * chunks) {
      fn(0, rows);
      return;
    }
    std::lock_guard<std::mutex> call_lock(call_mutex_);
    const size_t total_steps = rows / step;
    const size_t steps_per_chunk = (total_steps + chunks - 1) / chunks;
    fn_ = &fn;
    rows_ = rows;
    step_ = step;
    steps_per_chunk_ = steps_per_chunk;
    remaining_.store(worker_count_, std::memory_order_release);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++generation_;
    }
    cv_.notify_all();
    // Caller processes chunk 0.
    const size_t begin0 = 0;
    const size_t end0 = (std::min)(rows, steps_per_chunk * step);
    if (begin0 < end0) fn(begin0, end0);
    if (remaining_.load(std::memory_order_acquire) > 0) {
      std::unique_lock<std::mutex> done_lock(done_mutex_);
      done_cv_.wait(done_lock, [this] {
        return remaining_.load(std::memory_order_acquire) == 0;
      });
    }
    fn_ = nullptr;
  }

 private:
  StripePool() {
    const unsigned hw = std::thread::hardware_concurrency();
    worker_count_ = hw >= 4 ? 3 : (hw > 1 ? hw - 1 : 0);
    workers_.reserve(worker_count_);
    for (size_t i = 0; i < worker_count_; ++i) {
      workers_.emplace_back([this, idx = i + 1] { Loop(idx); });
    }
  }

  ~StripePool() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stop_ = true;
      ++generation_;
    }
    cv_.notify_all();
    for (auto& t : workers_) {
      if (t.joinable()) t.join();
    }
  }

  void Loop(size_t chunk_index) {
    uint64_t seen = 0;
    while (true) {
      {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this, seen] { return generation_ != seen || stop_; });
        if (stop_) return;
        seen = generation_;
      }
      const size_t begin = chunk_index * steps_per_chunk_ * step_;
      const size_t end =
          (std::min)(rows_, (chunk_index + 1) * steps_per_chunk_ * step_);
      if (begin < end && fn_) (*fn_)(begin, end);
      if (remaining_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard<std::mutex> done_lock(done_mutex_);
        done_cv_.notify_one();
      }
    }
  }

  size_t worker_count_ = 0;
  std::vector<std::thread> workers_;
  std::mutex call_mutex_;
  std::mutex mutex_;
  std::condition_variable cv_;
  std::mutex done_mutex_;
  std::condition_variable done_cv_;
  uint64_t generation_ = 0;
  bool stop_ = false;
  std::atomic<size_t> remaining_{0};
  const std::function<void(size_t, size_t)>* fn_ = nullptr;
  size_t rows_ = 0;
  size_t step_ = 1;
  size_t steps_per_chunk_ = 1;
};

inline void ConvertNv12ToRgbaRows(const uint8_t* nv12, size_t width,
                                  size_t height, size_t row_begin,
                                  size_t row_end, uint8_t* rgba) {
  const size_t rgba_stride = width * 4;
  const uint8_t* uv = nv12 + width * height + (row_begin / 2) * width;
  for (size_t row = row_begin; row < row_end; row += 2) {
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

inline void ConvertBgraToRgbaRows(const uint8_t* bgra, size_t width,
                                  size_t row_begin, size_t row_end,
                                  uint8_t* rgba) {
  const size_t row_bytes = width * 4;
#ifdef FARLINK_NV12_RGBA_SSE2
  const __m128i mask_r = _mm_set1_epi32(0x00FF0000);
  const __m128i mask_g = _mm_set1_epi32(0x0000FF00);
  const __m128i mask_b = _mm_set1_epi32(0x000000FF);
  const __m128i alpha = _mm_set1_epi32(static_cast<int>(0xFF000000u));
#endif
  for (size_t row = row_begin; row < row_end; ++row) {
    const uint8_t* src = bgra + row * row_bytes;
    uint8_t* dst = rgba + row * row_bytes;
    size_t i = 0;
#ifdef FARLINK_NV12_RGBA_SSE2
    for (; i + 16 <= row_bytes; i += 16) {
      const __m128i px =
          _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
      const __m128i r = _mm_srli_epi32(_mm_and_si128(px, mask_r), 16);
      const __m128i b = _mm_slli_epi32(_mm_and_si128(px, mask_b), 16);
      const __m128i g = _mm_and_si128(px, mask_g);
      const __m128i out = _mm_or_si128(_mm_or_si128(r, g), _mm_or_si128(b, alpha));
      _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), out);
    }
#endif
    for (; i < row_bytes; i += 4) {
      dst[i + 0] = src[i + 2];
      dst[i + 1] = src[i + 1];
      dst[i + 2] = src[i + 0];
      dst[i + 3] = 255;
    }
  }
}

}  // namespace nv12_rgba_detail

// The ABI supplies packed studio-range NV12, and Flutter expects RGBA bytes.
// The caller validates buffer sizes and positive even dimensions. NV12 chroma
// is shared across a 2x2 luma block; compute its contributions once per block.
inline void ConvertNv12ToRgba(const uint8_t* nv12, size_t width, size_t height,
                             uint8_t* rgba) {
  using namespace nv12_rgba_detail;
  if (width * height >= 1920 * 1080) {
    StripePool::Instance().Run(height, 2, [&](size_t begin, size_t end) {
      ConvertNv12ToRgbaRows(nv12, width, height, begin, end, rgba);
    });
    return;
  }
  ConvertNv12ToRgbaRows(nv12, width, height, 0, height, rgba);
}

inline void ConvertBgraToRgba(const uint8_t* bgra, size_t width, size_t height,
                              uint8_t* rgba) {
  using namespace nv12_rgba_detail;
  if (width * height >= 1920 * 1080) {
    StripePool::Instance().Run(height, 1, [&](size_t begin, size_t end) {
      ConvertBgraToRgbaRows(bgra, width, begin, end, rgba);
    });
    return;
  }
  ConvertBgraToRgbaRows(bgra, width, 0, height, rgba);
}

}  // namespace farlink::windows_runner

#undef FARLINK_NV12_RGBA_SSE2

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <utility>

#include "farlink_nv12_rgba.h"

namespace farlink::windows_runner {

struct NativePixelFrame {
  size_t width = 0;
  size_t height = 0;

  uint8_t* pixels() { return pixels_.get(); }
  const uint8_t* pixels() const { return pixels_.get(); }
  bool HasRgbaCapacity(size_t bytes) const { return capacity_ >= bytes; }

  bool WriteNv12(const uint8_t* src, size_t w, size_t h) {
    return WriteNv12(src, w, h, [](size_t bytes) {
      return std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[bytes]);
    });
  }

  // The caller validates packed NV12 size and dimensions. Allow tests to
  // inject a failed allocation through the same update path as the runner.
  template <typename Allocate>
  bool WriteNv12(const uint8_t* src, size_t w, size_t h, Allocate&& allocate) {
    const size_t bytes = w * h * 4;
    if (bytes > capacity_) {
      // The converter overwrites all valid bytes. Do not zero-fill the new
      // backing or copy the old one. On OOM leave the last frame untouched.
      auto grown = allocate(bytes);
      if (!grown) return false;
      pixels_ = std::move(grown);
      capacity_ = bytes;
    }
    ConvertNv12ToRgba(src, w, h, pixels_.get());
    width = w;
    height = h;
    return true;
  }

  bool WriteBgra(const uint8_t* src, size_t w, size_t h) {
    return WriteBgra(src, w, h, [](size_t bytes) {
      return std::unique_ptr<uint8_t[]>(new (std::nothrow) uint8_t[bytes]);
    });
  }

  template <typename Allocate>
  bool WriteBgra(const uint8_t* src, size_t w, size_t h, Allocate&& allocate) {
    const size_t bytes = w * h * 4;
    if (bytes > capacity_) {
      auto grown = allocate(bytes);
      if (!grown) return false;
      pixels_ = std::move(grown);
      capacity_ = bytes;
    }
    uint8_t* dst = pixels_.get();
    for (size_t i = 0; i < bytes; i += 4) {
      dst[i + 0] = src[i + 2];
      dst[i + 1] = src[i + 1];
      dst[i + 2] = src[i + 0];
      dst[i + 3] = 255;
    }
    width = w;
    height = h;
    return true;
  }

 private:
  std::unique_ptr<uint8_t[]> pixels_;
  size_t capacity_ = 0;
};

// Hold the same publication/raster-acquire lock from selection through write.
// Existing leases may release while locked; new ones cannot appear.
// Examine references only: copying a shared_ptr would change eligibility.
template <size_t SlotCount>
size_t FindWritablePixelFrameSlot(
    const std::array<std::shared_ptr<NativePixelFrame>, SlotCount>& frames,
    const std::shared_ptr<NativePixelFrame>& latest, size_t rgba_bytes) {
  size_t first = SlotCount;
  for (size_t i = 0; i < SlotCount; ++i) {
    const auto& frame = frames[i];
    if (frame && frame.use_count() > (frame == latest ? 2 : 1)) continue;
    if (first == SlotCount) first = i;
    if (frame && frame->HasRgbaCapacity(rgba_bytes)) return i;
  }
  return first;
}

}  // namespace farlink::windows_runner

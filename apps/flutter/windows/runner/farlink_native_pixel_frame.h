#pragma once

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

 private:
  std::unique_ptr<uint8_t[]> pixels_;
  size_t capacity_ = 0;
};

}  // namespace farlink::windows_runner

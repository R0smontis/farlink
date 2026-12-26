#pragma once

#include <algorithm>
#include <cstdint>
#include <mutex>

namespace farlink::windows_runner {

struct RemoteFrameSize {
  uint32_t width = 0;
  uint32_t height = 0;
};

inline RemoteFrameSize FitRemoteFrame(uint32_t width, uint32_t height,
                                      int64_t max_width, int64_t max_height) {
  if (!width || !height || width > 16384 || height > 16384 ||
      max_width <= 0 || max_height <= 0) return {};
  // Bound the Dart integers before multiplying. Round the unconstrained
  // dimension to the nearest pixel, including for one-pixel thumbnails.
  const auto w = static_cast<uint32_t>(std::min<int64_t>(width, max_width));
  const auto h = static_cast<uint32_t>(std::min<int64_t>(height, max_height));
  if (w * height <= h * width) {
    return {w, std::max(1u, (w * height + width / 2) / width)};
  }
  return {std::max(1u, (h * width + height / 2) / height), h};
}

// One per registration, even when Flutter reuses a numeric texture ID.
// Limit outstanding readbacks so requests cannot exhaust the frame pool.
class RemoteFrameRequests {
 public:
  bool Begin() {
    std::lock_guard lock(mutex_);
    if (!registered_ || busy_) return false;
    busy_ = true;
    return true;
  }

  void Invalidate() {
    std::lock_guard lock(mutex_);
    registered_ = false;
  }

  bool IsRegistered() {
    std::lock_guard lock(mutex_);
    return registered_;
  }

  // Serialize the final check and response with unregistration, independent
  // of the locks used by the decoder and the raster thread.
  template <typename Reply>
  void Finish(Reply reply) {
    std::lock_guard lock(mutex_);
    busy_ = false;
    reply(registered_);
  }

 private:
  std::mutex mutex_;
  bool registered_ = true;
  bool busy_ = false;
};

}  // namespace farlink::windows_runner

// SPDX-License-Identifier: GPL-3.0-only
#ifndef FARLINK_INTERNAL_CORE_VIDEO_BRIDGE_H_
#define FARLINK_INTERNAL_CORE_VIDEO_BRIDGE_H_

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "farlink_core.h"
#include "platform/video_renderer.h"

namespace crossdesk {
namespace core_detail {
namespace {  // Internal to the core implementation, not exported.

// Per-session bridge from MiniRTC's decode callback to the Flutter native
// plugin. The public callback lends its pixels only for the call; a close
// preview can independently pin an immutable snapshot without holding a lock
// across a frame-sized copy or the callback.
class CoreVideoBridge final : public VideoRenderer {
 public:
  CoreVideoBridge(std::string remote_id, std::shared_ptr<std::mutex> cb_mutex,
                  std::shared_ptr<FarlinkVideoFrameCallback> cb_fn,
                  std::shared_ptr<void*> cb_user_data)
      : remote_id_(std::move(remote_id)),
        cb_mutex_(std::move(cb_mutex)),
        cb_fn_(std::move(cb_fn)),
        cb_user_data_(std::move(cb_user_data)) {}

  bool IsReady() const override { return true; }
  bool IsActive() const override { return true; }
  bool PresentsIndependently() const override { return true; }

  bool SetSelectedStream(std::string remote_id) override {
    std::lock_guard lock(frame_mutex_);
    if (remote_id_ != remote_id) {
      remote_id_ = std::move(remote_id);
      ResetFrames();
    }
    return true;
  }

  void DiscardStream(std::string_view) override {
    std::lock_guard lock(frame_mutex_);
    ResetFrames();
  }

  SubmitResult SubmitNativeFrame(std::string_view remote_id,
                                 const MiniRtcNativeVideoFrame& frame,
                                 VideoLatencyFrame) override {
    if (frame.width == 0 || frame.height == 0 || frame.width > 16384 ||
        frame.height > 16384 || (frame.width & 1) || (frame.height & 1)) {
      return SubmitResult::failed;
    }
    const int width = static_cast<int>(frame.width);
    const int height = static_cast<int>(frame.height);
    if (frame.type == MiniRtcNativeVideoFrameCVPixelBuffer) {
      void* buffer = frame.payload.cv_pixel_buffer;
      if (!buffer) return SubmitResult::failed;
      return Dispatch(remote_id, width, height, nullptr, 0, buffer)
                 ? SubmitResult::submitted
                 : SubmitResult::dropped;
    }
    if (!frame.owner || !frame.copy_to_nv12) return SubmitResult::failed;

    // Keep device readback and delivery ordered as before. As with the
    // original bridge, the packed/CPU-native and CVPixelBuffer paths do not
    // use this hardware lock.
    std::unique_lock gpu_delivery(gpu_delivery_mutex_, std::defer_lock);
    if (frame.type != MiniRtcNativeVideoFrameCpuNv12) gpu_delivery.lock();

    std::shared_ptr<PackedFrame> writable;
    uint64_t generation;
    {
      std::lock_guard lock(frame_mutex_);
      writable = std::move(spare_);
      generation = generation_;
    }
    if (!writable) writable = std::make_shared<PackedFrame>();
    const size_t size = static_cast<size_t>(width) * height * 3 / 2;
    writable->pixels.resize(size);
    writable->width = width;
    writable->height = height;
    // One materialization for both the callback and snapshot. This covers
    // padded CPU NV12 as well as native GPU readback without lending a decoder
    // surface beyond its callback or assuming both source planes are packed.
    if (frame.copy_to_nv12(frame.owner, writable->pixels.data(), size) != 0) {
      std::lock_guard lock(frame_mutex_);
      if (generation_ == generation && !spare_) spare_ = std::move(writable);
      // The dispatcher retries CPU-native materialization only on failed.
      // This backend has already tried it; leave the last good frame visible.
      return frame.type == MiniRtcNativeVideoFrameCpuNv12
                 ? SubmitResult::dropped
                 : SubmitResult::failed;
    }
    auto published = std::shared_ptr<const PackedFrame>(writable);
    {
      std::lock_guard lock(frame_mutex_);
      if (generation_ != generation) return SubmitResult::dropped;
      if (latest_.use_count() == 1) spare_ = std::move(latest_);
      latest_ = std::move(writable);
    }
    Dispatch(remote_id, width, height, published->pixels.data(), size, nullptr);
    return SubmitResult::submitted;
  }

  SubmitResult SubmitNv12(std::string_view remote_id, const uint8_t* data,
                          size_t size, int width, int height,
                          VideoLatencyFrame) override {
    if (!data || size == 0 || width <= 0 || height <= 0)
      return SubmitResult::failed;
    {
      std::lock_guard lock(frame_mutex_);
      // Plain CPU input has no owner to retain; preserve the snapshot copy.
      // Reuse its single slot when no reader/callback still uses it.
      if (latest_.use_count() != 1)
        latest_ = spare_ ? std::move(spare_) : std::make_shared<PackedFrame>();
      latest_->pixels.assign(data, data + size);
      latest_->width = width;
      latest_->height = height;
    }
    Dispatch(remote_id, width, height, data, size, nullptr);
    return SubmitResult::submitted;
  }

  SubmitResult SubmitCachedNv12(std::string_view remote_id, const uint8_t* data,
                               size_t size, int width, int height,
                               VideoLatencyFrame timing) override {
    return SubmitNv12(remote_id, data, size, width, height, timing);
  }

  bool CopyLatestNv12(std::string_view, std::vector<unsigned char>* output,
                     int* width, int* height) const override {
    std::shared_ptr<const PackedFrame> snapshot;
    {
      std::lock_guard lock(frame_mutex_);
      snapshot = latest_;
    }
    if (!snapshot || snapshot->pixels.empty()) return false;
    if (output) *output = snapshot->pixels;
    if (width) *width = snapshot->width;
    if (height) *height = snapshot->height;
    return true;
  }

 private:
  struct PackedFrame {
    std::vector<unsigned char> pixels;
    int width = 0;
    int height = 0;
  };

  // Requires frame_mutex_. Invalidate any materialization already in progress.
  void ResetFrames() {
    ++generation_;
    latest_.reset();
    spare_.reset();
  }

  bool Dispatch(std::string_view remote_id, int width, int height,
                const uint8_t* data, size_t size, void* native_buffer) {
    const uint64_t seq = ++sequence_;
    FarlinkVideoFrameCallback fn;
    void* ud;
    {
      std::lock_guard lock(*cb_mutex_);
      fn = *cb_fn_;
      ud = *cb_user_data_;
    }
    if (!fn) return false;
    std::string id;
    if (!remote_id.empty()) {
      id = remote_id;
    } else {
      std::lock_guard lock(frame_mutex_);
      id = remote_id_;
    }
    fn(ud, id.c_str(), width, height, data, size, native_buffer, seq);
    return true;
  }

  std::string remote_id_;
  std::shared_ptr<std::mutex> cb_mutex_;
  std::shared_ptr<FarlinkVideoFrameCallback> cb_fn_;
  std::shared_ptr<void*> cb_user_data_;

  std::mutex gpu_delivery_mutex_;
  mutable std::mutex frame_mutex_;
  uint64_t generation_ = 0;
  std::shared_ptr<PackedFrame> latest_;
  std::shared_ptr<PackedFrame> spare_;
  std::atomic<uint64_t> sequence_{0};
};

}  // namespace
}  // namespace core_detail
}  // namespace crossdesk

#endif

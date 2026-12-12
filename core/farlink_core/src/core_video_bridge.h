// SPDX-License-Identifier: GPL-3.0-only
#ifndef FARLINK_INTERNAL_CORE_VIDEO_BRIDGE_H_
#define FARLINK_INTERNAL_CORE_VIDEO_BRIDGE_H_

#include <atomic>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "farlink_core.h"
#include "platform/video_renderer.h"
#ifdef __APPLE__
#include "platform/macos/video_true_color.h"
#include "platform/macos/video_pixel_format.h"
#endif

namespace crossdesk {
namespace core_detail {
namespace {  // Internal to the core implementation, not exported.

// Per-session bridge from MiniRTC's decode callback to the Flutter native
// plugin. The public callback lends its pixels only for the call; a close
// preview can independently pin an immutable snapshot without holding a lock
// across a frame-sized copy or the callback.
class CoreVideoBridge final : public VideoRenderer {
  enum class Format { unknown, cpu_nv12, apple_nv12, true_color_8, true_color_10, unsupported_hdr };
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

  struct Output {
    const char* chroma;
    int decoded_bits;
    const char* texture;
    bool hdr_input;
  };

  Output MediaOutput() const {
    switch (media_output_.load()) {
      case Format::cpu_nv12:
#ifdef _WIN32
        return {"420", 8, "rgba8", false};
#else
        return {"420", 8, "nv12", false};
#endif
      case Format::apple_nv12: return {"420", 8, "cv_nv12", false};
      case Format::true_color_8: return {"444", 8, "bgra8", false};
      case Format::true_color_10: return {"444", 10, "bgra8", false};
      case Format::unsupported_hdr: return {"unknown", 0, "unknown", true};
      default: return {"unknown", 0, "unknown", false};
    }
  }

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
                                 VideoLatencyFrame timing) override {
    if (frame.width == 0 || frame.height == 0 || frame.width > 16384 ||
        frame.height > 16384 || (frame.width & 1) || (frame.height & 1)) {
      return SubmitResult::failed;
    }
    const int width = static_cast<int>(frame.width);
    const int height = static_cast<int>(frame.height);
    if (frame.type == MiniRtcNativeVideoFrameCVPixelBuffer) {
      void* buffer = frame.payload.cv_pixel_buffer;
      if (!buffer) return SubmitResult::failed;
#ifdef __APPLE__
      const auto pixel_buffer = static_cast<CVPixelBufferRef>(buffer);
      const auto generation = generation_.load();
      if (MacPixelBufferHdr(pixel_buffer)) {
        std::lock_guard lock(frame_mutex_);
        if (generation_ == generation) media_output_ = Format::unsupported_hdr;
        return SubmitResult::dropped;
      }
      const auto format = CVPixelBufferGetPixelFormatType(pixel_buffer);
      if (const int bit_depth = MacTrueColorBitDepth(format)) {
        std::lock_guard lock(gpu_delivery_mutex_);
        const auto output = true_color_texture_.Convert(pixel_buffer);
        if (!output) return SubmitResult::dropped;
        const auto format = bit_depth == 10 ? Format::true_color_10 : Format::true_color_8;
        const bool submitted = Dispatch(remote_id, width, height, nullptr, 0, output, format, generation);
        if (submitted) timing.MarkSubmitted();
        CFRelease(output);
        return submitted ? SubmitResult::submitted : SubmitResult::dropped;
      }
      if (!IsMacNv12(format)) return SubmitResult::dropped;
      if (Dispatch(remote_id, width, height, nullptr, 0, buffer, Format::apple_nv12, generation)) {
        timing.MarkSubmitted();
        return SubmitResult::submitted;
      }
#endif
      return SubmitResult::dropped;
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
    if (!Dispatch(remote_id, width, height, published->pixels.data(), size, nullptr,
                  Format::cpu_nv12, generation))
      return SubmitResult::dropped;
    timing.MarkSubmitted();
    return SubmitResult::submitted;
  }

  SubmitResult SubmitNv12(std::string_view remote_id, const uint8_t* data,
                          size_t size, int width, int height,
                          VideoLatencyFrame timing) override {
    if (!data || width <= 0 || height <= 0 || width > 16384 || height > 16384 ||
        (width & 1) || (height & 1) || size < static_cast<size_t>(width) * height * 3 / 2)
      return SubmitResult::failed;
    uint64_t generation;
    {
      std::lock_guard lock(frame_mutex_);
      generation = generation_;
      // Plain CPU input has no owner to retain; preserve the snapshot copy.
      // Reuse its single slot when no reader/callback still uses it.
      if (latest_.use_count() != 1)
        latest_ = spare_ ? std::move(spare_) : std::make_shared<PackedFrame>();
      latest_->pixels.assign(data, data + size);
      latest_->width = width;
      latest_->height = height;
    }
    if (!Dispatch(remote_id, width, height, data, size, nullptr, Format::cpu_nv12, generation))
      return SubmitResult::dropped;
    timing.MarkSubmitted();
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
    media_output_ = Format::unknown;
    ++generation_;
    latest_.reset();
    spare_.reset();
  }

 public:
  void EndDelivery() {
    // Wait for all in-flight callbacks before Flutter retires its texture.
    std::unique_lock delivery_lock(delivery_mutex_);
    delivering_ = false;
  }

 private:
  bool Dispatch(std::string_view remote_id, int width, int height,
                const uint8_t* data, size_t size, void* native_buffer, Format format,
                uint64_t generation) {
    std::shared_lock delivery_lock(delivery_mutex_);
    if (!delivering_) return false;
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
    {
      std::lock_guard lock(frame_mutex_);
      if (generation_ != generation) return false;
      media_output_ = format;
      id = remote_id.empty() ? std::string_view(remote_id_) : remote_id;
    }
    fn(ud, id.c_str(), width, height, data, size, native_buffer, seq);
    return true;
  }

  std::string remote_id_;
  std::shared_ptr<std::mutex> cb_mutex_;
  std::shared_ptr<FarlinkVideoFrameCallback> cb_fn_;
  std::shared_ptr<void*> cb_user_data_;

  std::shared_mutex delivery_mutex_;
  std::mutex gpu_delivery_mutex_;
  mutable std::mutex frame_mutex_;
  std::atomic<uint64_t> generation_{0};
  std::shared_ptr<PackedFrame> latest_;
  std::shared_ptr<PackedFrame> spare_;
  std::atomic<uint64_t> sequence_{0};
  bool delivering_ = true;  // Guarded by delivery_mutex_ (shared read, unique write).
  std::atomic<Format> media_output_{Format::unknown};
#ifdef __APPLE__
  MacTrueColorTexture true_color_texture_;
#endif
};

}  // namespace
}  // namespace core_detail
}  // namespace crossdesk

#endif

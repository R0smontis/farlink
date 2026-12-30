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
#include "i444_frame.h"
#include "platform/video_renderer.h"
#ifdef _WIN32
#include <d3d11.h>
#include <wrl/client.h>
#include "platform/common/gui/native_video_frame_ref.h"
#endif
#ifdef __APPLE__
#include "macos_sdr_444.h"
#include "platform/macos/video_true_color.h"
#include "platform/macos/video_pixel_format.h"
#include <sdr_color.h>
#include <type_traits>
#endif

namespace crossdesk {
namespace core_detail {
namespace {  // Internal to the core implementation, not exported.

// Per-session bridge from MiniRTC's decode callback to the Flutter native
// plugin. The public callback lends its pixels only for the call; a close
// preview can independently pin an immutable snapshot without holding a lock
// across a frame-sized copy or the callback.
class CoreVideoBridge final : public VideoRenderer, public std::enable_shared_from_this<CoreVideoBridge> {
  enum class Format { unknown, cpu_nv12, cpu_bgra_420, apple_nv12, true_color_8, true_color_10,
                      dxgi_420_8, dxgi_444_8, dxgi_444_10, hdr_10, hdr_444, unsupported_hdr };
 public:
  CoreVideoBridge(std::string remote_id, std::shared_ptr<std::mutex> cb_mutex,
                  std::shared_ptr<FarlinkVideoFrameCallback> cb_fn,
                  std::shared_ptr<void*> cb_user_data)
      : remote_id_(std::move(remote_id)),
        cb_mutex_(std::move(cb_mutex)),
        cb_fn_(std::move(cb_fn)),
        cb_user_data_(std::move(cb_user_data)) {}

#ifdef _WIN32
  void SetWindowsSink(std::shared_ptr<FarlinkWindowsVideoSink> sink) {
    windows_sink_ = std::move(sink);
  }
#endif

  bool IsReady() const override { return true; }
  bool IsActive() const override { return true; }
  bool PresentsIndependently() const override { return true; }

  void SetHdrOutputEnabled(bool enabled) {
    hdr_output_enabled_.store(enabled, std::memory_order_relaxed);
  }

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
      case Format::cpu_bgra_420: return {"420", 8, "bgra8", false};
      case Format::apple_nv12: return {"420", 8, "cv_nv12", false};
      case Format::true_color_8: return {"444", 8, "bgra8", false};
      case Format::true_color_10: return {"444", 10, "bgra8", false};
      case Format::dxgi_420_8: return {"420", 8, "dxgi_bgra8", false};
      case Format::dxgi_444_8: return {"444", 8, "dxgi_bgra8", false};
      case Format::dxgi_444_10: return {"444", 10, "dxgi_bgra8", false};
      case Format::hdr_10: return {"420", 10, "hdr10", true};
      case Format::hdr_444: return {"444", 10, "hdr10", true};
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
    const bool planar = frame.type == MiniRtcNativeVideoFrameCpuI444;
    if (planar && !minirtc::ValidI444(frame)) return SubmitResult::failed;
    if (planar && frame.payload.cpu_i444.hdr10) {
#ifdef __APPLE__
      if (hdr_output_enabled_.load(std::memory_order_relaxed)) {
        const auto generation = generation_.load();
        const NativeBuffer buffer(PackMacHdr(frame), CVPixelBufferRelease);
        if (buffer && Dispatch(remote_id, width, height, nullptr, 0, buffer.get(), Format::hdr_444, generation)) {
          timing.MarkSubmitted();
          return SubmitResult::submitted;
        }
      }
#endif
      // Never pass PQ through the SDR BT.709 converter on decoder fallback.
      media_output_ = Format::unsupported_hdr;
      return SubmitResult::dropped;
    }
    const auto planar_format = planar && frame.payload.cpu_i444.bit_depth == 10
        ? Format::true_color_10 : Format::true_color_8;
#ifdef __APPLE__
    if (planar) {
      const auto generation = generation_.load();
      std::lock_guard lock(gpu_delivery_mutex_);
      const NativeBuffer buffer(true_color_texture_.Allocate(width, height), CVPixelBufferRelease);
      if (!buffer || CVPixelBufferLockBaseAddress(buffer.get(), 0) != kCVReturnSuccess)
        return SubmitResult::failed;
      ConvertPlanar(frame, static_cast<uint8_t*>(CVPixelBufferGetBaseAddress(buffer.get())),
                    CVPixelBufferGetBytesPerRow(buffer.get()));
      CVPixelBufferUnlockBaseAddress(buffer.get(), 0);
      if (!Dispatch(remote_id, width, height, nullptr, 0, buffer.get(), planar_format, generation))
        return SubmitResult::dropped;
      timing.MarkSubmitted();
      return SubmitResult::submitted;
    }
#endif
    if (frame.type == MiniRtcNativeVideoFrameCVPixelBuffer) {
      void* buffer = frame.payload.cv_pixel_buffer;
      if (!buffer) return SubmitResult::failed;
#ifdef __APPLE__
      const auto pixel_buffer = static_cast<CVPixelBufferRef>(buffer);
      const auto generation = generation_.load();
      if (MacPixelBufferHdr(pixel_buffer)) {
        if (!hdr_output_enabled_.load(std::memory_order_relaxed)) {
          std::lock_guard lock(frame_mutex_);
          if (generation_ == generation) media_output_ = Format::unsupported_hdr;
          return SubmitResult::dropped;
        }
        const auto format = CVPixelBufferGetPixelFormatType(pixel_buffer);
        const bool full_chroma = MacTrueColorBitDepth(format) == 10;
        if (!full_chroma && format != kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange &&
            format != kCVPixelFormatType_420YpCbCr10BiPlanarFullRange) {
          media_output_ = Format::unsupported_hdr;
          return SubmitResult::dropped;
        }
        if (Dispatch(remote_id, width, height, nullptr, 0, buffer,
                     full_chroma ? Format::hdr_444 : Format::hdr_10, generation)) {
          timing.MarkSubmitted();
          return SubmitResult::submitted;
        }
        return SubmitResult::dropped;
      }
      const auto format = CVPixelBufferGetPixelFormatType(pixel_buffer);
      if (const int bit_depth = MacTrueColorBitDepth(format)) {
        std::lock_guard lock(gpu_delivery_mutex_);
        if (CVPixelBufferGetWidth(pixel_buffer) != frame.width ||
            CVPixelBufferGetHeight(pixel_buffer) != frame.height) return SubmitResult::failed;
        NativeBuffer output(true_color_texture_.Allocate(width, height), CVPixelBufferRelease);
        if (!output) return SubmitResult::dropped;
        const auto format = bit_depth == 10 ? Format::true_color_10 : Format::true_color_8;
        // Don't hold the decoder's output reservation while waiting for color
        // conversion. At most two commands can own extra surfaces per session.
        // Keep the ordered transfer path for overload, startup and other formats.
        const auto weak = weak_from_this();
        uint64_t reserved = 0;
        if (bit_depth == 8 && !weak.expired() && !metal_failed_.load() &&
            metal_pending_.load() < 2) {
          ++metal_pending_;
          reserved = ++sequence_;
          const bool queued = SubmitSdr444Metal(pixel_buffer, output.get(),
              [weak, id = std::string(remote_id), width, height, buffer = output.get(),
               generation, reserved, timing, pixel_buffer](bool ok) {
                if (auto self = weak.lock()) {
                  --self->metal_pending_;
                  if (!ok) {
                    self->metal_failed_.store(true);
                    // The source remains pinned to this completion. Recover
                    // even if this was the last frame of a static desktop.
                    MacTrueColorTexture fallback;
                    if (!fallback.Transfer(pixel_buffer, buffer)) return;
                  }
                  if (self->Dispatch(id, width, height, nullptr, 0, buffer,
                                     Format::true_color_8, generation, reserved))
                    timing.MarkSubmitted();
                }
              });
          if (queued) return SubmitResult::submitted;
          --metal_pending_;
        }
        if (!true_color_texture_.Transfer(pixel_buffer, output.get())) return SubmitResult::dropped;
        const bool submitted = Dispatch(remote_id, width, height, nullptr, 0, output.get(),
                                        format, generation, reserved);
        if (submitted) timing.MarkSubmitted();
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
#ifdef _WIN32
    const bool direct_d3d11_bgra =
        frame.type == MiniRtcNativeVideoFrameD3D11Bgra &&
        frame.payload.d3d11_bgra.texture != nullptr &&
        frame.payload.d3d11_bgra.device != nullptr;
    const auto bits = direct_d3d11_bgra ? frame.payload.d3d11_bgra.source_444_bits : 0;
    // A 4:2:0 decoder sets source_444_bits to zero, but its post-conversion
    // BGRA surface can still be shared. Only read it back if import fails.
    if (direct_d3d11_bgra && frame.payload.d3d11_bgra.shared_handle && windows_sink_ &&
        frame.owner && frame.retain && frame.release && frame.copy_to_nv12) {
      const auto generation = generation_.load();
      std::shared_lock delivery_lock(delivery_mutex_);
      if (!delivering_) return SubmitResult::dropped;
      FarlinkWindowsVideoSink sink;
      void* user;
      {
        std::lock_guard lock(*cb_mutex_);
        sink = *windows_sink_;
        user = *cb_user_data_;
      }
      if (sink.submit) {
        const auto& gpu = frame.payload.d3d11_bgra;
        const FarlinkD3D11Frame surface{gpu.device, gpu.shared_handle, frame.owner,
                                        frame.retain, frame.release, frame.width, frame.height,
                                        bits && hdr_output_enabled_.load() ? gpu.hdr10_texture : nullptr};
        const std::string id(remote_id);
        if (sink.submit(user, id.c_str(), &surface)) {
          std::lock_guard lock(frame_mutex_);
          if (generation != generation_) return SubmitResult::dropped;
          latest_gpu_ = NativeVideoFrameRef(&frame);
          latest_.reset();
          spare_.reset();
          media_output_ = surface.hdr10_texture ? Format::hdr_444 :
                          bits == 10 ? Format::dxgi_444_10 :
                          bits == 8 ? Format::dxgi_444_8 : Format::dxgi_420_8;
          timing.MarkSubmitted();
          return SubmitResult::submitted;
        }
      }
    }
#else
    constexpr int bits = 0;
    constexpr bool direct_d3d11_bgra = false;
#endif
    if (!planar && !direct_d3d11_bgra && (!frame.owner || !frame.copy_to_nv12))
      return SubmitResult::failed;

    // Keep device readback and delivery ordered as before. As with the
    // original bridge, the packed/CPU-native and CVPixelBuffer paths do not
    // use this hardware lock.
    std::unique_lock gpu_delivery(gpu_delivery_mutex_, std::defer_lock);
    if (!planar && frame.type != MiniRtcNativeVideoFrameCpuNv12) gpu_delivery.lock();

    std::shared_ptr<PackedFrame> writable;
    uint64_t generation;
    {
      std::lock_guard lock(frame_mutex_);
      writable = std::move(spare_);
      generation = generation_;
    }
    if (!writable) writable = std::make_shared<PackedFrame>();
    const size_t pixels = static_cast<size_t>(width) * height;
    const bool emit_bgra = planar || direct_d3d11_bgra;
    const size_t size = emit_bgra ? pixels * 4 : pixels * 3 / 2;
    writable->bgra = emit_bgra;
    writable->pixels.resize(size);
    writable->width = width;
    writable->height = height;
    // One materialization for both the callback and snapshot. On Windows,
    // D3D11BgraFrame is already GPU-converted BGRA8: read it back directly as
    // BGRA instead of doing a redundant CPU BGRA->NV12->RGBA roundtrip!
    bool readback_ok = false;
    if (planar) {
      ConvertPlanar(frame, writable->pixels.data(), static_cast<size_t>(width) * 4);
      readback_ok = true;
    }
#ifdef _WIN32
    else if (direct_d3d11_bgra) {
      readback_ok = ReadbackD3d11Bgra(
          static_cast<ID3D11Device*>(frame.payload.d3d11_bgra.device),
          static_cast<ID3D11Texture2D*>(frame.payload.d3d11_bgra.texture),
          width, height, writable->pixels.data());
    }
#endif
    else {
      readback_ok = frame.copy_to_nv12(frame.owner, writable->pixels.data(), size) == 0;
    }
    if (!readback_ok) {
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
#ifdef __APPLE__
      latest_native_.reset();
#endif
#ifdef _WIN32
      latest_gpu_.Reset();
#endif
      if (latest_.use_count() == 1) spare_ = std::move(latest_);
      latest_ = std::move(writable);
    }
    const Format out_fmt = planar ? planar_format :
                           bits == 10 ? Format::true_color_10 :
                           bits == 8 ? Format::true_color_8 :
                           direct_d3d11_bgra ? Format::cpu_bgra_420 : Format::cpu_nv12;
    if (!Dispatch(remote_id, width, height, published->pixels.data(), size, nullptr,
                  out_fmt, generation))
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
#ifdef __APPLE__
      latest_native_.reset();
#endif
#ifdef _WIN32
      latest_gpu_.Reset();
#endif
      // Plain CPU input has no owner to retain; preserve the snapshot copy.
      // Reuse its single slot when no reader/callback still uses it.
      if (latest_.use_count() != 1)
        latest_ = spare_ ? std::move(spare_) : std::make_shared<PackedFrame>();
      latest_->bgra = false;
      size = static_cast<size_t>(width) * height * 3 / 2;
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

  bool CopyLatestNv12(std::string_view id, std::vector<unsigned char>* output,
                      int* width, int* height) const override {
    const auto read = PinLatestNv12(id);
    return read && read(output, width, height);
  }

  Snapshot PinLatestNv12(std::string_view) const override {
    std::lock_guard lock(frame_mutex_);
#ifdef __APPLE__
    if (latest_native_) {
      auto buffer = std::shared_ptr<std::remove_pointer_t<CVPixelBufferRef>>(
          CVPixelBufferRetain(latest_native_.get()), CVPixelBufferRelease);
      return [buffer](auto* output, int* width, int* height) {
        return CopyNativePreview(buffer.get(), output, width, height);
      };
    }
#endif
#ifdef _WIN32
    if (latest_gpu_) {
      return [gpu = latest_gpu_](std::vector<unsigned char>* output, int* width, int* height) {
        const auto* frame = gpu.Get();
        if (width) *width = static_cast<int>(frame->width);
        if (height) *height = static_cast<int>(frame->height);
        if (!output) return true;
        output->resize(static_cast<size_t>(frame->width) * frame->height * 3 / 2);
        return frame->copy_to_nv12 &&
               frame->copy_to_nv12(frame->owner, output->data(), output->size()) == 0;
      };
    }
#endif
    if (!latest_ || latest_->pixels.empty()) return {};
    return [snapshot = latest_](std::vector<unsigned char>* output, int* width, int* height) {
      if (output && snapshot->bgra) {
        // Only a requested screenshot uses the compatibility NV12 format.
        output->resize(static_cast<size_t>(snapshot->width) * snapshot->height * 3 / 2);
        minirtc::WriteNv12(snapshot->width, snapshot->height, output->data(), [&](int x, int y) {
          const auto* p = snapshot->pixels.data() + (static_cast<size_t>(y) * snapshot->width + x) * 4;
          return minirtc::RgbToI444(p[2], p[1], p[0]);
        });
      } else if (output) {
        *output = snapshot->pixels;
      }
      if (width) *width = snapshot->width;
      if (height) *height = snapshot->height;
      return true;
    };
  }

 private:
#ifdef __APPLE__
  using NativeBuffer = std::unique_ptr<std::remove_pointer_t<CVPixelBufferRef>, decltype(&CVPixelBufferRelease)>;

  static bool CopyNativePreview(CVPixelBufferRef buffer, std::vector<uint8_t>* output,
                                int* width, int* height) {
    const size_t w = CVPixelBufferGetWidth(buffer), h = CVPixelBufferGetHeight(buffer);
    if (!w || !h || ((w | h) & 1) || w > 16384 || h > 16384) return false;
    if (width) *width = static_cast<int>(w);
    if (height) *height = static_cast<int>(h);
    if (!output) return true;
    output->resize(w * h * 3 / 2);
    const OSType format = CVPixelBufferGetPixelFormatType(buffer);
    if (format == kCVPixelFormatType_32BGRA) {
      // The true-color renderer already produced BGRA. Convert straight into
      // the caller's packed NV12 buffer, only on a screenshot request.
      void* planes[] = {output->data(), output->data() + w * h};
      size_t widths[] = {w, w / 2}, heights[] = {h, h / 2}, strides[] = {w, w};
      CVPixelBufferRef target = nullptr;
      if (CVPixelBufferCreateWithPlanarBytes(nullptr, w, h,
              kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange, nullptr, 0, 2,
              planes, widths, heights, strides, nullptr, nullptr, nullptr, &target) != kCVReturnSuccess)
        return false;
      NativeBuffer destination(target, CVPixelBufferRelease);
      VTPixelTransferSessionRef transfer = nullptr;
      if (VTPixelTransferSessionCreate(nullptr, &transfer) != noErr) return false;
      VTSessionSetProperty(transfer, kVTPixelTransferPropertyKey_DestinationYCbCrMatrix,
                           kCVImageBufferYCbCrMatrix_ITU_R_601_4);
      const auto status = VTPixelTransferSessionTransferImage(transfer, buffer, destination.get());
      CFRelease(transfer);
      return status == noErr;
    }
    if (!IsMacNv12(format) || CVPixelBufferGetPlaneCount(buffer) != 2 ||
        CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
      return false;
    for (size_t plane = 0; plane < 2; ++plane) {
      const auto* src = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer, plane));
      const auto stride = CVPixelBufferGetBytesPerRowOfPlane(buffer, plane);
      const size_t rows = plane ? h / 2 : h;
      if (!src || stride < w || CVPixelBufferGetHeightOfPlane(buffer, plane) < rows) {
        CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
        return false;
      }
      auto* dst = output->data() + (plane ? w * h : 0);
      for (size_t row = 0; row < rows; ++row)
        std::memcpy(dst + row * w, src + row * stride, w);
    }
    CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
    CFTypeRef matrix = CVBufferCopyAttachment(buffer, kCVImageBufferYCbCrMatrixKey, nullptr);
    minirtc::SdrColor color{format == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
                            matrix && CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2)};
    if (matrix) CFRelease(matrix);
    color.Normalize(output->data(), static_cast<int>(w), static_cast<int>(h));
    return true;
  }
#endif

#ifdef _WIN32
  bool ReadbackD3d11Bgra(ID3D11Device* device, ID3D11Texture2D* texture,
                         int width, int height, uint8_t* dst) {
    if (!device || !texture || !dst || width <= 0 || height <= 0) return false;
    if (d3d11_staging_device_.Get() != device || !d3d11_staging_ ||
        d3d11_staging_w_ != width || d3d11_staging_h_ != height) {
      d3d11_staging_.Reset();
      d3d11_staging_ctx_.Reset();
      d3d11_staging_device_ = device;
      device->GetImmediateContext(&d3d11_staging_ctx_);
      if (!d3d11_staging_ctx_) return false;
      D3D11_TEXTURE2D_DESC desc{};
      texture->GetDesc(&desc);
      desc.Usage = D3D11_USAGE_STAGING;
      desc.BindFlags = 0;
      desc.MiscFlags = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &d3d11_staging_))) {
        d3d11_staging_device_.Reset();
        d3d11_staging_ctx_.Reset();
        return false;
      }
      d3d11_staging_w_ = width;
      d3d11_staging_h_ = height;
    }
    d3d11_staging_ctx_->CopyResource(d3d11_staging_.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(d3d11_staging_ctx_->Map(d3d11_staging_.Get(), 0, D3D11_MAP_READ,
                                       0, &mapped))) {
      return false;
    }
    const auto* src = static_cast<const uint8_t*>(mapped.pData);
    const size_t row_bytes = static_cast<size_t>(width) * 4;
    if (mapped.RowPitch == row_bytes) {
      std::memcpy(dst, src, row_bytes * static_cast<size_t>(height));
    } else {
      for (int row = 0; row < height; ++row) {
        std::memcpy(dst + static_cast<size_t>(row) * row_bytes,
                    src + static_cast<size_t>(row) * mapped.RowPitch,
                    row_bytes);
      }
    }
    d3d11_staging_ctx_->Unmap(d3d11_staging_.Get(), 0);
    return true;
  }
#endif

#ifdef __APPLE__
  static CVPixelBufferRef PackMacHdr(const MiniRtcNativeVideoFrame& frame) {
    const auto& p = frame.payload.cpu_i444;
    CVPixelBufferRef buffer = nullptr;
    const auto format = p.video_range ? kCVPixelFormatType_444YpCbCr10BiPlanarVideoRange
                                      : kCVPixelFormatType_444YpCbCr10BiPlanarFullRange;
    static const auto attrs = [] {
      const void* keys[] = {kCVPixelBufferMetalCompatibilityKey, kCVPixelBufferIOSurfacePropertiesKey};
      auto surface = CFDictionaryCreate(nullptr, nullptr, nullptr, 0,
                                        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
      const void* values[] = {kCFBooleanTrue, surface};
      auto options = CFDictionaryCreate(nullptr, keys, values, 2, &kCFTypeDictionaryKeyCallBacks,
                                        &kCFTypeDictionaryValueCallBacks);
      CFRelease(surface);
      return options;
    }();
    if (CVPixelBufferCreate(nullptr, frame.width, frame.height, format, attrs, &buffer) != kCVReturnSuccess)
      return nullptr;
    if (CVPixelBufferLockBaseAddress(buffer, 0) != kCVReturnSuccess) {
      CVPixelBufferRelease(buffer);
      return nullptr;
    }
    auto* y = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer, 0));
    auto* uv = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer, 1));
    const size_t ys = CVPixelBufferGetBytesPerRowOfPlane(buffer, 0);
    const size_t uvs = CVPixelBufferGetBytesPerRowOfPlane(buffer, 1);
    const unsigned shift = p.msb_aligned ? 0 : 6;
    minirtc::i444_detail::ForRows(frame.width, frame.height, [&](int first, int end) {
      for (int row = first; row < end; ++row) {
        auto* dst_y = reinterpret_cast<uint16_t*>(y + row * ys);
        auto* dst_uv = reinterpret_cast<uint16_t*>(uv + row * uvs);
        const auto* src_y = reinterpret_cast<const uint16_t*>(p.planes[0] + row * p.strides[0]);
        const auto* src_u = reinterpret_cast<const uint16_t*>(p.planes[1] + row * p.strides[1]);
        const auto* src_v = reinterpret_cast<const uint16_t*>(p.planes[2] + row * p.strides[2]);
        for (unsigned x = 0; x < frame.width; ++x) {
          dst_y[x] = src_y[x] << shift;
          dst_uv[2*x] = src_u[x] << shift;
          dst_uv[2*x + 1] = src_v[x] << shift;
        }
      }
    });
    CVPixelBufferUnlockBaseAddress(buffer, 0);
    CVBufferSetAttachment(buffer, kCVImageBufferColorPrimariesKey,
        kCVImageBufferColorPrimaries_ITU_R_2020, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(buffer, kCVImageBufferTransferFunctionKey,
        kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(buffer, kCVImageBufferYCbCrMatrixKey,
        kCVImageBufferYCbCrMatrix_ITU_R_2020, kCVAttachmentMode_ShouldPropagate);
    return buffer;
  }
#endif

  // BT.709 in Q14. Load one chroma sample per pixel even for 10-bit I410.
  template <int Bytes, bool Limited>
  static void ConvertPlanarRows(const MiniRtcNativeVideoFrame& frame, uint8_t* dst, size_t pitch) {
    const auto& p = frame.payload.cpu_i444;
    constexpr int shift = Bytes == 2 ? 2 : 0;
    constexpr int bias = 1 << (13 + shift);
    const auto sample = [](const uint8_t* row, uint32_t x) {
      if constexpr (Bytes == 2) return int(row[2 * x]) | (int(row[2 * x + 1]) << 8);
      return int(row[x]);
    };
    const auto code = [](int n) {
      return static_cast<uint8_t>(std::clamp(n >> (14 + shift), 0, 255));
    };
    minirtc::i444_detail::ForRows(
        static_cast<int>(frame.width), static_cast<int>(frame.height),
        [&](int row_begin, int row_end) {
          for (int row = row_begin; row < row_end; ++row) {
            const auto* y = p.planes[0] + static_cast<size_t>(row) * p.strides[0];
            const auto* u = p.planes[1] + static_cast<size_t>(row) * p.strides[1];
            const auto* v = p.planes[2] + static_cast<size_t>(row) * p.strides[2];
            auto* out = dst + static_cast<size_t>(row) * pitch;
            for (uint32_t x = 0; x < frame.width; ++x, out += 4) {
              const int luma = (sample(y, x) - (Limited ? 16 << shift : 0)) *
                               (Limited ? 19077 : 16384) + bias;
              const int cb = sample(u, x) - (128 << shift);
              const int cr = sample(v, x) - (128 << shift);
              out[0] = code(luma + (Limited ? 34610 : 30402) * cb);
              out[1] = code(luma - (Limited ? 3494 : 3069) * cb - (Limited ? 8731 : 7670) * cr);
              out[2] = code(luma + (Limited ? 29372 : 25802) * cr);
              out[3] = 255;
            }
          }
        });
  }

  static void ConvertPlanar(const MiniRtcNativeVideoFrame& frame, uint8_t* dst, size_t pitch) {
    const auto& p = frame.payload.cpu_i444;
    if (p.bit_depth == 10) {
      if (p.video_range) ConvertPlanarRows<2, true>(frame, dst, pitch);
      else ConvertPlanarRows<2, false>(frame, dst, pitch);
    } else {
      if (p.video_range) ConvertPlanarRows<1, true>(frame, dst, pitch);
      else ConvertPlanarRows<1, false>(frame, dst, pitch);
    }
  }

  struct PackedFrame {
    std::vector<unsigned char> pixels;
    bool bgra = false;
    int width = 0;
    int height = 0;
  };

  // Requires frame_mutex_. Invalidate any materialization already in progress.
  void ResetFrames() {
    media_output_ = Format::unknown;
    ++generation_;
#ifdef _WIN32
    latest_gpu_.Reset();
#endif
#ifdef __APPLE__
    latest_native_.reset();
#endif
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
                uint64_t generation, uint64_t asynchronous_sequence = 0) {
    // An old GPU completion must not overtake a newer synchronous frame
    // (including an HDR/SDR switch) or revive a retired Flutter texture.
    std::shared_lock shared(delivery_mutex_, std::defer_lock);
    std::unique_lock exclusive(delivery_mutex_, std::defer_lock);
    if (asynchronous_sequence) exclusive.lock();
    else shared.lock();
    if (!delivering_) return false;
    const uint64_t seq = asynchronous_sequence ? asynchronous_sequence : ++sequence_;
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
#ifdef __APPLE__
      if (asynchronous_sequence && seq <= published_sequence_) return false;
      published_sequence_ = std::max(published_sequence_, seq);
      if (native_buffer) {
        latest_native_.reset(CVPixelBufferRetain(static_cast<CVPixelBufferRef>(native_buffer)));
        latest_.reset();
      }
#endif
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
  std::atomic<bool> hdr_output_enabled_{false};
#ifdef _WIN32
  std::shared_ptr<FarlinkWindowsVideoSink> windows_sink_;
  NativeVideoFrameRef latest_gpu_;
  Microsoft::WRL::ComPtr<ID3D11Device> d3d11_staging_device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> d3d11_staging_ctx_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> d3d11_staging_;
  int d3d11_staging_w_ = 0;
  int d3d11_staging_h_ = 0;
#endif
#ifdef __APPLE__
  NativeBuffer latest_native_{nullptr, CVPixelBufferRelease};
  MacTrueColorTexture true_color_texture_;
  uint64_t published_sequence_ = 0;  // guarded by frame_mutex_
  std::atomic<int> metal_pending_{0};
  std::atomic<bool> metal_failed_{false};
#endif
};

}  // namespace
}  // namespace core_detail
}  // namespace crossdesk

#endif

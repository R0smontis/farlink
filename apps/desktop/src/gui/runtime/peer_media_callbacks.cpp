#include <display_stream_id.h>
#include <libyuv.h>
#include <i444_frame.h>
#ifdef __APPLE__
#include "platform/macos/gallery_nv12_scale.h"
#include "platform/macos/video_pixel_format.h"
#endif

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "platform/video_renderer.h"
#include "runtime/gui_runtime.h"
#include "runtime/peer_event_handler.h"

namespace crossdesk {
namespace {

constexpr auto kBackgroundSnapshotInterval = std::chrono::seconds(1);

const MiniRtcNativeVideoFrame* GetNativeVideoFrame(const MiniRtcVideoFrame* frame) {
  if (!frame || !frame->native_frame) {
    return nullptr;
  }
  const auto* native = frame->native_frame;
  if (native->struct_size < sizeof(*native) || !native->owner) return nullptr;
  if (native->type == MiniRtcNativeVideoFrameCpuI444)
    return minirtc::ValidI444(*native) ? native : nullptr;
  return native->copy_to_nv12 ? native : nullptr;
}

}  // namespace

void PeerEventHandler::OnReceiveVideoBuffer(
    const MiniRtcVideoFrame* video_frame, const char* user_id, size_t user_id_size,
    const char* src_id, size_t src_id_size, void* user_data) {
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback || !handler->DataAllowed()) return;
  GuiRuntime* runtime = &handler->owner_;
  if (!video_frame) {
    return;
  }

  std::string remote_id = handler->ConnectionKey(user_id, user_id_size);
  auto props = runtime->FindRemoteSession(remote_id);
  if (!props || props->peer_events_.get() != handler) return;

  if (props->connection_established_ && !props->media_paused_for_file_only_) {
    const auto timing_now = VideoLatencyFrame::Clock::now();
    // Pair the clocks before preview conversion so its cost is included.
    const auto local_now_us = MiniRtcGetSystemTimeMicros(
        handler->IsDirect() ? handler->DirectPeer() : props->peer_);
    const auto* received_native = GetNativeVideoFrame(video_frame);
    // Planar I444 is submitted directly, including descriptors with no NV12
    // conversion callback. Only the optional NV12 preview path is ineligible.
    bool native_only = received_native && received_native->type == MiniRtcNativeVideoFrameCpuI444;
#ifdef __APPLE__
    if (received_native && received_native->type == MiniRtcNativeVideoFrameCVPixelBuffer &&
        received_native->payload.cv_pixel_buffer) {
      const auto buffer = static_cast<CVPixelBufferRef>(received_native->payload.cv_pixel_buffer);
      const auto format = CVPixelBufferGetPixelFormatType(buffer);
      native_only = IsMacYuv444(format) || format == kCVPixelFormatType_444YpCbCr8BiPlanarFullRange ||
                    format == kCVPixelFormatType_444YpCbCr10BiPlanarVideoRange;
    }
#endif
    props->received_video_stats_.Record(
        received_native ? received_native->width : video_frame->width,
        received_native ? received_native->height : video_frame->height,
        timing_now, src_id ? DisplayStreamIndex({src_id, src_id_size}) : std::nullopt);
    // Cumulative per-session observability: decoded frames entering the app.
    // Resolution is retained for the once-per-session first-presented line.
    props->video_latency_->RecordDecodedFrame(
        received_native ? received_native->width : video_frame->width,
        received_native ? received_native->height : video_frame->height);

    // Generate the gallery thumbnail AFTER submitting the primary stream frame
    // so primary window presentation never pays for CPU thumbnail conversion.
    struct GalleryPreviewGuard {
      std::shared_ptr<gui_detail::RemoteSession> props;
      const MiniRtcVideoFrame* video_frame;
      const MiniRtcNativeVideoFrame* native;
      bool native_only;
      VideoLatencyFrame::Clock::time_point timing_now;
      int64_t local_now_us;
      ~GalleryPreviewGuard() {
        const int preview_width =
            props->gallery_preview_width_.load(std::memory_order_acquire);
        if (preview_width <= 0 || native_only) return;
        std::unique_lock conversion_lock(props->gallery_conversion_mutex_);
        // Re-check after acquiring the lock in case the preview was hidden.
        const int active_preview_width =
            props->gallery_preview_width_.load(std::memory_order_acquire);
        if (active_preview_width <= 0) return;
        const auto gallery_timing = props->gallery_video_latency_->Frame(
            video_frame->captured_timestamp, local_now_us, timing_now);
        const int w = native ? static_cast<int>(native->width)
                             : static_cast<int>(video_frame->width);
        const int h = native ? static_cast<int>(native->height)
                             : static_cast<int>(video_frame->height);
        if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || (w & 1) || (h & 1)) {
          return;
        }
        const double scale = std::min(
            {1.0, double(active_preview_width) / w,
             double(active_preview_width) / h});
        const int dw = std::max(2, int(w * scale) & ~1);
        const int dh = std::max(2, int(h * scale) & ~1);
        auto& scaled = props->gallery_scaled_;
        scaled.resize(static_cast<size_t>(dw) * dh * 3 / 2);
        const auto scale_preview = [&]() -> bool {
#ifdef __APPLE__
          if (native && native->type == MiniRtcNativeVideoFrameCVPixelBuffer &&
              native->payload.cv_pixel_buffer) {
            const auto result = ScaleMacGalleryNv12(
                static_cast<CVPixelBufferRef>(native->payload.cv_pixel_buffer),
                w, h, scaled.data(), dw, dh);
            if (result != MacGalleryScale::needs_copy) return result == MacGalleryScale::scaled;
          }
#endif
          const uint8_t* src_y;
          const uint8_t* src_uv;
          int y_stride = w, uv_stride = w;
          if (native && native->type == MiniRtcNativeVideoFrameCpuNv12) {
            const auto& cpu = native->payload.cpu_nv12;
            if (!cpu.y_plane || !cpu.uv_plane || cpu.y_stride < static_cast<uint32_t>(w) ||
                cpu.uv_stride < static_cast<uint32_t>(w) || cpu.y_stride > INT_MAX ||
                cpu.uv_stride > INT_MAX) return false;
            src_y = cpu.y_plane;
            src_uv = cpu.uv_plane;
            y_stride = static_cast<int>(cpu.y_stride);
            uv_stride = static_cast<int>(cpu.uv_stride);
          } else {
            const size_t bytes = static_cast<size_t>(w) * h * 3 / 2;
            if (native) {
              props->gallery_nv12_.resize(bytes);
              src_y = props->gallery_nv12_.data();
              if (native->copy_to_nv12(native->owner, props->gallery_nv12_.data(), bytes) != 0) {
                return false;
              }
            } else {
              if (!video_frame->data || video_frame->size < bytes) return false;
              src_y = reinterpret_cast<const uint8_t*>(video_frame->data);
            }
            src_uv = src_y + static_cast<size_t>(w) * h;
          }
          return libyuv::NV12Scale(src_y, y_stride, src_uv, uv_stride, w, h, scaled.data(), dw,
                                   scaled.data() + static_cast<size_t>(dw) * dh, dw,
                                   dw, dh, libyuv::kFilterBilinear) == 0;
        };
        if (!scale_preview()) return;
        const size_t rgba_size = static_cast<size_t>(dw) * dh * 4;
        auto& rgba = props->gallery_rgba_back_;
        if (rgba.size() != rgba_size) rgba.resize(rgba_size);
        if (libyuv::NV12ToABGR(scaled.data(), dw,
                               scaled.data() + static_cast<size_t>(dw) * dh, dw,
                               rgba.data(), dw * 4, dw, dh) == 0) {
          std::lock_guard lock(props->gallery_frame_mutex_);
          props->gallery_rgba_.swap(props->gallery_rgba_back_);
          props->gallery_width_ = dw;
          props->gallery_height_ = dh;
          props->gallery_frame_at_ = timing_now;
          props->gallery_frame_timing_ = gallery_timing;
          ++props->gallery_sequence_;
        }
      }
    } gallery_preview_guard{props, video_frame, received_native, native_only,
                            timing_now, local_now_us};
    // A wall-only session does not need a second full-resolution CPU buffer.
    if (props->wall_managed_ && !props->stream_window_open_) {
      {
        std::lock_guard lock(props->video_frame_mutex_);
        props->video_width_ = video_frame->width;
        props->video_height_ = video_frame->height;
      }
      props->streaming_ = true;
      return;
    }
    // Per-stage attribution: separate receiver playout/admission wait
    // (decode_start_timestamp - received_timestamp) from pure decode duration
    // (decoded_timestamp - decode_start_timestamp). All timestamps share the
    // same local monotonic microsecond clock, so both subtractions are exact.
    // Fall back to decoded - received for legacy backends/tests that do not
    // populate decode_start_timestamp.
    double playout_wait_ms = -1;
    double decode_ms = -1;
    if (video_frame->decode_start_timestamp > 0) {
      if (video_frame->received_timestamp > 0 &&
          video_frame->decode_start_timestamp >= video_frame->received_timestamp) {
        playout_wait_ms = static_cast<double>(
            video_frame->decode_start_timestamp - video_frame->received_timestamp) /
            1000.0;
      }
      if (video_frame->decoded_timestamp >= video_frame->decode_start_timestamp) {
        decode_ms = static_cast<double>(
            video_frame->decoded_timestamp - video_frame->decode_start_timestamp) /
            1000.0;
      }
    } else if (video_frame->received_timestamp > 0 &&
               video_frame->decoded_timestamp >= video_frame->received_timestamp) {
      decode_ms = static_cast<double>(
          video_frame->decoded_timestamp - video_frame->received_timestamp) /
          1000.0;
    }
    const auto timing = props->video_latency_->FrameWithDecode(
        video_frame->captured_timestamp, local_now_us, decode_ms, timing_now,
        playout_wait_ms);
    bool background_snapshot_only = false;
    auto native_renderer = props->GetVideoRenderer();
    if (native_renderer && native_renderer->IsActive()) {
      VideoRenderer::SubmitResult submit_result =
          VideoRenderer::SubmitResult::failed;
      if (const auto* native = received_native) {
        submit_result =
            native_renderer->SubmitNativeFrame(remote_id, *native, timing);
        // A CPU NV12 native frame is valid MiniRTC input, but the macOS Metal
        // fast path only accepts CVPixelBuffer. Materialize it when that path
        // rejects a software decoder's descriptor. This also supports peers
        // using CPU decoding when their platform hardware decoder is unavailable.
        if (submit_result == VideoRenderer::SubmitResult::failed &&
            native->type == MiniRtcNativeVideoFrameCpuNv12) {
          const size_t frame_size =
              static_cast<size_t>(native->width) * native->height * 3U / 2U;
          // One decode callback thread per session; keep the buffer across
          // frames instead of a full-frame allocation per rejected frame.
          auto& fallback = props->native_cpu_fallback_;
          if (fallback.size() != frame_size) fallback.resize(frame_size);
          if (native->copy_to_nv12(native->owner, fallback.data(),
                                   fallback.size()) == 0) {
            submit_result = native_renderer->SubmitNv12(
                remote_id, fallback.data(), fallback.size(),
                static_cast<int>(native->width),
                static_cast<int>(native->height), timing);
          }
        }
      } else
      {
        submit_result = native_renderer->SubmitNv12(
            remote_id, reinterpret_cast<const uint8_t*>(video_frame->data),
            video_frame->size, video_frame->width, video_frame->height, timing);
      }
      if (submit_result == VideoRenderer::SubmitResult::submitted) {
        std::lock_guard<std::mutex> lock(props->video_frame_mutex_);
        const bool size_changed = (props->video_width_ != video_frame->width) ||
                                  (props->video_height_ != video_frame->height);
        if (size_changed) {
          props->render_rect_dirty_ = true;
        }
        props->video_width_ = video_frame->width;
        props->video_height_ = video_frame->height;
        props->video_size_ = video_frame->size;
        // Once the native renderer owns the current stream, do not leave an
        // older CPU frame ahead of the renderer's close snapshot.
        props->front_frame_.reset();
        props->back_frame_.reset();
        props->thumbnail_frame_.reset();
        props->thumbnail_snapshot_ = {};
        props->thumbnail_width_ = 0;
        props->thumbnail_height_ = 0;
        props->background_snapshot_time_ = {};
        ++props->video_frame_sequence_;
        props->streaming_ = true;
        if (!native_renderer->PresentsIndependently() || size_changed ||
            props->video_frame_sequence_ == 1) {
          runtime->NotifyVideoFrameReady(*props);
        }
        return;
      }
      if (submit_result == VideoRenderer::SubmitResult::dropped ||
          (submit_result == VideoRenderer::SubmitResult::failed &&
           native_renderer->IsActive())) {
        // Keep presenting the last native frame. A later decoded frame can
        // reuse an active renderer. If rendering disabled it concurrently,
        // continue below to materialize this frame for the CPU fallback.
        props->streaming_ = true;
        return;
      }
      if (submit_result == VideoRenderer::SubmitResult::not_selected) {
        background_snapshot_only = true;
      }
    }
    if (native_only) return;  // No packed NV12 fallback or background snapshot for 4:4:4.
    {
      std::lock_guard<std::mutex> lock(props->video_frame_mutex_);
      const auto now = std::chrono::steady_clock::now();
      const bool save_screenshot =
          runtime->config_center_->GetRemotePreviewMode() == RemotePreviewMode::Screenshot;
      if (background_snapshot_only && !save_screenshot) {
        props->streaming_ = true;
        return;
      }
      if (background_snapshot_only && props->thumbnail_frame_ &&
          !props->thumbnail_frame_->empty() &&
          props->background_snapshot_time_ !=
              std::chrono::steady_clock::time_point{} &&
          now - props->background_snapshot_time_ <
              kBackgroundSnapshotInterval) {
        props->streaming_ = true;
        return;
      }

      size_t frame_size = video_frame->size;
      const auto* native_frame = received_native;
      if (native_frame) {
        frame_size = static_cast<size_t>(native_frame->width) *
                     native_frame->height * 3U / 2U;
      }
      if (frame_size == 0) {
        return;
      }

      // Allocate a third buffer only while the UI still owns the old snapshot.
      if (!props->back_frame_ || props->back_frame_.use_count() != 1) {
        props->back_frame_ =
            std::make_shared<std::vector<unsigned char>>(frame_size);
      }
      if (props->back_frame_->size() != frame_size) {
        props->back_frame_->resize(frame_size);
      }

      if (native_frame) {
        if (native_frame->copy_to_nv12(
                native_frame->owner, props->back_frame_->data(),
                props->back_frame_->size()) != 0) {
          return;
        }
      } else
      {
        if (!video_frame->data || video_frame->size < frame_size) {
          return;
        }
        std::memcpy(props->back_frame_->data(), video_frame->data, frame_size);
      }

      const bool size_changed = (props->video_width_ != video_frame->width) ||
                                (props->video_height_ != video_frame->height);
      if (size_changed) {
        props->render_rect_dirty_ = true;
      }

      props->video_width_ = video_frame->width;
      props->video_height_ = video_frame->height;
      props->video_size_ = frame_size;

      props->front_frame_.swap(props->back_frame_);
      props->video_frame_timing_ = timing;
      if (save_screenshot) {
        props->thumbnail_frame_ = props->front_frame_;
        props->thumbnail_snapshot_ = {};
        props->thumbnail_width_ = video_frame->width;
        props->thumbnail_height_ = video_frame->height;
      }
      if (background_snapshot_only) {
        props->background_snapshot_time_ = now;
      }
      ++props->video_frame_sequence_;
    }

    props->streaming_ = true;
    if (background_snapshot_only) {
      return;
    }
    runtime->NotifyVideoFrameReady(*props);
  }
}

void PeerEventHandler::OnReceiveAudioBuffer(
    const char* data, size_t size, const char* user_id, size_t user_id_size,
    const char* src_id, size_t src_id_size, void* user_data) {
  auto* handler = static_cast<PeerEventHandler*>(user_data);
  if (!handler) return;
  auto callback = handler->EnterCallback();
  if (!callback || !handler->DataAllowed()) return;
  GuiRuntime* runtime = &handler->owner_;
  if (runtime->unattended_host_) {
    return;
  }

  if (src_id && std::string_view(src_id, src_id_size) == kMicrophoneStream) {
    runtime->ReceiveMicrophone(handler->ConnectionKey(user_id, user_id_size),
                              handler, data, size);
    return;
  }
  std::lock_guard delivery_lock(runtime->audio_delivery_mutex_);
  const auto session =
      runtime->FindRemoteSession(handler->ConnectionKey(user_id, user_id_size));
  if (!session || session->peer_events_.get() != handler || session->closing_ ||
      session->connection_status_ != MiniRtcConnectionConnected ||
      session->media_paused_for_file_only_ || !session->audio_capture_button_pressed_.load()) return;
  runtime->audio_buffer_fresh_ = true;

  runtime->devices_.PushAudio(session->remote_id_, data, size);
}

}  // namespace crossdesk

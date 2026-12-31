/*
 *  Copyright (c) 2024 The WebRTC project authors. All Rights Reserved.
 *
 *  Use of this source code is governed by a BSD-style license
 *  that can be found in the LICENSE file in the root of the source
 *  tree. An additional intellectual property rights grant can be found
 *  in the file PATENTS.  All contributing project authors may
 *  be found in the AUTHORS file in the root of the source tree.
 */

#include "screen_capturer_sck.h"
#include "display_resolution_mac.h"

#include <AppKit/AppKit.h>
#include <ApplicationServices/ApplicationServices.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/graphics/IOGraphicsLib.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <IOSurface/IOSurface.h>
#include <ScreenCaptureKit/ScreenCaptureKit.h>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <vector>
#include "display_info.h"
#include "mac_capture_startup_timing.h"
#include <display_stream_id.h>
#include "rd_log.h"
#include "screen_lock_monitor.h"
#include "sdr_color.h"
#include "hdr_color.h"
#include "i444_frame.h"
#include "privacy_controller.h"
#include "../privacy/privacy_capture_state.h"
#include "../video_pixel_format.h"
#include <algorithm>

using namespace crossdesk;

class ScreenCapturerSckImpl;

static const int kFullDesktopScreenId = -1;
static constexpr auto kCaptureStartTimeout = std::chrono::seconds(5);
// Zombie detector budget, measured from startCapture completion
// (ConfigurationFinished), not from issuing the operation: the completion
// itself keeps the kCaptureStartTimeout budget above. Distribution across
// 44 healthy starts in the round-8/acceptance logs: completion->first frame
// median 3 ms, p90 7 ms, max 52 ms; no frame ever arrived after 100 ms. All
// 39 observed zombies (start accepted, frames never produced) stayed silent
// for the full detector window. 1 s is 20x the worst healthy start and still
// shrinks a zombie retry cycle from 5+2 s to 1+2 s.
static constexpr auto kFirstFrameTimeout = std::chrono::seconds(1);

static bool MacCaptureStartupTimingEnabled() {
  static const bool enabled = [] {
    const char* value = std::getenv("FARLINK_SCK_STARTUP_TIMING");
    return value && value[0] == '1' && value[1] == '\0';
  }();
  return enabled;
}

static void LogMacCaptureStartup(
    const std::optional<MacCaptureStartupSample>& startup) {
  if (!startup) return;
  using Result = MacCaptureStartupSample::Result;
  const char* result = "stopped";
  if (startup->result == Result::kReady) result = "ready";
  if (startup->result == Result::kRecovery) result = "recovery";
  LOG_INFO("SCK startup: generation={}, result={}, completion_us={}, "
           "first_frame_us={}, elapsed_us={}",
           startup->generation, result, startup->completion_us.value_or(-1),
           startup->first_frame_us.value_or(-1), startup->elapsed_us);
}

// ScreenCaptureKit buffers output frames up to SCStreamConfiguration.queueDepth
// before dropping. The default is 8: whenever encode admission or a multi-peer
// callback briefly costs more than one frame interval, stale frames pile up in
// that queue and every subsequent delivery carries up to 8 frames (~130 ms at
// 60 fps) of hidden capture lag.
//
// The pool-retention invariant sets the safe minimum. Downstream can retain up
// to 2 frames inside VideoToolbox (kMaxEncodeFramesInFlight = 2), 1 frame on
// the encode task queue / RawFrame wrapper before VT submission, and 1 frame
// currently being inspected in didOutputSampleBuffer, while WindowServer needs
// at least 1 free IOSurface to composite the next display refresh without
// stalling. Depth 3 was observed in live MacBook Retina logs to starve SCStream
// down to ~27 fps whenever VideoToolbox briefly held 2-3 frames, causing
// WindowServer compositing hiccups and visible local cursor stutter. Depth 5
// prevents pool starvation while MiniRTC's encode-queue + kMaxEncodeFramesInFlight
// admission gate still bounds downstream encode latency to latest-frame-wins.
static NSInteger ResolveSckQueueDepth() {
  constexpr NSInteger kDefaultQueueDepth = 5;
  const char* env = std::getenv("FARLINK_SCK_QUEUE_DEPTH");
  if (!env || env[0] == '\0') return kDefaultQueueDepth;
  char* end = nullptr;
  const long parsed = std::strtol(env, &end, 10);
  if (end == env || *end != '\0' || parsed < 1 || parsed > 8) {
    return kDefaultQueueDepth;
  }
  return static_cast<NSInteger>(parsed);
}

// Capture-side colorimetry opt-out. The default stream configuration tags
// the desktop as full-range BT.709 (420f/xf44 + ITU_R_709_2), matching both
// what macOS actually renders and what VideoToolbox/Metal already consume
// losslessly; 420f preserves all 256 luma codes instead of crushing them
// into the 220-code 16..235 studio swing, and BT.709 is the exact matrix the
// sRGB desktop was rasterized in. FARLINK_MAC_CAPTURE_LIMITED_601=1 restores
// the legacy limited-range BT.601 (420v + ITU_R_601_4) stream for A/B
// comparison or a consumer that cannot read the tagged attachments.
static bool MacCaptureLimited601Enabled() {
  static const bool enabled = [] {
    const char* env = std::getenv("FARLINK_MAC_CAPTURE_LIMITED_601");
    return env && env[0] == '1';
  }();
  return enabled;
}

// The 4:2:0 stream pixel format. Full-range 420f keeps the sRGB desktop's
// 256 luma codes intact through capture; VideoToolbox accepts it natively
// and writes video_full_range_flag=1 plus the BT.709 VUI into the bitstream
// straight from the buffer attachments.
static OSType ResolveSck420PixelFormat() {
  return MacCaptureLimited601Enabled()
             ? kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
             : kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
}

static CFStringRef ResolveSckColorMatrix() {
  return MacCaptureLimited601Enabled()
             ? kCGDisplayStreamYCbCrMatrix_ITU_R_601_4
             : kCGDisplayStreamYCbCrMatrix_ITU_R_709_2;
}

static std::string NSErrorToString(NSError *error) {
  if (!error) {
    return "";
  }

  const char *description = [error.localizedDescription UTF8String];
  const char *domain = [error.domain UTF8String];
  // The failure reason often carries the actual cause where the localized
  // description is only a generic translation. userInfo is intentionally
  // omitted: its multi-line formatting breaks single-line log greppability.
  const char *reason = [error.localizedFailureReason UTF8String];
  return std::string(domain ? domain : "NSError") + ":" +
      std::to_string(error.code) + " " + (description ? description : "") +
      (reason ? std::string(" reason=") + reason : "");
}

static bool CaptureWasDeniedOrStopped(NSError* error) {
  return [error.domain isEqualToString:SCStreamErrorDomain] &&
         (error.code == SCStreamErrorUserStopped || error.code == SCStreamErrorUserDeclined ||
          error.code == SCStreamErrorMissingEntitlements);
}

static void RetainCapturedPixelBuffer(void *owner) {
  if (owner) {
    CVPixelBufferRetain(static_cast<CVPixelBufferRef>(owner));
  }
}

static void ReleaseCapturedPixelBuffer(void *owner) {
  if (owner) {
    CVPixelBufferRelease(static_cast<CVPixelBufferRef>(owner));
  }
}

static bool CopyCaptured444ToPlanar(CVPixelBufferRef source,
                                    minirtc::I444FramePool::Buffer& destination) {
  const auto format = CVPixelBufferGetPixelFormatType(source);
  const bool ten_bit = format == kCVPixelFormatType_444YpCbCr10BiPlanarFullRange ||
                       format == kCVPixelFormatType_444YpCbCr10BiPlanarVideoRange;
  const bool limited = format == kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange ||
                       format == kCVPixelFormatType_444YpCbCr10BiPlanarVideoRange;
  const auto* frame = destination.Descriptor();
  const size_t width = frame->width, height = frame->height;
  if ((ten_bit && !limited && format != kCVPixelFormatType_444YpCbCr10BiPlanarFullRange) ||
      (!ten_bit && !limited && format != kCVPixelFormatType_444YpCbCr8BiPlanarFullRange) ||
      !CVPixelBufferIsPlanar(source) || CVPixelBufferGetPlaneCount(source) != 2 ||
      CVPixelBufferGetWidth(source) != width || CVPixelBufferGetHeight(source) != height ||
      CVPixelBufferLockBaseAddress(source, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
    return false;
  const auto* y = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(source, 0));
  const auto* uv = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(source, 1));
  const size_t y_stride = CVPixelBufferGetBytesPerRowOfPlane(source, 0);
  const size_t uv_stride = CVPixelBufferGetBytesPerRowOfPlane(source, 1);
  const size_t bytes_per_sample = ten_bit ? 2 : 1;
  const bool valid = y && uv && y_stride >= width * bytes_per_sample &&
      uv_stride >= width * bytes_per_sample * 2 &&
      CVPixelBufferGetHeightOfPlane(source, 0) >= height &&
      CVPixelBufferGetHeightOfPlane(source, 1) >= height;
  if (valid) {
    auto* dst_y = destination.Plane(0);
    auto* dst_u = destination.Plane(1);
    auto* dst_v = destination.Plane(2);
    const auto code = [limited](int sample, int range) {
      return limited ? static_cast<uint8_t>(std::clamp((sample - 16) * 255 + range / 2, 0, range * 255) / range)
                     : static_cast<uint8_t>(sample);
    };
    for (size_t row = 0; row < height; ++row) {
      const auto* row_y = y + row * y_stride + bytes_per_sample - 1;
      const auto* row_uv = uv + row * uv_stride + bytes_per_sample - 1;
      for (size_t x = 0; x < width; ++x) {
        const int yy = row_y[x * bytes_per_sample];
        const int uu = row_uv[2 * x * bytes_per_sample];
        const int vv = row_uv[(2 * x + 1) * bytes_per_sample];
        *dst_y++ = code(yy, 219);
        *dst_u++ = code(uu, 224);
        *dst_v++ = code(vv, 224);
      }
    }
  }
  CVPixelBufferUnlockBaseAddress(source, kCVPixelBufferLock_ReadOnly);
  return valid;
}

static int CopyCapturedPixelBufferToNv12(void *owner, uint8_t *destination,
                                         size_t destination_size) {
  auto pixel_buffer = static_cast<CVPixelBufferRef>(owner);
  if (!pixel_buffer || !destination ||
      !CVPixelBufferIsPlanar(pixel_buffer) ||
      CVPixelBufferGetPlaneCount(pixel_buffer) < 2) {
    return -1;
  }
  const OSType pixel_format = CVPixelBufferGetPixelFormatType(pixel_buffer);

  const size_t width = CVPixelBufferGetWidth(pixel_buffer);
  const size_t height = CVPixelBufferGetHeight(pixel_buffer);
  const size_t required_size = width * height * 3U / 2U;
  if (destination_size < required_size) return -1;

  if (IsMacYuv444(pixel_format)) {
    // This path serves only legacy 4:2:0 encoders. Keep the original native
    // 4:4:4 descriptor for all 4:4:4 consumers; never mutate its surfaces.
    static minirtc::I444FramePool planar_frames;
    static std::mutex conversion_mutex;
    std::lock_guard<std::mutex> conversion_lock(conversion_mutex);
    auto* planar = planar_frames.Acquire(static_cast<int>(width), static_cast<int>(height));
    return planar && CopyCaptured444ToPlanar(pixel_buffer, *planar) &&
                   minirtc::I444ToNv12(*planar->Descriptor(), destination, destination_size)
               ? 0
               : -1;
  }
  if (!IsMacNv12(pixel_format) || !CVPixelBufferIsPlanar(pixel_buffer) ||
      CVPixelBufferGetPlaneCount(pixel_buffer) < 2 ||
      CVPixelBufferLockBaseAddress(pixel_buffer,
                                   kCVPixelBufferLock_ReadOnly) !=
          kCVReturnSuccess) {
    return -1;
  }

  const auto *y_plane = static_cast<const uint8_t *>(
      CVPixelBufferGetBaseAddressOfPlane(pixel_buffer, 0));
  const auto *uv_plane = static_cast<const uint8_t *>(
      CVPixelBufferGetBaseAddressOfPlane(pixel_buffer, 1));
  const size_t y_stride = CVPixelBufferGetBytesPerRowOfPlane(pixel_buffer, 0);
  const size_t uv_stride = CVPixelBufferGetBytesPerRowOfPlane(pixel_buffer, 1);
  int result = 0;
  if (!y_plane || !uv_plane || y_stride < width || uv_stride < width) {
    result = -1;
  } else {
    for (size_t row = 0; row < height; ++row) {
      std::memcpy(destination + row * width, y_plane + row * y_stride, width);
    }
    uint8_t *uv_destination = destination + width * height;
    for (size_t row = 0; row < height / 2U; ++row) {
      std::memcpy(uv_destination + row * width,
                  uv_plane + row * uv_stride, width);
    }
  }
  CVPixelBufferUnlockBaseAddress(pixel_buffer, kCVPixelBufferLock_ReadOnly);
  if (result == 0) {
    CFTypeRef matrix = CVBufferCopyAttachment(
        pixel_buffer, kCVImageBufferYCbCrMatrixKey, nullptr);
    const minirtc::SdrColor color{
        pixel_format == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
        matrix && CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2)};
    if (matrix) CFRelease(matrix);
    color.Normalize(destination, width, height);
  }
  return result;
}

// The ScreenCaptureKit API was available in macOS 12.3, but full-screen capture
// was reported to be broken before macOS 13 - see http://crbug.com/40234870.
// Also, the `SCContentFilter` fields `contentRect` and `pointPixelScale` were
// introduced in macOS 14.
API_AVAILABLE(macos(14.0))
@interface SckHelper : NSObject <SCStreamDelegate, SCStreamOutput>

- (instancetype)initWithCapturer:(ScreenCapturerSckImpl *)capturer;

- (void)onShareableContentCreated:(SCShareableContent *)content generation:(uint64_t)generation
                       revision:(uint64_t)revision error:(NSError*)error;

// Called just before the capturer is destroyed. This avoids a dangling pointer,
// and prevents any new calls into a deleted capturer. If any method-call on the
// capturer is currently running on a different thread, this blocks until it
// completes.
- (void)releaseCapturer;
- (void)privacyCoversChanged:(NSNotification*)notification;
- (void)scheduleHealthCheck:(uint64_t)session;
- (void)configurationFinished:(SCStream*)stream generation:(uint64_t)generation
                     revision:(uint64_t)revision complete:(BOOL)complete
                configuration:(SCStreamConfiguration*)configuration error:(NSError*)error;
@end

class API_AVAILABLE(macos(14.0)) ScreenCapturerSckImpl : public MacSessionCapture {
 public:
  explicit ScreenCapturerSckImpl();

  ScreenCapturerSckImpl(const ScreenCapturerSckImpl &) = delete;
  ScreenCapturerSckImpl &operator=(const ScreenCapturerSckImpl &) = delete;
  ~ScreenCapturerSckImpl();

 public:
  int Init(const int fps, cb_desktop_data cb) override;
  void SetPrivacyController(PrivacyController* privacy) override { privacy_ = privacy; }
  void SetCaptureShortEdge(int pixels) override;
  void SetTrueColorEnabled(bool enabled) override;
  void SetHdrEnabled(bool enabled) override;
  bool IsHdrOutputActive() const override { return hdr_source_.load(); }

  int Start(bool show_cursor) override;
  int SetCursorCapture(bool show_cursor) override;
  bool CaptureCursorEmbedded() override;

  int SwitchTo(int monitor_index) override;
  int SwitchToKeyed(int monitor_index, const std::string& key) override;
  int SwitchToImpl(int monitor_index, const std::string* expected);
  bool BindSessionDisplay(uint32_t id, std::string& key) override;
  bool UnbindSessionDisplay(uint32_t id) override;

  int Destroy() override;

  int Stop() override;

  int Pause(int monitor_index) override { return 0; }

  int Resume(int monitor_index) override { return 0; }

  std::vector<DisplayInfo> GetDisplayInfoList() override {
    std::lock_guard<std::mutex> lock(lock_);
    auto displays = display_info_list_;
    for (auto& display : displays) {
      if (!display.session_binding) continue;
      const auto id = static_cast<CGDirectDisplayID>(reinterpret_cast<uintptr_t>(display.handle));
      if (!id || !CGDisplayIsActive(id) || !CGDisplayIsOnline(id) ||
          CGDisplayIsMain(id) || CGDisplayIsInMirrorSet(id) || CGRectIsEmpty(CGDisplayBounds(id)))
        display = DisplayInfo("", 0, 0, 0, 0);
    }
    return displays;
  }
  int ResetToInitialMonitor() override;

 private:
  std::vector<DisplayInfo> display_info_list_;
  std::map<int, CGDirectDisplayID> display_id_map_;
  int first_session_slot_ = 0;
  int fps_ = 60;
  bool show_cursor_ = false;
  bool capture_requested_ = false;
  // Start() accepts an asynchronous request. Only its completion marks the
  // native stream running; recovery stays active until Stop()/Destroy().
  bool stream_running_ = false;
  bool received_frame_ = false;
  bool recovery_pending_ = false;
  unsigned recovery_attempt_ = 0;
  uint64_t capture_session_ = 0;
  using Clock = std::chrono::steady_clock;
  Clock::time_point capture_attempt_started_{};
  Clock::time_point configuration_started_{};
  MacCaptureStartupTiming startup_timing_;
  // Armed when startCapture completes successfully (ConfigurationFinished);
  // the zombie detector measures completion->first-frame silence from here.
  Clock::time_point stream_started_at_{};
  Clock::time_point enumeration_started_{};
  bool enumeration_in_flight_ = false;
  bool enumeration_stall_logged_ = false;
  // Cached shareable content. SCShareableContent is immutable and the filter
  // construction retains its SCDisplay/SCWindow objects, so retries within a
  // few seconds can safely reuse one enumeration instead of repeating the
  // multi-second window-list round trip. Keyed on the privacy revision: a
  // cover change bumps the revision and thereby forces fresh enumeration,
  // which the exclusion logic depends on. Screen-parameter notifications
  // invalidate the entry explicitly.
  SCShareableContent* __strong cached_content_ = nil;
  uint64_t cached_content_revision_ = 0;
  Clock::time_point cached_content_time_{};

  Clock::time_point suspended_since_{};
  Clock::time_point next_recovery_{};
  ScreenLockMonitor lock_monitor_;
  bool idle_ = false;
  IOPMAssertionID activity_id_ = kIOPMNullAssertionID;
  bool invalid_stream_id_logged_ = false;
  bool native_output_logged_ = false;
  PrivacyController* privacy_ = nullptr;
  uint64_t configuration_generation_ = 0;
  bool configuration_in_flight_ = false;
  bool reconfigure_pending_ = false;
  SCStreamConfiguration* __strong applied_configuration_ = nil;
  int capture_short_edge_ = 0;
  bool true_color_enabled_ = false;
  bool hdr_enabled_ = false;
  std::atomic<bool> hdr_source_{false};
  std::mutex planar_frames_mutex_;
  minirtc::I444FramePool planar_frames_;

 public:
  // Called by SckHelper when shareable content is returned by ScreenCaptureKit. `content` will be
  // nil if an error occurred. May run on an arbitrary thread.
  void OnShareableContentCreated(SCShareableContent *content, uint64_t generation,
                                uint64_t revision, NSError* error);
  void ConfigurationFinished(SCStream* source, uint64_t generation, uint64_t revision,
                             bool complete, SCStreamConfiguration* configuration,
                             NSError* error);
  void RetryPrivacyFilter();
  bool CheckCaptureHealth(uint64_t session);
  // Screen geometry/topology changed: the cached window and display lists are
  // no longer trustworthy, so the next configuration must enumerate again.
  void CaptureConfigurationChanged() {
    {
      std::lock_guard<std::mutex> lock(lock_);
      cached_content_ = nil;
      // Removing or resizing one desktop can move the origins of all its
      // siblings, including those that are not currently being captured.
      for (const auto& [slot, id] : display_id_map_) {
        if (!id || !CGDisplayIsActive(id)) continue;
        auto& info = display_info_list_[slot];
        const auto bounds = CGDisplayBounds(id);
        if (CGRectIsEmpty(bounds)) continue;
        const auto binding = info.session_binding;
        info = DisplayInfo(info.handle, info.name, CGDisplayIsMain(id),
                           int(CGRectGetMinX(bounds)), int(CGRectGetMinY(bounds)),
                           int(CGRectGetMaxX(bounds)), int(CGRectGetMaxY(bounds)));
        info.session_binding = binding;
      }
    }
    StartOrReconfigureCapturer();
  }
  // Privacy covers changed. The cover list publication always bumps the
  // privacy revision, which already invalidates the revision-keyed content
  // cache; no explicit invalidation is needed here.
  void PrivacyCoversChanged() { StartOrReconfigureCapturer(); }
  void CaptureStopped(SCStream* source, NSError* error);
  void CapturePaused(SCStream* source, bool idle);
  // Called by SckHelper to notify of a newly captured frame. May run on an arbitrary thread.
  void OnNewCVPixelBuffer(SCStream* source, CVPixelBufferRef pixelBuffer);

 private:
  // Called when starting the capturer or the configuration has changed (either from a
  // SwitchTo() call, or the screen-resolution has changed). This tells SCK to fetch new
  // shareable content, and the completion-handler will either start a new stream, or reconfigure
  // the existing stream. Runs on the caller's thread.
  void StartOrReconfigureCapturer();
  void WakeDisplayLocked();
  void EndCaptureActivityLocked();
  void RecoverCapture(uint64_t generation, const std::string& reason,
                      SCStream* stopped_stream = nil, bool retry = true);
  // Helper object to receive Objective-C callbacks from ScreenCaptureKit and call into this C++
  // object. The helper may outlive this C++ instance, if a completion-handler is passed to
  // ScreenCaptureKit APIs and the C++ object is deleted before the handler executes.
  SckHelper *__strong helper_ = nil;
  // Callback for returning captured frames to the caller. ScreenCaptureKit may
  // invoke it on its sample-handler queue.
  cb_desktop_data _on_data = nullptr;
  // Guards some variables that may be accessed on different threads.
  std::mutex lock_;
  // Provides captured desktop frames.
  SCStream *__strong stream_ = nil;
  // Currently selected display, or 0 if the full desktop is selected. This capturer does not
  // support full-desktop capture, and will fall back to the first display.
  CGDirectDisplayID current_display_ = 0;
  std::string selected_key_;
  int initial_monitor_index_ = 0;
  int current_monitor_index_ = 0;
  std::string current_stream_id_;
  // The active ID is already registered: Init/SwitchTo/ResetToInitialMonitor
  // select a valid logical slot and OnShareableContentCreated validates the
  // pending ID before it can be committed. The registered slot count is fixed
  // after Init. A live switch commits at stream start or update completion
  // so a pending ID is never used for frames from the previous display.
  std::string active_stream_id_;
  std::string pending_stream_id_;
};

static std::string NSStringToUtf8(NSString *value) {
  if (!value || value.length == 0) return "";
  const char *utf8 = value.UTF8String;
  return utf8 ? utf8 : "";
}

static std::string GetAppKitDisplayName(CGDirectDisplayID display_id) {
  if (@available(macOS 10.15, *)) {
    @autoreleasepool {
      for (NSScreen *screen in NSScreen.screens) {
        NSNumber *screen_number = screen.deviceDescription[@"NSScreenNumber"];
        if (screen_number && screen_number.unsignedIntValue == display_id) {
          return NSStringToUtf8(screen.localizedName);
        }
      }
    }
  }
  return "";
}

std::string GetDisplayName(CGDirectDisplayID display_id) {
  // IODisplayConnect is no longer exposed for some external displays on
  // modern Apple Silicon Macs. NSScreen is the system-owned source for the
  // user-visible name and maps directly to CGDirectDisplayID.
  std::string appkit_name = GetAppKitDisplayName(display_id);
  if (!appkit_name.empty()) return appkit_name;

  // Keep the IOKit path for older macOS versions and display drivers.
  io_iterator_t iter;
  io_service_t serv = 0, matched_serv = 0;

  CFMutableDictionaryRef matching = IOServiceMatching("IODisplayConnect");
  if (IOServiceGetMatchingServices(kIOMainPortDefault, matching, &iter) != KERN_SUCCESS) {
    return "";
  }

  while ((serv = IOIteratorNext(iter)) != 0) {
    CFDictionaryRef info = IODisplayCreateInfoDictionary(serv, kIODisplayOnlyPreferredName);
    if (info) {
      CFNumberRef vendorID = (CFNumberRef)CFDictionaryGetValue(info, CFSTR(kDisplayVendorID));
      CFNumberRef productID = (CFNumberRef)CFDictionaryGetValue(info, CFSTR(kDisplayProductID));
      uint32_t vID = 0, pID = 0;
      if (vendorID && productID && CFNumberGetValue(vendorID, kCFNumberIntType, &vID) &&
          CFNumberGetValue(productID, kCFNumberIntType, &pID) &&
          vID == CGDisplayVendorNumber(display_id) && pID == CGDisplayModelNumber(display_id)) {
        matched_serv = serv;
        CFRelease(info);
        break;
      }
      CFRelease(info);
    }
    IOObjectRelease(serv);
  }
  IOObjectRelease(iter);

  if (!matched_serv) return "";

  CFDictionaryRef display_info =
      IODisplayCreateInfoDictionary(matched_serv, kIODisplayOnlyPreferredName);
  IOObjectRelease(matched_serv);
  if (!display_info) return "";

  CFDictionaryRef product_name_dict =
      (CFDictionaryRef)CFDictionaryGetValue(display_info, CFSTR(kDisplayProductName));
  std::string result;
  if (product_name_dict) {
    CFIndex count = CFDictionaryGetCount(product_name_dict);
    if (count > 0) {
      std::vector<const void *> keys(count);
      std::vector<const void *> values(count);
      CFDictionaryGetKeysAndValues(product_name_dict, keys.data(), values.data());
      CFStringRef name_ref = (CFStringRef)values[0];
      if (name_ref) {
        CFIndex maxSize =
            CFStringGetMaximumSizeForEncoding(CFStringGetLength(name_ref), kCFStringEncodingUTF8) +
            1;
        std::vector<char> buffer(maxSize);
        if (CFStringGetCString(name_ref, buffer.data(), buffer.size(), kCFStringEncodingUTF8)) {
          result = buffer.data();
        }
      }
    }
  }
  CFRelease(display_info);
  return result;
}

ScreenCapturerSckImpl::ScreenCapturerSckImpl() {
  helper_ = [[SckHelper alloc] initWithCapturer:this];
}

ScreenCapturerSckImpl::~ScreenCapturerSckImpl() {
  Destroy();
}

static std::vector<CGDirectDisplayID> GetOnlineCaptureDisplays() {
  uint32_t count = 0;
  if (CGGetOnlineDisplayList(0, nullptr, &count) != kCGErrorSuccess || !count)
    return {};

  std::vector<CGDirectDisplayID> displays(count);
  if (CGGetOnlineDisplayList(count, displays.data(), &count) != kCGErrorSuccess)
    return {};
  displays.resize(count);
  displays.erase(std::remove_if(displays.begin(), displays.end(),
                                [](CGDirectDisplayID id) {
                                  return CGDisplayMirrorsDisplay(id) != kCGNullDirectDisplay;
                                }),
                 displays.end());
  return displays;
}

int ScreenCapturerSckImpl::Init(const int fps, cb_desktop_data cb) {
  if (!cb) {
    LOG_ERROR("Screen capturer callback is null");
    return -1;
  }

  std::lock_guard lock(lock_);
  _on_data = cb;
  fps_ = fps > 0 ? fps : 60;
  display_info_list_.clear();
  display_id_map_.clear();
  native_output_logged_ = false;

  // Register stream slots from geometry alone. SCK enumeration and the
  // recording permission check belong to Start, after an explicit video
  // subscription. LAN file browsing can run without screen access.
  lock_monitor_.Poll();
  const auto display_ids = GetOnlineCaptureDisplays();
  if (display_ids.empty()) {
    // Reserve Display1 even when WindowServer exposes no physical display.
    // The first successful refresh binds this slot to its real ID and bounds.
    display_id_map_[0] = kCGNullDirectDisplay;
    display_info_list_.emplace_back(nullptr, MakeDisplayStreamId(0), true,
                                    0, 0, 0, 0);
  }
  for (CGDirectDisplayID display_id : display_ids) {
    // CGDisplayBounds is the global Core Graphics/AppKit point rectangle:
    // origins may be negative or non-zero on a multi-display desktop. Keep
    // this geometry in DisplayInfo for input injection; it is not the raster
    // size used by ScreenCaptureKit below.
    CGRect bounds = CGDisplayBounds(display_id);
    bool is_primary = CGDisplayIsMain(display_id);

    std::string name = GetDisplayName(display_id);
    if (name.empty()) {
      name = MakeDisplayStreamId(display_info_list_.size());
    }

    LOG_INFO("macOS display discovered: index={}, display_id={}, name='{}'",
             display_info_list_.size(), display_id, name);

    DisplayInfo info((void *)(uintptr_t)display_id, name, is_primary,
                     static_cast<int>(bounds.origin.x), static_cast<int>(bounds.origin.y),
                     static_cast<int>(bounds.origin.x + bounds.size.width),
                     static_cast<int>(bounds.origin.y + bounds.size.height));
    display_info_list_.push_back(info);
    display_id_map_[display_info_list_.size() - 1] = display_id;
  }

  first_session_slot_ = static_cast<int>(display_info_list_.size());
  initial_monitor_index_ = 0;
  current_monitor_index_ = initial_monitor_index_;
  current_display_ = display_id_map_[current_monitor_index_];
  selected_key_.clear();
  current_stream_id_ = MakeDisplayStreamId(current_monitor_index_);
  active_stream_id_ = current_stream_id_;
  pending_stream_id_ = current_stream_id_;
  return 0;
}

void ScreenCapturerSckImpl::WakeDisplayLocked() {
  // Keep the ID across retries. IOKit updates or replaces it as the user's
  // display sleep timer expires. A sleep inhibitor alone cannot wake a Mac.
  const auto result = IOPMAssertionDeclareUserActivity(
      CFSTR("Farlink remote control"), kIOPMUserActiveLocal, &activity_id_);
  if (result != kIOReturnSuccess) LOG_WARN("Cannot wake the remote display: {}", result);
}

void ScreenCapturerSckImpl::EndCaptureActivityLocked() {
  if (activity_id_ != kIOPMNullAssertionID) {
    IOPMAssertionRelease(activity_id_);
    activity_id_ = kIOPMNullAssertionID;
  }
}

int ScreenCapturerSckImpl::Start(bool show_cursor) {
  SckHelper* helper;
  uint64_t session;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (display_info_list_.empty() || !helper_) {
      LOG_ERROR("Cannot start capturer: display info not initialized");
      return -1;
    }
    if (capture_requested_) return 0;
    lock_monitor_.ResetThrottle();
    lock_monitor_.Poll();
    if (lock_monitor_.IsLocked() || (current_display_ && CGDisplayIsAsleep(current_display_)))
      cached_content_ = nil;
    WakeDisplayLocked();
    idle_ = false;
    show_cursor_ = show_cursor;
    capture_requested_ = true;
    stream_running_ = received_frame_ = recovery_pending_ = false;
    recovery_attempt_ = 0;
    suspended_since_ = {};
    capture_attempt_started_ = {};
    enumeration_stall_logged_ = false;
    session = ++capture_session_;
    helper = helper_;
    invalid_stream_id_logged_ = false;
    native_output_logged_ = false;
  }
  [helper scheduleHealthCheck:session];
  StartOrReconfigureCapturer();
  return 0;
}

int ScreenCapturerSckImpl::SetCursorCapture(bool show_cursor) {
  bool should_reconfigure = false;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (show_cursor_ == show_cursor) return 0;
    show_cursor_ = show_cursor;
    // A stopped capturer takes the value on the next Start(); a live one
    // reconfigure asynchronously. applied_configuration_ remains the previous
    // completed configuration until the update finishes, so state reporting
    // never claims the new embedding early.
    should_reconfigure = capture_requested_;
  }
  if (should_reconfigure) StartOrReconfigureCapturer();
  return 0;
}

bool ScreenCapturerSckImpl::CaptureCursorEmbedded() {
  std::lock_guard<std::mutex> lock(lock_);
  return capture_requested_ && applied_configuration_ != nil &&
         applied_configuration_.showsCursor;
}

bool ScreenCapturerSckImpl::BindSessionDisplay(uint32_t id, std::string& key) {
  std::lock_guard lock(lock_);
  if (!capture_requested_ || !id || !CGDisplayIsActive(id) || !CGDisplayIsOnline(id) ||
      CGDisplayIsInMirrorSet(id) || CGDisplayIsMain(id) || CGDisplayIsBuiltin(id) ||
      CGDisplayVendorNumber(id) != mac_virtual_display_policy::kFarlinkVendorID ||
      CGDisplayModelNumber(id) != mac_virtual_display_policy::kFarlinkProductID) return false;
  const int slot = mac_virtual_display_policy::SessionStreamSlot(
      display_id_map_, first_session_slot_, kMaxResolutionDisplays, id);
  if (slot < 0) return false;
  const auto bounds = CGDisplayBounds(id);
  if (CGRectIsEmpty(bounds)) return false;
  auto name = GetDisplayName(id);
  if (name.empty()) name = "Farlink Virtual Display";
  DisplayInfo info(reinterpret_cast<void*>(uintptr_t(id)), name, false,
      int(CGRectGetMinX(bounds)), int(CGRectGetMinY(bounds)),
      int(CGRectGetMaxX(bounds)), int(CGRectGetMaxY(bounds)));
  CGDirectDisplayID resolved = 0;
  if (!ResolveMacResolutionDisplay(info, resolved, key) || id != resolved) return false;
  auto mode = CGDisplayCopyDisplayMode(id);
  const auto size = MacDisplayResolution(mode);
  if (mode) CGDisplayModeRelease(mode);
  if (!ValidDisplayResolution(size)) return false;
  if (slot < static_cast<int>(display_info_list_.size()) &&
      display_info_list_[slot].handle == info.handle)
    info.session_binding = display_info_list_[slot].session_binding;
  if (!info.session_binding) info.session_binding = DisplayInfo::NewSessionBinding();
  display_id_map_[slot] = id;
  if (slot == static_cast<int>(display_info_list_.size()))
    display_info_list_.push_back(std::move(info));
  else
    display_info_list_[slot] = std::move(info);
  cached_content_ = nil;
  return true;
}

bool ScreenCapturerSckImpl::UnbindSessionDisplay(uint32_t id) {
  bool reset = false, reconfigure = false;
  SCStream* retired = nil;
  std::optional<MacCaptureStartupSample> startup;
  {
    std::lock_guard lock(lock_);
    const auto removed = mac_virtual_display_policy::RemoveSessionStream(
        display_id_map_, display_info_list_, first_session_slot_, current_monitor_index_, id);
    if (removed.slot < 0) return false;
    cached_content_ = nil;
    reset = removed.reset_selection;
    if (reset) {
      selected_key_.clear();
      current_monitor_index_ = initial_monitor_index_;
      current_display_ = display_id_map_.at(initial_monitor_index_);
      current_stream_id_ = MakeDisplayStreamId(initial_monitor_index_);
    }

    // Closing a selected output can race a switch to/from it. Retire the
    // old SCStream and invalidate its callbacks before this slot is reused.
    // Leave an unrelated live stream alone.
    const auto removed_stream = MakeDisplayStreamId(removed.slot);
    if (reset || active_stream_id_ == removed_stream || pending_stream_id_ == removed_stream) {
      retired = stream_;
      startup = startup_timing_.Finish(MacCaptureStartupSample::Result::kStopped,
                                       Clock::now());
      stream_ = nil;
      ++configuration_generation_;
      configuration_in_flight_ = enumeration_in_flight_ = reconfigure_pending_ = false;
      stream_running_ = received_frame_ = recovery_pending_ = false;
      suspended_since_ = {};
      applied_configuration_ = nil;
      active_stream_id_ = pending_stream_id_ = current_stream_id_;
      reconfigure = capture_requested_;
      if (retired && privacy_) privacy_->CaptureChanged(false);
    }
  }
  [retired stopCaptureWithCompletionHandler:nil];
  LogMacCaptureStartup(startup);
  if (reconfigure) StartOrReconfigureCapturer();
  return reset;
}

int ScreenCapturerSckImpl::SwitchTo(int monitor_index) {
  return SwitchToImpl(monitor_index, nullptr);
}

int ScreenCapturerSckImpl::SwitchToKeyed(int monitor_index, const std::string& key) {
  return SwitchToImpl(monitor_index, &key);
}

int ScreenCapturerSckImpl::SwitchToImpl(int monitor_index, const std::string* expected) {
  bool should_reconfigure = false;
  {
    std::lock_guard<std::mutex> lock(lock_);
    auto display_it = display_id_map_.find(monitor_index);
    if (display_it == display_id_map_.end() || monitor_index < 0 ||
        monitor_index >= static_cast<int>(display_info_list_.size())) {
      LOG_WARN("SwitchTo skipped, invalid monitor_index={}, displays={}",
               monitor_index, display_id_map_.size());
      return -1;
    }
    if (expected) {
      CGDirectDisplayID id = 0;
      std::string key;
      if (!ResolveMacResolutionDisplay(display_info_list_[monitor_index], id, key) ||
          id != display_it->second || key != *expected) return -1;
    }
    selected_key_ = expected ? *expected : std::string{};
    current_monitor_index_ = monitor_index;
    current_display_ = display_it->second;
    current_stream_id_ = MakeDisplayStreamId(monitor_index);
    if (!capture_requested_ || stream_ == nil) {
      active_stream_id_ = current_stream_id_;
    }
    should_reconfigure = capture_requested_;
  }
  if (should_reconfigure) {
    StartOrReconfigureCapturer();
  }
  return 0;
}

int ScreenCapturerSckImpl::ResetToInitialMonitor() {
  const int target = initial_monitor_index_;
  bool should_reconfigure = false;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (display_info_list_.empty()) return -1;
    auto display_it = display_id_map_.find(target);
    if (display_it == display_id_map_.end()) {
      LOG_WARN("ResetToInitialMonitor skipped, invalid monitor_index={}", target);
      return -1;
    }
    const CGDirectDisplayID target_display = display_it->second;
    selected_key_.clear();
    if (current_display_ == target_display &&
        current_monitor_index_ == target) {
      return 0;
    }
    current_monitor_index_ = target;
    current_display_ = target_display;
    current_stream_id_ = MakeDisplayStreamId(target);
    if (!capture_requested_ || stream_ == nil) {
      active_stream_id_ = current_stream_id_;
    }
    should_reconfigure = capture_requested_ && stream_ != nil;
  }

  // Resetting session state must not create a capture stream. Preserve the
  // selected monitor for the next Start(), and only reconfigure an active one.
  if (should_reconfigure) {
    StartOrReconfigureCapturer();
  }
  return 0;
}

void ScreenCapturerSckImpl::SetCaptureShortEdge(int pixels) {
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (capture_short_edge_ == pixels) return;
    capture_short_edge_ = pixels;
    if (!capture_requested_) return;
  }
  StartOrReconfigureCapturer();
}

void ScreenCapturerSckImpl::SetTrueColorEnabled(bool enabled) {
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (true_color_enabled_ == enabled) return;
    true_color_enabled_ = enabled;
    if (!capture_requested_) return;
  }
  StartOrReconfigureCapturer();
}

void ScreenCapturerSckImpl::SetHdrEnabled(bool enabled) {
#if defined(__arm64__) || defined(__aarch64__)
  if (@available(macOS 15.0, *)) {
    {
      std::lock_guard<std::mutex> lock(lock_);
      if (hdr_enabled_ == enabled) return;
      hdr_enabled_ = enabled;
      hdr_source_.store(false);
      if (!capture_requested_) return;
    }
    StartOrReconfigureCapturer();
  }
#endif
}

int ScreenCapturerSckImpl::Destroy() {
  Stop();
  SckHelper *helper_to_release = nil;
  {
    std::lock_guard<std::mutex> lock(lock_);
    current_display_ = 0;
    current_stream_id_.clear();
    active_stream_id_.clear();
    pending_stream_id_.clear();
    _on_data = nullptr;
    helper_to_release = helper_;
    helper_ = nil;
  }

  [helper_to_release releaseCapturer];

  return 0;
}

int ScreenCapturerSckImpl::Stop() {
  SCStream* old_stream;
  std::optional<MacCaptureStartupSample> startup;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (startup_timing_.Pending()) {
      startup = startup_timing_.Finish(
          MacCaptureStartupSample::Result::kStopped, Clock::now());
    }
    capture_requested_ = false;
    stream_running_ = received_frame_ = recovery_pending_ = false;
    recovery_attempt_ = 0;
    suspended_since_ = {};
    ++capture_session_;
    configuration_in_flight_ = reconfigure_pending_ = false;
    enumeration_in_flight_ = false;
    capture_attempt_started_ = {};
    applied_configuration_ = nil;
    ++configuration_generation_;
    old_stream = stream_;
    stream_ = nil;
    EndCaptureActivityLocked();
    if (privacy_) privacy_->CaptureChanged(false);
  }
  [old_stream stopCaptureWithCompletionHandler:nil];
  LogMacCaptureStartup(startup);
  return 0;
}

void ScreenCapturerSckImpl::OnShareableContentCreated(SCShareableContent *content,
                                                     uint64_t generation, uint64_t revision,
                                                     NSError* error) {
  {
    std::lock_guard<std::mutex> lock(lock_);
    // Late completions may describe the desktop from before a lock, display
    // wake or session change. Never seed a replacement stream from them.
    if (!capture_requested_ || generation != configuration_generation_) return;
    if (content.displays.count && content != cached_content_) {
      // The timestamp is only refreshed for genuinely new content: reusing
      // the cached object must not extend its validity window, or retries
      // could keep it alive forever.
      cached_content_ = content;
      cached_content_revision_ = revision;
      cached_content_time_ = Clock::now();
    }
    configuration_in_flight_ = false;
    enumeration_in_flight_ = false;
  }

  // The window list belongs to the privacy revision present when the request
  // was issued. A newer cover must be enumerated by a new request.
  if (GetMacPrivacyCaptureState().revision != revision) {
    StartOrReconfigureCapturer();
    return;
  }

  if (error || !content) {
    RecoverCapture(generation, "getShareableContent failed: " + NSErrorToString(error),
                   nil, !CaptureWasDeniedOrStopped(error));
    return;
  }

  if (!content.displays || content.displays.count == 0) {
    RecoverCapture(generation, "getShareableContent returned no displays");
    return;
  }

  SCDisplay *captured_display = nil;
  bool show_cursor = false;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (!capture_requested_ || generation != configuration_generation_) return;

    int logical_index = current_monitor_index_;
    if (logical_index < 0 ||
        logical_index >= static_cast<int>(display_info_list_.size())) {
      logical_index = 0;
    }

    SCDisplay *logical_fallback = nil;
    int display_index = 0;
    for (SCDisplay *display in content.displays) {
      if (display_index == logical_index) logical_fallback = display;
      if (current_display_ != 0 && current_display_ == display.displayID) {
        captured_display = display;
        break;
      }
      ++display_index;
    }
    if (captured_display && !selected_key_.empty()) {
      CGDirectDisplayID id = 0;
      std::string key;
      if (!ResolveMacResolutionDisplay(display_info_list_[logical_index], id, key) ||
          id != captured_display.displayID || key != selected_key_) captured_display = nil;
    }
    // SCK can enumerate in a different order after hotplug. Never fill a
    // virtual slot by position, or alias a session output as a physical one.
    if (!captured_display && selected_key_.empty() && logical_index < first_session_slot_) {
      captured_display = logical_fallback ? logical_fallback
                                          : content.displays.firstObject;
      if (!logical_fallback) logical_index = 0;
      const auto farlink = [](CGDirectDisplayID id) {
        return CGDisplayVendorNumber(id) == mac_virtual_display_policy::kFarlinkVendorID &&
               CGDisplayModelNumber(id) == mac_virtual_display_policy::kFarlinkProductID;
      };
      if (current_display_ && farlink(captured_display.displayID)) {
        captured_display = nil;
        for (SCDisplay* candidate in content.displays) {
          if (!farlink(candidate.displayID) && CGDisplayIsActive(candidate.displayID)) {
            captured_display = candidate;
            break;
          }
        }
      }
    }

    if (captured_display) {
      const CGDirectDisplayID old_display = current_display_;
      const CGDirectDisplayID new_display = captured_display.displayID;
      const std::string stable_stream_id = ResolveDisplayStreamId(
          current_stream_id_.c_str(), display_info_list_.size(), logical_index);
      if (stable_stream_id.empty()) {
        LOG_ERROR("Cannot map macOS display {} to a registered video stream",
                  new_display);
        return;
      }

      current_monitor_index_ = logical_index;
      current_display_ = new_display;
      current_stream_id_ = stable_stream_id;
      pending_stream_id_ = stable_stream_id;
      display_id_map_[logical_index] = new_display;
      CGRect bounds = CGDisplayBounds(new_display);
      auto& info = display_info_list_[logical_index];
      info.handle = (void *)(uintptr_t)new_display;
      info.is_primary = CGDisplayIsMain(new_display);
      info.left = static_cast<int>(bounds.origin.x);
      info.top = static_cast<int>(bounds.origin.y);
      info.right = static_cast<int>(bounds.origin.x + bounds.size.width);
      info.bottom = static_cast<int>(bounds.origin.y + bounds.size.height);
      info.width = info.right - info.left;
      info.height = info.bottom - info.top;
      const std::string refreshed_name = GetDisplayName(new_display);
      if (!refreshed_name.empty()) {
        info.name = refreshed_name;
      }

      if (old_display != new_display) {
        LOG_INFO("macOS display mapping refreshed: slot={}, old_id={}, "
                 "new_id={}, stream='{}'",
                 logical_index, old_display, new_display, stable_stream_id);
      }
    }
    show_cursor = show_cursor_;
  }

  if (!captured_display) {
    RecoverCapture(generation, "Failed to find valid display");
    return;
  }

  const auto privacy_capture = GetMacPrivacyCaptureState();
  // The cursor sprite is included only when this stream embeds the cursor.
  // Other controllers receive the unchanged cursor metadata separately.
  auto excluded_ids = privacy_capture.excluded_windows;
  if (!show_cursor && privacy_capture.cursor_window)
    excluded_ids.push_back(privacy_capture.cursor_window);
  NSMutableArray<SCWindow*>* excluded = [NSMutableArray array];
  for (SCWindow* window in content.windows) {
    if (std::find(excluded_ids.begin(), excluded_ids.end(), window.windowID) != excluded_ids.end())
      [excluded addObject:window];
  }
  // Newly registered transparent covers may need another enumeration. Never
  // acknowledge a partial exclusion or remove an active cover's filter.
  const bool privacy_filter_complete = excluded.count == excluded_ids.size();
  if (!privacy_filter_complete) {
    // This enumeration provably missed windows the privacy system expects.
    // The retries below exist to pick up covers WindowServer is still
    // registering, so they must re-enumerate: drop the cached entry instead
    // of letting them reuse this stale window list.
    std::lock_guard<std::mutex> lock(lock_);
    if (cached_content_ == content) cached_content_ = nil;
  }
  LOG_INFO("macOS privacy filter: generation={}, revision={}, requested={}, excluded={}",
           generation, privacy_capture.revision, excluded_ids.size(),
           excluded.count);
  if (!privacy_filter_complete) {
    bool have_stream;
    { std::lock_guard lock(lock_); have_stream = stream_ != nil; }
    if (privacy_capture.applied_revision == privacy_capture.revision) {
      if (privacy_) privacy_->Fail("ScreenCaptureKit could not enumerate every privacy cover");
      return; // Preserve the existing exclusion until recovery removes covers.
    }
    if (have_stream) {
      RetryPrivacyFilter();
      return; // Transparent covers are still being registered by WindowServer.
    }
    // Start ordinary capture even if a newly created, still-transparent cover
    // is not enumerable yet. Retry exclusion after start; never acknowledge it.
    [excluded removeAllObjects];
  }
  SCContentFilter *filter = [[SCContentFilter alloc] initWithDisplay:captured_display
                                                    excludingWindows:excluded];
  if (!filter) {
    RecoverCapture(generation, "Failed to create SCContentFilter");
    return;
  }

  SCStreamConfiguration *config = [[SCStreamConfiguration alloc] init];
  if (!config) {
    RecoverCapture(generation, "Failed to create SCStreamConfiguration");
    return;
  }

  // BT.709 is the exact matrix the sRGB desktop is rasterized in; tagging the
  // capture stream with ITU_R_601_4 forced ScreenCaptureKit to convert reds/
  // greens through a legacy SDTV matrix before encode, a visible color shift.
  config.colorMatrix = ResolveSckColorMatrix();
  config.colorSpaceName = kCGColorSpaceSRGB;
  config.showsCursor = show_cursor;
  const size_t raw_width = static_cast<size_t>(
      std::llround(filter.contentRect.size.width * filter.pointPixelScale));
  const size_t raw_height = static_cast<size_t>(
      std::llround(filter.contentRect.size.height * filter.pointPixelScale));
  config.captureResolution = SCCaptureResolutionAutomatic;
  config.minimumFrameInterval = CMTimeMake(1, fps_);
  // Bound capture-side queueing. macOS defaults to a queueDepth of 8, which
  // lets stale frames accumulate hidden capture lag whenever the downstream
  // pipeline briefly falls behind; 3 is the safe minimum given the encode
  // pool retention documented at ResolveSckQueueDepth. Include the depth in
  // the live-stream comparison below so an env change applies on restart.
  config.queueDepth = ResolveSckQueueDepth();

  std::unique_lock<std::mutex> lock(lock_);
  if (!capture_requested_ || generation != configuration_generation_) return;
  if (configuration_in_flight_) { reconfigure_pending_ = true; return; }
  // Scale at the compositor before allocating the capture surfaces. Keep
  // DisplayInfo in native coordinates for input and resolution negotiation.
  const auto [output_width, output_height] = CaptureExtentForShortEdge(
      static_cast<uint32_t>(std::max<size_t>(2, raw_width & ~size_t(1))),
      static_cast<uint32_t>(std::max<size_t>(2, raw_height & ~size_t(1))),
      capture_short_edge_);
  config.width = output_width;
  config.height = output_height;
  // A pixel-format change takes the updateConfiguration branch on a live stream.
  // 420f (full-range) carries all 256 luma codes through capture; the legacy
  // 420v video-range choice crushed 0..255 into the 16..235 studio swing
  // (220 distinct levels) before the frame ever reached the encoder, which
  // quantizes dark-mode UI gradients into visible banding. VideoToolbox
  // accepts 420f natively and emits self-describing VUI (full_range=1,
  // BT.709) straight from the pixel buffer attachments; CopyCapturedPixel-
  // BufferToNv12 and the Metal renderer both read those same attachments.
#if defined(__arm64__) || defined(__aarch64__)
  if (@available(macOS 14.0, *)) {
    config.pixelFormat = true_color_enabled_
                             ? kCVPixelFormatType_444YpCbCr10BiPlanarFullRange
                             : ResolveSck420PixelFormat();
  } else {
    // Pre-14 systems still negotiate 4:4:4 through the BGRA/x265 path.
    config.pixelFormat = true_color_enabled_ ? kCVPixelFormatType_32BGRA
                                             : ResolveSck420PixelFormat();
  }
#else
  // Intel VideoToolbox has no supported HEVC 4:4:4 surface encoder. BGRA is
  // the lossless capture format there; the CPU I444 fallback handles HEVC.
  config.pixelFormat = true_color_enabled_ ? kCVPixelFormatType_32BGRA
                                           : ResolveSck420PixelFormat();
#endif
  // Canonical HDR is for a different display, not the local panel's EDR
  // headroom. xf44 carries the same PQ samples to both HEVC profiles.
  if (@available(macOS 15.0, *)) {
    if (hdr_enabled_) {
      config.captureDynamicRange = SCCaptureDynamicRangeHDRCanonicalDisplay;
      config.pixelFormat = kCVPixelFormatType_444YpCbCr10BiPlanarFullRange;
      config.colorSpaceName = kCGColorSpaceITUR_2100_PQ;
      config.colorMatrix = kCVImageBufferYCbCrMatrix_ITU_R_2020;
    }
  }
  if (GetMacPrivacyCaptureState().revision != revision) {
    lock.unlock();
    RetryPrivacyFilter();
    return;
  }
  configuration_in_flight_ = true;
  // Arm the health clocks only now that the stream operation is actually
  // being issued. Content enumeration — which can cost seconds inside this
  // process — must never consume the stream-start budget.
  configuration_started_ = Clock::now();
  capture_attempt_started_ = Clock::now();

  if (stream_) {
    SckHelper* helper = helper_;
    SCStream* source = stream_;
    auto finished = ^(NSError* error) {
      [helper configurationFinished:source generation:generation revision:revision
                            complete:privacy_filter_complete configuration:config error:error];
    };
    // Apply configuration before its filter and acknowledge the final update.
    // Privacy-only toggles do not need a configuration change.
    const bool same_config = applied_configuration_ &&
        applied_configuration_.width == config.width &&
        applied_configuration_.height == config.height &&
        applied_configuration_.showsCursor == config.showsCursor &&
        applied_configuration_.pixelFormat == config.pixelFormat &&
        CFEqual(applied_configuration_.colorSpaceName, config.colorSpaceName) &&
        applied_configuration_.queueDepth == config.queueDepth &&
        CMTimeCompare(applied_configuration_.minimumFrameInterval, config.minimumFrameInterval) == 0;
    if (same_config) {
      [source updateContentFilter:filter completionHandler:finished];
    } else {
      [source updateConfiguration:config completionHandler:^(NSError* error) {
        if (error) finished(error);
        else [source updateContentFilter:filter completionHandler:finished];
      }];
    }
  } else {
    stream_ = [[SCStream alloc] initWithFilter:filter configuration:config delegate:helper_];

    // Use USER_INTERACTIVE QoS so backgrounded host capture is never demoted
    // onto Efficiency cores or App Nap throttled while delivering video frames.
    NSError *add_stream_output_error = nil;
    dispatch_queue_attr_t queue_attr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
    dispatch_queue_t queue = dispatch_queue_create("ScreenCaptureKit.Queue", queue_attr);
    bool add_stream_output_result = [stream_ addStreamOutput:helper_
                                                        type:SCStreamOutputTypeScreen
                                          sampleHandlerQueue:queue
                                                       error:&add_stream_output_error];

    if (!add_stream_output_result) {
      lock.unlock();
      RecoverCapture(generation, "addStreamOutput failed: " +
                                    NSErrorToString(add_stream_output_error));
      return;
    }

    SckHelper* helper = helper_;
    SCStream* source = stream_;
    auto handler = ^(NSError *error) {
      [helper configurationFinished:source generation:generation revision:revision
                            complete:privacy_filter_complete configuration:config error:error];
    };

    active_stream_id_ = pending_stream_id_;
    if (MacCaptureStartupTimingEnabled())
      startup_timing_.Begin(generation, Clock::now());
    [stream_ startCaptureWithCompletionHandler:handler];
  }
}

void ScreenCapturerSckImpl::RetryPrivacyFilter() {
  SckHelper* helper;
  {
    std::lock_guard lock(lock_);
    if (!capture_requested_) return;
    helper = helper_;
  }
  // The retained helper safely ignores this callback after Destroy().
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC),
                 dispatch_get_main_queue(), ^{ [helper privacyCoversChanged:nil]; });
}

void ScreenCapturerSckImpl::ConfigurationFinished(SCStream* source, uint64_t generation,
                                                  uint64_t revision, bool complete,
                                                  SCStreamConfiguration* configuration,
                                                  NSError* error) {
  bool refresh = false;
  std::optional<MacCaptureStartupSample> startup;
  {
    std::lock_guard lock(lock_);
    if (!capture_requested_ || source != stream_ ||
        generation != configuration_generation_) return;
    configuration_in_flight_ = false;
    const auto current = GetMacPrivacyCaptureState();
    refresh = reconfigure_pending_ || current.revision != revision;
    reconfigure_pending_ = false;
    if (!error) {
      stream_running_ = true;
      if (!received_frame_ || startup_timing_.Pending()) {
        const auto now = Clock::now();
        if (!received_frame_) stream_started_at_ = now;
        startup = startup_timing_.Complete(generation, now);
      }
      applied_configuration_ = configuration;
      active_stream_id_ = pending_stream_id_;
      if (privacy_) privacy_->CaptureChanged(true);
      if (complete && !refresh && generation == configuration_generation_)
        AcknowledgeMacPrivacyCapture(revision);
      refresh = refresh || !complete;
    }
    LOG_INFO("macOS privacy filter completed: generation={}, revision={}, complete={}, refresh={}, error={}",
             generation, revision, complete, refresh, NSErrorToString(error));
  }
  LogMacCaptureStartup(startup);
  if (error) {
    RecoverCapture(generation, "ScreenCaptureKit configuration failed: " +
                                  NSErrorToString(error), nil, !CaptureWasDeniedOrStopped(error));
    return;
  }
  if (refresh) RetryPrivacyFilter();
}

void ScreenCapturerSckImpl::RecoverCapture(uint64_t generation,
                                          const std::string& reason,
                                          SCStream* stopped_stream, bool retry) {
  SCStream* old_stream;
  std::optional<MacCaptureStartupSample> startup;
  {
    std::lock_guard lock(lock_);
    // A stop invalidates the whole stream, including any newer configuration
    // request. Enumeration/operation failures only invalidate their generation.
    if (!capture_requested_ ||
        (stopped_stream ? stopped_stream != stream_
                        : generation != configuration_generation_)) return;
    if (startup_timing_.Pending()) {
      startup = startup_timing_.Finish(
          retry ? MacCaptureStartupSample::Result::kRecovery
                : MacCaptureStartupSample::Result::kStopped,
          Clock::now());
    }
    // A stopped stream has already completed teardown in ScreenCaptureKit.
    old_stream = stopped_stream ? nil : stream_;
    if (stopped_stream || suspended_since_ != Clock::time_point{} || !stream_)
      cached_content_ = nil;
    stream_ = nil;
    stream_running_ = received_frame_ = idle_ = false;
    configuration_in_flight_ = reconfigure_pending_ = false;
    enumeration_in_flight_ = false;
    capture_attempt_started_ = {};
    stream_started_at_ = {};
    applied_configuration_ = nil;
    suspended_since_ = {};
    ++configuration_generation_; // Revoke pending completions and frames.
    recovery_pending_ = retry;
    if (retry) {
      const auto delay = std::chrono::seconds(
          std::min(1u << std::min(recovery_attempt_, 3u), 5u));
      recovery_attempt_ = std::min(recovery_attempt_ + 1, 4u);
      next_recovery_ = Clock::now() + delay;
      LOG_WARN("ScreenCaptureKit recovery: {}; retry in {} s", reason, delay.count());
    } else {
      capture_requested_ = false;
      ++capture_session_;
      EndCaptureActivityLocked();
      LOG_INFO("ScreenCaptureKit capture ended: {}", reason);
    }
    // A replacement stream must never inherit an acknowledged privacy filter.
    if (privacy_) {
      privacy_->Fail(reason);
      privacy_->CaptureChanged(false);
    }
  }
  [old_stream stopCaptureWithCompletionHandler:nil];
  LogMacCaptureStartup(startup);
}

bool ScreenCapturerSckImpl::CheckCaptureHealth(uint64_t session) {
  uint64_t generation;
  bool retry = false;
  const char* failure = nullptr;
  {
    std::lock_guard lock(lock_);
    if (!capture_requested_ || session != capture_session_) return false;
    generation = configuration_generation_;
    const auto now = Clock::now();
    // A stream can go idle or stop sending samples entirely as WindowServer
    // switches to loginwindow. Arm a fresh-frame deadline once per transition.
    // An unchanged desktop can legitimately send idle samples indefinitely.
    const auto edge = lock_monitor_.Poll(now);
    const bool transition = edge.became_locked || edge.became_unlocked;
    if (transition) cached_content_ = nil;
    if (edge.became_locked) WakeDisplayLocked();
    if (stream_running_ && suspended_since_ == Clock::time_point{}) {
      if (transition) {
        suspended_since_ = now;
      } else if (idle_ && current_display_ && CGDisplayIsAsleep(current_display_)) {
        WakeDisplayLocked();
        suspended_since_ = now;
      }
      // A sleeping display may stop sending even status-only buffers. A new
      // image clears this flag before the next health check on a live stream.
      idle_ = true;
    }
    if (recovery_pending_) {
      if (now >= next_recovery_) {
        recovery_pending_ = false;
        capture_attempt_started_ = {};
        if (current_display_ && CGDisplayIsAsleep(current_display_)) WakeDisplayLocked();
        retry = true;
      }
    } else if (enumeration_in_flight_) {
      // The enumeration is a distinct operation with its own budget. It must
      // not consume the stream-start budget, and a stalled enumeration must
      // not wedge recovery forever either: abandoning the attempt revokes
      // the late completion through the generation bump and the retry can
      // re-enumerate or reuse a cached result.
      if (now - enumeration_started_ >= kCaptureStartTimeout) {
        failure = "ScreenCaptureKit content enumeration timed out";
      } else if (!enumeration_stall_logged_ &&
                 now - enumeration_started_ >= std::chrono::seconds(1)) {
        enumeration_stall_logged_ = true;
        LOG_INFO("ScreenCaptureKit content enumeration still pending after 1 s");
      }
    } else if (configuration_in_flight_ &&
               now - configuration_started_ >= kCaptureStartTimeout) {
      failure = "ScreenCaptureKit configuration timed out";
    } else if (stream_running_ && !received_frame_ &&
               stream_started_at_ != Clock::time_point{} &&
               now - stream_started_at_ >= kFirstFrameTimeout) {
      failure = "ScreenCaptureKit stream produced no frames after starting";
    } else if ((!stream_running_ || !received_frame_) &&
               capture_attempt_started_ != Clock::time_point{} &&
               now - capture_attempt_started_ >= kCaptureStartTimeout) {
      // Catch-all for attempts that die without completing or entering
      // recovery (for example a filter-construction failure path): this keeps
      // the original whole-attempt budget. The short budget above only
      // applies once the stream start has actually completed.
      failure = "ScreenCaptureKit did not deliver its first frame";
    } else if (suspended_since_ != Clock::time_point{} &&
               now - suspended_since_ >= kFirstFrameTimeout) {
      failure = "ScreenCaptureKit frame updates remained suspended";
    }
  }
  if (failure) RecoverCapture(generation, failure);
  if (retry) StartOrReconfigureCapturer();
  return true;
}

void ScreenCapturerSckImpl::CaptureStopped(SCStream* source, NSError* error) {
  if (!source) return;
  // The system's explicit Stop Sharing action cancels capture until the next
  // connection. Only unexpected/system interruptions should restart it.
  RecoverCapture(0, "ScreenCaptureKit stream stopped: " + NSErrorToString(error),
                 source, !CaptureWasDeniedOrStopped(error));
}

void ScreenCapturerSckImpl::CapturePaused(SCStream* source, bool idle) {
  std::lock_guard lock(lock_);
  if (!capture_requested_ || source != stream_) return;
  idle_ = idle;
  if (!idle && suspended_since_ == Clock::time_point{}) {
    suspended_since_ = Clock::now();
    if (current_display_ && CGDisplayIsAsleep(current_display_)) WakeDisplayLocked();
  }
}

void ScreenCapturerSckImpl::OnNewCVPixelBuffer(SCStream* source,
                                              CVPixelBufferRef pixelBuffer) {
  if (!pixelBuffer) {
    return;
  }

  const size_t width = CVPixelBufferGetWidth(pixelBuffer);
  const size_t height = CVPixelBufferGetHeight(pixelBuffer);
  const OSType pixel_format = CVPixelBufferGetPixelFormatType(pixelBuffer);
  const bool nv12 = IsMacNv12(pixel_format);
  const bool bgra = pixel_format == kCVPixelFormatType_32BGRA;
  const bool planar = IsMacYuv444(pixel_format) || nv12;
  constexpr size_t max_size = std::numeric_limits<int>::max();
  if (width == 0 || height == 0 || width > max_size || height > max_size ||
      (width & 1U) || (height & 1U) || (!bgra && (!planar || !CVPixelBufferIsPlanar(pixelBuffer) ||
      CVPixelBufferGetPlaneCount(pixelBuffer) < 2))) {
    LOG_ERROR("Invalid CVPixelBuffer: width={}, height={}, format={}, planes={}",
              width, height, pixel_format,
              CVPixelBufferGetPlaneCount(pixelBuffer));
    return;
  }

  // MiniRtcVideoFrame::size is a logical packed NV12 extent, even for native
  // descriptors. Never use it to copy 4:4:4 storage: xf44/444v stay native.
  const size_t pixels = width * height;
  const size_t logical_size = pixels + pixels / 2;
  if (logical_size > max_size) {
    LOG_ERROR("Captured frame is too large: {}x{}", width, height);
    return;
  }

  cb_desktop_data callback;
  std::string stream_id;
  bool log_native_output = false;
  std::optional<MacCaptureStartupSample> startup;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (!_on_data || !capture_requested_ || source != stream_) {
      return;
    }
    if (active_stream_id_.empty()) {
      if (!invalid_stream_id_logged_) {
        LOG_ERROR("Dropping macOS frames without a registered stream id, "
                  "display_id={}",
                  current_display_);
        invalid_stream_id_logged_ = true;
      }
      return;
    }
    // Snapshot under the lock for delivery after unlock, when a concurrent
    // switch can change active_stream_id_. No per-frame ID lookup is needed.
    bool pq = false;
    if (pixel_format == kCVPixelFormatType_444YpCbCr10BiPlanarFullRange) {
      if (const auto transfer = CVBufferCopyAttachment(pixelBuffer, kCVImageBufferTransferFunctionKey, nullptr)) {
        pq = CFEqual(transfer, kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ);
        CFRelease(transfer);
      }
    }
    // A reconfiguration can leave one or more old frames in the SCK pool.
    if (hdr_enabled_ != pq) return;
    hdr_source_.store(pq);
    stream_id = active_stream_id_;
    invalid_stream_id_logged_ = false;
    if (!received_frame_ && startup_timing_.Pending())
      startup = startup_timing_.FirstFrame(Clock::now());
    received_frame_ = true;
    idle_ = false;
    suspended_since_ = {};
    recovery_attempt_ = 0;
    callback = _on_data;
    if (!native_output_logged_) {
      native_output_logged_ = true;
      log_native_output = true;
    }
  }

  if (log_native_output) {
    LOG_INFO("macOS ScreenCaptureKit native frame output enabled");
  }
  if (bgra) {
    if (CVPixelBufferLockBaseAddress(pixelBuffer, kCVPixelBufferLock_ReadOnly) !=
        kCVReturnSuccess) return;
    const auto* pixels = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(pixelBuffer));
    const size_t pitch = CVPixelBufferGetBytesPerRow(pixelBuffer);
    const MiniRtcNativeVideoFrame* planar_frame = nullptr;
    if (pixels && pitch <= static_cast<size_t>(std::numeric_limits<int>::max())) {
      std::lock_guard<std::mutex> conversion_lock(planar_frames_mutex_);
      planar_frame = planar_frames_.Convert(pixels, static_cast<int>(pitch),
                                            static_cast<int>(width), static_cast<int>(height));
    }
    CVPixelBufferUnlockBaseAddress(pixelBuffer, kCVPixelBufferLock_ReadOnly);
    if (!planar_frame) return;
    // Intel macOS lacks a native 4:4:4 ScreenCaptureKit surface. Capture
    // lossless BGRA and convert each pixel to independent BT.709 Y/Cb/Cr
    // samples. A legacy H.264/HEVC 4:2:0 encoder uses copy_to_nv12 later.
    callback(nullptr, static_cast<int>(minirtc::I444Size(*planar_frame)),
             static_cast<int>(width), static_cast<int>(height),
             stream_id.c_str(), planar_frame);
    LogMacCaptureStartup(startup);
    return;
  }

  MiniRtcNativeVideoFrame native_frame{};
  native_frame.struct_size = sizeof(native_frame);
  native_frame.type = MiniRtcNativeVideoFrameCVPixelBuffer;
  native_frame.width = static_cast<uint32_t>(width);
  native_frame.height = static_cast<uint32_t>(height);
  native_frame.payload.cv_pixel_buffer = pixelBuffer;
  native_frame.owner = pixelBuffer;
  native_frame.retain = &RetainCapturedPixelBuffer;
  native_frame.release = &ReleaseCapturedPixelBuffer;
  native_frame.copy_to_nv12 = &CopyCapturedPixelBufferToNv12;
  callback(nullptr, static_cast<int>(logical_size), static_cast<int>(width),
           static_cast<int>(height), stream_id.c_str(), &native_frame);
  LogMacCaptureStartup(startup);
}

void ScreenCapturerSckImpl::StartOrReconfigureCapturer() {
  SckHelper *local_helper;
  uint64_t generation;
  uint64_t revision;
  SCShareableContent* cached = nil;
  {
    std::lock_guard lock(lock_);
    if (!capture_requested_ || recovery_pending_) return;
    if (configuration_in_flight_) { reconfigure_pending_ = true; return; }
    // Include content enumeration in the in-flight operation so screen-change
    // notifications cannot keep superseding a slow request while locked.
    configuration_in_flight_ = true;
    // Arm both clocks at the start of the attempt. They are re-armed when the
    // stream operation is actually issued, so a slow enumeration never eats
    // the stream-start budget. While enumeration is in flight the health
    // check's enumeration branch takes precedence over these clocks; should
    // an attempt die without issuing a stream operation or entering recovery,
    // the attempt-start first-frame clock remains the catch-all that restarts
    // the capture.
    configuration_started_ = Clock::now();
    capture_attempt_started_ = Clock::now();
    reconfigure_pending_ = false;
    local_helper = helper_;
    generation = ++configuration_generation_;
    revision = GetMacPrivacyCaptureState().revision;
    // The window/display topology does not change meaningfully within seconds,
    // and one in-process enumeration can cost multiple seconds of synchronous
    // LaunchServices round trips. Reuse the immutable SCShareableContent for
    // retries inside the validity window. The entry is keyed on the privacy
    // revision, so any cover change still forces a fresh enumeration, exactly
    // as the exclusion logic requires. Screen-parameter notifications clear
    // the entry explicitly in CaptureConfigurationChanged().
    if (cached_content_ && cached_content_revision_ == revision &&
        Clock::now() - cached_content_time_ <= std::chrono::seconds(15)) {
      cached = cached_content_;
    } else {
      // The configuration/first-frame health clocks must measure the stream
      // operation, not the enumeration: they are armed in
      // OnShareableContentCreated when the stream operation is issued. The
      // enumeration itself is bounded by its own watchdog in
      // CheckCaptureHealth and must never eat the stream-start budget.
      enumeration_started_ = Clock::now();
      enumeration_in_flight_ = true;
    }
  }
  if (!local_helper) {
    LOG_ERROR("Cannot reconfigure capturer: helper is null");
    return;
  }

  if (!CGPreflightScreenCaptureAccess()) {
    RecoverCapture(generation, "Screen recording permission not granted");
    return;
  }

  if (cached) {
    // Dispatch through the completion queue like a real enumeration callback
    // so ordering and the capturer-lock deferral pattern stay identical.
    [local_helper onShareableContentCreated:cached generation:generation revision:revision error:nil];
    return;
  }

  const auto enumeration_requested = Clock::now();
  auto handler = ^(SCShareableContent *content, NSError *error) {
    const auto enumeration_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now() - enumeration_requested).count();
    if (enumeration_ms >= 1000) {
      LOG_INFO("ScreenCaptureKit content enumeration took {} ms", enumeration_ms);
    }
    [local_helper onShareableContentCreated:content generation:generation revision:revision error:error];
  };
  [SCShareableContent getShareableContentExcludingDesktopWindows:NO
                                           onScreenWindowsOnly:NO
                                             completionHandler:handler];
}

@implementation SckHelper {
  // This lock is to prevent the capturer being destroyed while an instance
  // method is still running on another thread.
  std::mutex _capturer_lock;
  ScreenCapturerSckImpl *_capturer;
  dispatch_queue_t _completion_queue;
}

- (instancetype)initWithCapturer:(ScreenCapturerSckImpl *)capturer {
  self = [super init];
  if (self) {
    _capturer = capturer;
    dispatch_queue_attr_t completion_attr = dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);
    _completion_queue = dispatch_queue_create("Farlink.ScreenCaptureKit.Completions",
                                              completion_attr);
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(privacyCoversChanged:)
        name:@"CrossDeskPrivacyCoversChanged" object:nil];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(screenParametersChanged:)
        name:NSApplicationDidChangeScreenParametersNotification object:nil];
  }
  return self;
}

- (void)privacyCoversChanged:(NSNotification*)notification {
  // Cover publications always bump the privacy revision, which by itself
  // invalidates the revision-keyed shareable-content cache. Avoid the
  // stronger screen-parameters invalidation here: a cover toggle must not
  // cost another multi-second enumeration beyond the required one.
  std::lock_guard<std::mutex> lock(_capturer_lock);
  if (_capturer) _capturer->PrivacyCoversChanged();
}
- (void)scheduleHealthCheck:(uint64_t)session {
  // Use the completion queue rather than the UI queue: capture recovery must
  // also progress while the app is in the background or the screen is locked.
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC),
                 _completion_queue, ^{
    std::lock_guard<std::mutex> lock(self->_capturer_lock);
    if (self->_capturer && self->_capturer->CheckCaptureHealth(session))
      [self scheduleHealthCheck:session];
  });
}
- (void)screenParametersChanged:(NSNotification*)notification {
  // Defer until the mode switch has completed, then fetch fresh SCDisplay
  // geometry and update the stream's pixel dimensions and input bounds.
  dispatch_async(_completion_queue, ^{
    std::lock_guard<std::mutex> lock(self->_capturer_lock);
    if (self->_capturer) self->_capturer->CaptureConfigurationChanged();
  });
}
- (void)configurationFinished:(SCStream*)stream generation:(uint64_t)generation
                     revision:(uint64_t)revision complete:(BOOL)complete
                configuration:(SCStreamConfiguration*)configuration error:(NSError*)error {
  // SCK may call a completion inline (notably updateContentFilter when nothing
  // changed). The caller can still hold both _capturer_lock and the capturer's
  // state lock. Always defer before acquiring either lock, including errors.
  // The block retains this helper; releaseCapturer revokes queued callbacks
  // before the C++ capturer is destroyed.
  dispatch_async(_completion_queue, ^{
    std::lock_guard<std::mutex> lock(self->_capturer_lock);
    if (self->_capturer)
      self->_capturer->ConfigurationFinished(stream, generation, revision, complete,
                                             configuration, error);
  });
}
- (void)onShareableContentCreated:(SCShareableContent *)content generation:(uint64_t)generation
                       revision:(uint64_t)revision error:(NSError*)error {
  dispatch_async(_completion_queue, ^{
    std::lock_guard<std::mutex> lock(self->_capturer_lock);
    if (self->_capturer)
      self->_capturer->OnShareableContentCreated(content, generation, revision, error);
  });
}

- (void)stream:(SCStream *)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type {
  @autoreleasepool {
    if (type != SCStreamOutputTypeScreen || !CMSampleBufferIsValid(sampleBuffer)) return;
    CFArrayRef attachmentsArray = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, false);
    if (!attachmentsArray || CFArrayGetCount(attachmentsArray) == 0) {
      return;
    }

    CFDictionaryRef attachment =
        static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(attachmentsArray, 0));
    NSNumber* status = (__bridge NSNumber*)CFDictionaryGetValue(
        attachment, (__bridge CFStringRef)SCStreamFrameInfoStatus);
    if (!status) return;

    const NSInteger frame_status = status.integerValue;
    const bool suspended = frame_status == SCFrameStatusBlank ||
                           frame_status == SCFrameStatusSuspended ||
                           frame_status == SCFrameStatusStopped;
    const bool idle = frame_status == SCFrameStatusIdle;
    if (!suspended && !idle && frame_status != SCFrameStatusComplete &&
        frame_status != SCFrameStatusStarted) return;

    std::lock_guard<std::mutex> lock(_capturer_lock);
    if (!_capturer) return;
    // Status-only samples cannot satisfy a first-frame or lock-transition
    // deadline. Only delivery of a valid new image clears that deadline.
    if (suspended || idle) {
      _capturer->CapturePaused(stream, idle);
      return;
    }
    // The sample buffer owns its image for the duration of this callback.
    _capturer->OnNewCVPixelBuffer(stream, CMSampleBufferGetImageBuffer(sampleBuffer));
  }
}

- (void)releaseCapturer {
  [NSNotificationCenter.defaultCenter removeObserver:self];
  std::lock_guard<std::mutex> lock(_capturer_lock);
  _capturer = nullptr;
}

- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
  dispatch_async(_completion_queue, ^{
    std::lock_guard<std::mutex> lock(self->_capturer_lock);
    if (self->_capturer) self->_capturer->CaptureStopped(stream, error);
  });
}

@end

std::unique_ptr<MacSessionCapture> ScreenCapturerSck::CreateScreenCapturerSck() {
  return std::make_unique<ScreenCapturerSckImpl>();
}

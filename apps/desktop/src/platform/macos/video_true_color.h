// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <atomic>
#include <cstring>
#include <initializer_list>

#include "hevc_sps_chroma.h"

namespace crossdesk {

inline int MacTrueColorBitDepth(OSType format) {
  switch (format) {
    case kCVPixelFormatType_444YpCbCr8BiPlanarFullRange:
    case kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange:
      return 8;
    case kCVPixelFormatType_444YpCbCr10BiPlanarFullRange:
    case kCVPixelFormatType_444YpCbCr10BiPlanarVideoRange:
      return 10;
    default:
      return 0;
  }
}

inline bool MacPixelBufferHdr(CVPixelBufferRef buffer) {
  const auto transfer = CVBufferCopyAttachment(buffer, kCVImageBufferTransferFunctionKey, nullptr);
  if (!transfer) return false;
  const bool hdr = CFEqual(transfer, kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ) ||
                   CFEqual(transfer, kCVImageBufferTransferFunction_ITU_R_2100_HLG);
  CFRelease(transfer);
  return hdr;
}

inline bool MacTrueColorEncoderAvailable() {
#if defined(__arm64__) || defined(__aarch64__)
  static const bool supported = [] {
    if (!__builtin_available(macOS 14.0, *)) return false;
    const void* key = kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder;
    const void* value = kCFBooleanTrue;
    const auto encoder = CFDictionaryCreate(nullptr, &key, &value, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    std::atomic_bool encoded444{false};
    const auto observe = [](void* context, void*, OSStatus status, VTEncodeInfoFlags,
                            CMSampleBufferRef sample) {
      if (status != noErr || !sample) return;
      const auto format = CMSampleBufferGetFormatDescription(sample);
      const uint8_t* sps = nullptr;
      size_t bytes = 0;
      if (!format || CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
              format, 1, &sps, &bytes, nullptr, nullptr) != noErr) return;
      const auto parsed = minirtc::ParseHevcSpsChroma(sps, bytes);
      static_cast<std::atomic_bool*>(context)->store(parsed && parsed->chroma_format_idc == 3);
    };
    VTCompressionSessionRef session = nullptr;
    const auto status = VTCompressionSessionCreate(nullptr, 320, 192, kCMVideoCodecType_HEVC,
        encoder, nullptr, nullptr, observe, &encoded444, &session);
    CFRelease(encoder);
    if (status != noErr || !session) return false;
    // The production encoder also permits an unset profile when the system
    // rejects the requested profile string. Inspect the emitted SPS either way.
    VTSessionSetProperty(session, kVTCompressionPropertyKey_ProfileLevel, CFSTR("HEVC_Main44410_AutoLevel"));
    VTSessionSetProperty(session, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    CVPixelBufferRef frame = nullptr;
    if (VTCompressionSessionPrepareToEncodeFrames(session) == noErr &&
        CVPixelBufferCreate(nullptr, 320, 192, kCVPixelFormatType_444YpCbCr10BiPlanarFullRange,
                            nullptr, &frame) == kCVReturnSuccess) {
      if (CVPixelBufferLockBaseAddress(frame, 0) == kCVReturnSuccess) {
        for (size_t i = 0; i < CVPixelBufferGetPlaneCount(frame); ++i)
          std::memset(CVPixelBufferGetBaseAddressOfPlane(frame, i), 0,
              CVPixelBufferGetBytesPerRowOfPlane(frame, i) * CVPixelBufferGetHeightOfPlane(frame, i));
        CVPixelBufferUnlockBaseAddress(frame, 0);
        if (VTCompressionSessionEncodeFrame(session, frame, kCMTimeZero, CMTimeMake(1, 30),
                nullptr, nullptr, nullptr) == noErr)
          VTCompressionSessionCompleteFrames(session, kCMTimeInvalid);
      }
      CFRelease(frame);
    }
    VTCompressionSessionInvalidate(session);
    CFRelease(session);
    return encoded444.load();
  }();
  return supported;
#else
  return false;
#endif
}

// Flutter accepts BGRA, not the decoder's native two-plane 4:4:4 formats.
// Convert without a 4:2:0 intermediate; keep the standard NV12 path untouched.
class MacTrueColorTexture {
 public:
  MacTrueColorTexture() = default;
  MacTrueColorTexture(const MacTrueColorTexture&) = delete;
  MacTrueColorTexture& operator=(const MacTrueColorTexture&) = delete;
  ~MacTrueColorTexture() {
    if (pool_) CFRelease(pool_);
    if (transfer_) CFRelease(transfer_);
  }

  CVPixelBufferRef Allocate(size_t w, size_t h) {
    if (!pool_ || width_ != w || height_ != h) {
      if (pool_) CFRelease(pool_);
      pool_ = nullptr;
      if (!CreatePool(w, h)) return nullptr;
      width_ = w;
      height_ = h;
    }
    CVPixelBufferRef output = nullptr;
    if (CVPixelBufferPoolCreatePixelBuffer(nullptr, pool_, &output) != kCVReturnSuccess) return nullptr;
    return output;
  }

  bool Transfer(CVPixelBufferRef source, CVPixelBufferRef output) {
    if (!transfer_ && VTPixelTransferSessionCreate(nullptr, &transfer_) != noErr) return false;
    return VTPixelTransferSessionTransferImage(transfer_, source, output) == noErr;
  }

  CVPixelBufferRef Convert(CVPixelBufferRef source) {
    auto output = Allocate(CVPixelBufferGetWidth(source), CVPixelBufferGetHeight(source));
    if (!output) return nullptr;
    if (Transfer(source, output)) return output;
    CFRelease(output);
    return nullptr;
  }

  static bool PlaybackAvailable() {
    static const bool supported = [] {
      if (!VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC)) return false;
      MacTrueColorTexture texture;
      for (const auto format : {kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange,
                                kCVPixelFormatType_444YpCbCr10BiPlanarFullRange}) {
        CVPixelBufferRef source = nullptr;
        if (CVPixelBufferCreate(nullptr, 64, 64, format, SurfaceAttributes(),
                                &source) != kCVReturnSuccess) return false;
        auto output = texture.Convert(source);
        CFRelease(source);
        if (!output) return false;
        CFRelease(output);
      }
      return true;
    }();
    return supported;
  }

 private:
  static CFDictionaryRef SurfaceAttributes() {
    static const auto attributes = [] {
      const auto properties = CFDictionaryCreate(nullptr, nullptr, nullptr, 0,
          &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
      const void* key = kCVPixelBufferIOSurfacePropertiesKey;
      const void* value = properties;
      const auto attributes = CFDictionaryCreate(nullptr, &key, &value, 1,
          &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
      CFRelease(properties);
      return attributes;
    }();
    return attributes;
  }

  bool CreatePool(size_t width, size_t height) {
    const int w = static_cast<int>(width), h = static_cast<int>(height);
    const int format = kCVPixelFormatType_32BGRA;
    const auto size_x = CFNumberCreate(nullptr, kCFNumberIntType, &w);
    const auto size_y = CFNumberCreate(nullptr, kCFNumberIntType, &h);
    const auto pixel_format = CFNumberCreate(nullptr, kCFNumberIntType, &format);
    const void* keys[] = {kCVPixelBufferWidthKey, kCVPixelBufferHeightKey,
        kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferIOSurfacePropertiesKey,
        kCVPixelBufferMetalCompatibilityKey};
    const void* values[] = {size_x, size_y, pixel_format,
        CFDictionaryGetValue(SurfaceAttributes(), kCVPixelBufferIOSurfacePropertiesKey),
        kCFBooleanTrue};
    const auto attributes = CFDictionaryCreate(nullptr, keys, values, 5,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const auto result = CVPixelBufferPoolCreate(nullptr, nullptr, attributes, &pool_);
    CFRelease(attributes);
    CFRelease(size_x);
    CFRelease(size_y);
    CFRelease(pixel_format);
    return result == kCVReturnSuccess;
  }

  VTPixelTransferSessionRef transfer_ = nullptr;
  CVPixelBufferPoolRef pool_ = nullptr;
  size_t width_ = 0, height_ = 0;
};

}  // namespace crossdesk

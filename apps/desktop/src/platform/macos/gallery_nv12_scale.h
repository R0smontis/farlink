#pragma once

#include <CoreVideo/CoreVideo.h>
#include <libyuv/scale.h>

#include <climits>
#include <cstdint>

namespace crossdesk {

enum class MacGalleryScale { scaled, needs_copy, invalid };

// dst is packed NV12 storage for dw x dh. No CV plane pointer escapes this call.
inline MacGalleryScale ScaleMacGalleryNv12(CVPixelBufferRef buffer, int w, int h,
                                           uint8_t* dst, int dw, int dh) {
  if (!buffer || !dst || w <= 0 || h <= 0 || dw <= 0 || dh <= 0 || dw > w || dh > h ||
      ((w | h | dw | dh) & 1) || CVPixelBufferGetWidth(buffer) != static_cast<size_t>(w) ||
      CVPixelBufferGetHeight(buffer) != static_cast<size_t>(h)) {
    return MacGalleryScale::invalid;
  }
  // MiniRTC's CopyPixelBufferToNv12 calls SdrColor::Normalize after packing.
  // 420f and BT.709 are NOT byte copies; normalization must precede filtering.
  if (CVPixelBufferGetPixelFormatType(buffer) != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) {
    return MacGalleryScale::needs_copy;
  }
  CFTypeRef matrix = CVBufferCopyAttachment(buffer, kCVImageBufferYCbCrMatrixKey, nullptr);
  if (matrix) {
    const bool bt709 = CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2);
    CFRelease(matrix);
    if (bt709) return MacGalleryScale::needs_copy;
  }
  if (!CVPixelBufferIsPlanar(buffer) || CVPixelBufferGetPlaneCount(buffer) != 2 ||
      CVPixelBufferGetWidthOfPlane(buffer, 0) < static_cast<size_t>(w) ||
      CVPixelBufferGetHeightOfPlane(buffer, 0) < static_cast<size_t>(h) ||
      CVPixelBufferGetWidthOfPlane(buffer, 1) < static_cast<size_t>(w / 2) ||
      CVPixelBufferGetHeightOfPlane(buffer, 1) < static_cast<size_t>(h / 2)) {
    return MacGalleryScale::invalid;
  }
  if (CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
    return MacGalleryScale::needs_copy;
  }
  struct Unlock {
    CVPixelBufferRef buffer;
    ~Unlock() { CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly); }
  } const unlock{buffer};
  const auto* y = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer, 0));
  const auto* uv = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer, 1));
  const auto ys = CVPixelBufferGetBytesPerRowOfPlane(buffer, 0);
  const auto uvs = CVPixelBufferGetBytesPerRowOfPlane(buffer, 1);
  if (!y || !uv || ys < static_cast<size_t>(w) || uvs < static_cast<size_t>(w) ||
      ys > INT_MAX || uvs > INT_MAX) return MacGalleryScale::invalid;
  return libyuv::NV12Scale(y, static_cast<int>(ys), uv, static_cast<int>(uvs), w, h,
                           dst, dw, dst + static_cast<size_t>(dw) * dh, dw,
                           dw, dh, libyuv::kFilterBilinear) == 0
             ? MacGalleryScale::scaled : MacGalleryScale::invalid;
}

}  // namespace crossdesk

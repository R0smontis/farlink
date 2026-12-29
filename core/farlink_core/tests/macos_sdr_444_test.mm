// SPDX-License-Identifier: GPL-3.0-only
#include "macos_sdr_444.h"

#import <Metal/Metal.h>
#include <cassert>
#include <cstdio>

using crossdesk::core_detail::SubmitSdr444Metal;

int main() {
  @autoreleasepool {
    if (!MTLCreateSystemDefaultDevice()) {
      std::puts("No Metal device; the pixel-transfer fallback remains available");
      return 0;
    }
    crossdesk::core_detail::PrepareSdr444Metal();
    const auto attrs = (__bridge CFDictionaryRef)@{
        (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{},
        (__bridge NSString*)kCVPixelBufferMetalCompatibilityKey : @YES};
    auto make = [&](OSType format) {
      CVPixelBufferRef pixel = nullptr;
      assert(CVPixelBufferCreate(nullptr, 130, 66, format, attrs, &pixel) == kCVReturnSuccess);
      return pixel;
    };
    auto source = make(kCVPixelFormatType_444YpCbCr8BiPlanarFullRange);
    auto target = make(kCVPixelFormatType_32BGRA);
    auto done = dispatch_semaphore_create(0);
    auto complete = [target, done](bool success) {
      assert(success);
      assert(CVPixelBufferLockBaseAddress(target, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess);
      for (int row = 0; row < 66; ++row) {
        const auto* data = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(target)) +
                          row * CVPixelBufferGetBytesPerRow(target);
        for (int col = 0; col < 130; ++col) {
          const auto* px = data + col * 4;
          const bool blue = (row + col) & 1;
          assert(px[blue ? 0 : 2] >= 252 && px[blue ? 2 : 0] <= 2 && px[1] <= 2 && px[3] == 255);
        }
      }
      CVPixelBufferUnlockBaseAddress(target, kCVPixelBufferLock_ReadOnly);
      dispatch_semaphore_signal(done);
    };
    // Unsupported matrices and ranges must stay on the existing path.
    CVBufferSetAttachment(source, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_601_4,
                          kCVAttachmentMode_ShouldPropagate);
    assert(!SubmitSdr444Metal(source, target, complete));
    auto limited = make(kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange);
    CVBufferSetAttachment(limited, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2,
                          kCVAttachmentMode_ShouldPropagate);
    assert(!SubmitSdr444Metal(limited, target, complete));
    CFRelease(limited);
    CVBufferSetAttachment(source, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2,
                          kCVAttachmentMode_ShouldPropagate);
    assert(CVPixelBufferLockBaseAddress(source, 0) == kCVReturnSuccess);
    for (int row = 0; row < 66; ++row) {
      auto plane = [&](size_t n) {
        return static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(source, n)) +
               row * CVPixelBufferGetBytesPerRowOfPlane(source, n);
      };
      auto* y = plane(0);
      auto* uv = plane(1);
      for (int col = 0; col < 130; ++col) {
        const bool blue = (row + col) & 1;
        y[col] = blue ? 18 : 54;
        uv[2 * col] = blue ? 255 : 99;
        uv[2 * col + 1] = blue ? 116 : 255;
      }
    }
    CVPixelBufferUnlockBaseAddress(source, 0);
    const auto deadline = CFAbsoluteTimeGetCurrent() + 5;
    while (!SubmitSdr444Metal(source, target, complete)) {
      assert(CFAbsoluteTimeGetCurrent() < deadline);
      [NSThread sleepForTimeInterval:0.01];
    }
    // The decoder and caller can both relinquish their surfaces immediately.
    CFRelease(source);
    CFRelease(target);
    assert(dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)) == 0);
    std::puts("PASS: Metal 4:4:4 checkerboard, color matrix guard and surface lifetime");
  }
}

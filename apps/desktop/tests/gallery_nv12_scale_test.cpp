#undef NDEBUG
#include "platform/macos/gallery_nv12_scale.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>
#include "sdr_color.h"
#include <cassert>

using crossdesk::MacGalleryScale;
using crossdesk::ScaleMacGalleryNv12;

// Mirror the decoder's private CopyPixelBufferToNv12 row copies and call its
// real Normalize. Time only thumbnail NV12 production, not RGB or display.
static void benchmark(bool full, bool bt709) {
  constexpr int w = 1920, h = 1080, dw = 320, dh = 180, n = 120;
  CVPixelBufferRef b = nullptr;
  auto format = full ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                     : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
  assert(CVPixelBufferCreate(nullptr,w,h,format,nullptr,&b) == kCVReturnSuccess);
  CVBufferSetAttachment(b,kCVImageBufferYCbCrMatrixKey,bt709 ?
      kCVImageBufferYCbCrMatrix_ITU_R_709_2 : kCVImageBufferYCbCrMatrix_ITU_R_601_4,
      kCVAttachmentMode_ShouldPropagate);
  assert(CVPixelBufferLockBaseAddress(b,0) == kCVReturnSuccess);
  for (int p=0;p<2;++p) {
    auto* base = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(b,p));
    auto stride = CVPixelBufferGetBytesPerRowOfPlane(b,p);
    for (int r=0;r<(h>>p);++r) for (int x=0;x<w;++x)
      base[r*stride+x] = static_cast<uint8_t>(37*x+13*r+(x*r>>5));
  }
  CVPixelBufferUnlockBaseAddress(b,0);
  std::vector<uint8_t> packed(w*h*3/2), old(dw*dh*3/2), fresh(old.size());
  auto baseline = [&](uint8_t* out) {
    assert(CVPixelBufferLockBaseAddress(b,kCVPixelBufferLock_ReadOnly)==0);
    for (int p=0;p<2;++p) {
      auto* base = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(b,p));
      auto stride = CVPixelBufferGetBytesPerRowOfPlane(b,p);
      for (int r=0;r<(h>>p);++r)
        std::memcpy(packed.data()+p*w*h+r*w,base+r*stride,w);
    }
    CVPixelBufferUnlockBaseAddress(b,kCVPixelBufferLock_ReadOnly);
    auto matrix = CVBufferCopyAttachment(b,kCVImageBufferYCbCrMatrixKey,nullptr);
    minirtc::SdrColor color{CVPixelBufferGetPixelFormatType(b)==kCVPixelFormatType_420YpCbCr8BiPlanarFullRange,
                            matrix && CFEqual(matrix,kCVImageBufferYCbCrMatrix_ITU_R_709_2)};
    if (matrix) CFRelease(matrix);
    color.Normalize(packed.data(),w,h);
    assert(libyuv::NV12Scale(packed.data(),w,packed.data()+w*h,w,w,h,out,dw,
        out+dw*dh,dw,dw,dh,libyuv::kFilterBilinear)==0);
  };
  std::array<std::array<double,n>,2> times{};
  for (int i=0;i<n+12;++i) for (int k=0;k<2;++k) {
    int path=(k+i)%2;
    auto start=std::chrono::steady_clock::now();
    if (!path) baseline(old.data());
    else {
      auto result=ScaleMacGalleryNv12(b,w,h,fresh.data(),dw,dh);
      assert(result==((full||bt709)?MacGalleryScale::needs_copy:MacGalleryScale::scaled));
      if (result==MacGalleryScale::needs_copy) baseline(fresh.data());
    }
    auto end=std::chrono::steady_clock::now();
    if (i>=12) times[path][i-12]=std::chrono::duration<double,std::micro>(end-start).count();
  }
  assert(old==fresh);
  for (int path=0;path<2;++path) {
    auto& t=times[path]; std::sort(t.begin(),t.end());
    std::printf("1080p->320x180 full=%d 709=%d %s p50/p95 %.1f/%.1f us\n",
        full,bt709,path?"dispatch":"copy",t[59],t[113]);
  }
  CVPixelBufferRelease(b);
}

int main() {
  constexpr int w = 18, h = 10, dw = 8, dh = 4;
  std::array<uint8_t, 32 * h> y;
  std::array<uint8_t, 48 * h / 2> uv;
  y.fill(0xff);
  uv.fill(0xff);
  std::array<uint8_t, w * h * 3 / 2> packed;
  for (int row = 0; row < h; ++row) {
    for (int x = 0; x < w; ++x) {
      packed[row * w + x] = y[row * 32 + x] = 16 + row * 10 + x;
      if (row < h / 2) {
        packed[w * h + row * w + x] = uv[row * 48 + x] = (x % 2 ? 160 : 40) + row + x;
      }
    }
  }
  std::array<uint8_t, dw * dh * 3 / 2> expected{}, dst{};
  assert(libyuv::NV12Scale(packed.data(), w, packed.data() + w * h, w, w, h,
                           expected.data(), dw, expected.data() + dw * dh, dw,
                           dw, dh, libyuv::kFilterBilinear) == 0);
  for (OSType format : {kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                        kCVPixelFormatType_420YpCbCr8BiPlanarFullRange}) {
    void* planes[] = {y.data(), uv.data()};
    size_t widths[] = {w, w / 2}, heights[] = {h, h / 2}, strides[] = {32, 48};
    CVPixelBufferRef buffer = nullptr;
    assert(CVPixelBufferCreateWithPlanarBytes(nullptr, w, h, format, nullptr, 0, 2, planes,
               widths, heights, strides, nullptr, nullptr, nullptr, &buffer) == kCVReturnSuccess);
    if (format == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) {
      for (int tagged = 0; tagged <= 1; ++tagged) {
        if (tagged) CVBufferSetAttachment(buffer, kCVImageBufferYCbCrMatrixKey,
            kCVImageBufferYCbCrMatrix_ITU_R_601_4, kCVAttachmentMode_ShouldPropagate);
        dst.fill(0);
        assert(ScaleMacGalleryNv12(buffer, w, h, dst.data(), dw, dh) == MacGalleryScale::scaled);
        assert(dst == expected);
      }
      CVBufferSetAttachment(buffer, kCVImageBufferYCbCrMatrixKey,
          kCVImageBufferYCbCrMatrix_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    }
    dst.fill(0xff);
    assert(ScaleMacGalleryNv12(buffer, w, h, dst.data(), dw, dh) == MacGalleryScale::needs_copy);
    assert(ScaleMacGalleryNv12(buffer, w - 2, h, dst.data(), dw, dh) == MacGalleryScale::invalid);
    assert(ScaleMacGalleryNv12(buffer, w, h, dst.data(), dw, 1) == MacGalleryScale::invalid);
    assert(std::all_of(dst.begin(), dst.end(), [](uint8_t v) { return v == 0xff; }));
    CVPixelBufferRelease(buffer);
  }
  CVPixelBufferRef chroma444 = nullptr;
  assert(CVPixelBufferCreate(nullptr, w, h, kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange,
                             nullptr, &chroma444) == kCVReturnSuccess);
  dst.fill(0xa7);
  assert(ScaleMacGalleryNv12(chroma444, w, h, dst.data(), dw, dh) == MacGalleryScale::needs_copy);
  assert(ScaleMacGalleryNv12(nullptr, w, h, dst.data(), dw, dh) == MacGalleryScale::invalid);
  assert(ScaleMacGalleryNv12(chroma444, w, h, nullptr, dw, dh) == MacGalleryScale::invalid);
  assert(ScaleMacGalleryNv12(chroma444, w, h, dst.data(), w+2, dh) == MacGalleryScale::invalid);
  assert(std::all_of(dst.begin(), dst.end(), [](uint8_t v) { return v == 0xa7; }));
  CVPixelBufferRelease(chroma444);
  for (bool full : {false,true}) for (bool bt709 : {false,true}) benchmark(full,bt709);
}

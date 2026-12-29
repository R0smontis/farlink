// SPDX-License-Identifier: GPL-3.0-only
#include "macos_sdr_444.h"

#import <Metal/Metal.h>
#include <atomic>
#include <memory>

namespace crossdesk::core_detail {
namespace {

// NVENC produces one full-range BT.709 chroma pair per pixel. Sample
// the two IOSurface planes directly, without a 4:2:0 or CPU staging pass.
constexpr const char* kSource = R"metal(
#include <metal_stdlib>
using namespace metal;
kernel void sdr444(texture2d<float, access::read> y [[texture(0)]],
                   texture2d<float, access::read> uv [[texture(1)]],
                   texture2d<float, access::write> bgra [[texture(2)]],
                   uint2 p [[thread_position_in_grid]]) {
  if (p.x >= bgra.get_width() || p.y >= bgra.get_height()) return;
  float luma = y.read(p).r;
  float2 cbcr = uv.read(p).rg - 128.0f / 255.0f;
  float3 rgb = luma + float3(1.5748f * cbcr.y,
                             -0.187324f * cbcr.x - 0.468124f * cbcr.y,
                             1.8556f * cbcr.x);
  bgra.write(float4(rgb, 1.0f), p);
}
)metal";

struct Plane {
  CVMetalTextureRef ref = nullptr;
  ~Plane() { if (ref) CFRelease(ref); }

  id<MTLTexture> Bind(CVMetalTextureCacheRef cache, CVPixelBufferRef image,
                      size_t plane, MTLPixelFormat format) {
    const size_t w = CVPixelBufferGetWidth(image), h = CVPixelBufferGetHeight(image);
    if (CVMetalTextureCacheCreateTextureFromImage(nullptr, cache, image, nullptr,
          format, w, h, plane, &ref) != kCVReturnSuccess || !ref) return nil;
    return CVMetalTextureGetTexture(ref);
  }
};

// CoreVideo textures must stay alive until GPU completion. Keeping the
// pixel buffers pinned also prevents either pool from recycling its surface.
struct Job {
  Job(CVPixelBufferRef input, CVPixelBufferRef output)
      : source(CVPixelBufferRetain(input)), destination(CVPixelBufferRetain(output)) {}
  ~Job() {
    CVPixelBufferRelease(source);
    CVPixelBufferRelease(destination);
  }
  CVPixelBufferRef source, destination;
  Plane y, uv, rgb;
};

struct Converter {
  id<MTLCommandQueue> queue;
  id<MTLComputePipelineState> pipeline;
  CVMetalTextureCacheRef cache = nullptr;
  std::atomic_bool ready{false};

  void Init() {
    @autoreleasepool {
      auto device = MTLCreateSystemDefaultDevice();
      if (!device) return;
      queue = [device newCommandQueue];
      if (!queue || CVMetalTextureCacheCreate(nullptr, nullptr, device, nullptr,
                                              &cache) != kCVReturnSuccess) return;
      auto library = [device newLibraryWithSource:[NSString stringWithUTF8String:kSource]
                                          options:nil error:nil];
      auto kernel = [library newFunctionWithName:@"sdr444"];
      if (!kernel) return;
      pipeline = [device newComputePipelineStateWithFunction:kernel error:nil];
      ready.store(pipeline != nil, std::memory_order_release);
    }
  }
  ~Converter() { if (cache) CFRelease(cache); }
};

Converter& SharedConverter() {
  static const auto converter = [] {
    auto state = std::make_shared<Converter>();
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
      state->Init();
    });
    return state;
  }();
  return *converter;
}

}  // namespace

void PrepareSdr444Metal() {
  (void)SharedConverter();
}

bool SubmitSdr444Metal(CVPixelBufferRef source, CVPixelBufferRef destination,
                       std::function<void(bool)> completion) {
  if (!source || !destination || !completion ||
      CVPixelBufferGetPixelFormatType(source) != kCVPixelFormatType_444YpCbCr8BiPlanarFullRange ||
      CVPixelBufferGetPixelFormatType(destination) != kCVPixelFormatType_32BGRA ||
      CVPixelBufferGetWidth(source) != CVPixelBufferGetWidth(destination) ||
      CVPixelBufferGetHeight(source) != CVPixelBufferGetHeight(destination) ||
      CVPixelBufferGetPlaneCount(source) != 2 || !CVPixelBufferGetIOSurface(source) ||
      !CVPixelBufferGetIOSurface(destination)) return false;
  const auto matrix = CVBufferCopyAttachment(source, kCVImageBufferYCbCrMatrixKey, nullptr);
  if (!matrix) return false;
  const bool bt709 = CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2);
  CFRelease(matrix);
  if (!bt709) return false;

  // Fall back to VideoToolbox if the first picture arrived before the pipeline.
  auto& converter = SharedConverter();
  if (!converter.ready.load(std::memory_order_acquire)) return false;
  @autoreleasepool {
    auto job = std::make_shared<Job>(source, destination);
    auto luma = job->y.Bind(converter.cache, source, 0, MTLPixelFormatR8Unorm);
    auto chroma = job->uv.Bind(converter.cache, source, 1, MTLPixelFormatRG8Unorm);
    auto out = job->rgb.Bind(converter.cache, destination, 0, MTLPixelFormatBGRA8Unorm);
    if (!luma || !chroma || !out) return false;
    auto command = [converter.queue commandBuffer];
    auto compute = [command computeCommandEncoder];
    if (!compute) return false;
    [compute setComputePipelineState:converter.pipeline];
    [compute setTexture:luma atIndex:0];
    [compute setTexture:chroma atIndex:1];
    [compute setTexture:out atIndex:2];
    [compute dispatchThreadgroups:MTLSizeMake((out.width + 31) / 32, (out.height + 7) / 8, 1)
            threadsPerThreadgroup:MTLSizeMake(32, 8, 1)];
    [compute endEncoding];
    [command addCompletedHandler:^(id<MTLCommandBuffer> finished) {
      (void)job;
      completion(finished.status == MTLCommandBufferStatusCompleted);
    }];
    [command commit];
    return true;
  }
}
}  // namespace crossdesk::core_detail

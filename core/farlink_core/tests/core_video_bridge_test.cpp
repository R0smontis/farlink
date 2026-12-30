// SPDX-License-Identifier: GPL-3.0-only
#include "core_video_bridge.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <thread>
#include <type_traits>

namespace {

using crossdesk::core_detail::CoreVideoBridge;
using SubmitResult = CoreVideoBridge::SubmitResult;
using ExpectedCallback = void (*)(void*, const char*, int32_t, int32_t,
                                  const uint8_t*, size_t, void*, uint64_t);
static_assert(FARLINK_CORE_ABI_VERSION == 2);
static_assert(std::is_same_v<FarlinkVideoFrameCallback, ExpectedCallback>);

void Check(bool ok, const char* reason) {
  if (ok) return;
  std::fprintf(stderr, "FAIL: %s\n", reason);
  std::exit(1);
}

struct Gate {
  void Enter() {
    std::unique_lock lock(mutex);
    inside = true;
    changed.notify_all();
    Check(changed.wait_for(lock, std::chrono::seconds(3), [&] { return leave; }),
          "release producer while it holds borrowed pixels");
  }
  void Wait() {
    std::unique_lock lock(mutex);
    Check(changed.wait_for(lock, std::chrono::seconds(3), [&] { return inside; }),
          "producer reached gated callback/readback");
  }
  void Open() {
    std::lock_guard lock(mutex);
    leave = true;
    changed.notify_all();
  }

  std::mutex mutex;
  std::condition_variable changed;
  bool inside = false;
  bool leave = false;
};

// Real strided CPU input contract: Y and UV have different pitches and
// separate allocations. copy_to_nv12 is also the shape of GPU readback.
struct NativeSource {
  std::array<uint8_t, 8 * 4> y{};
  std::array<uint8_t, 6 * 2> uv{};
  size_t copies = 0;
  const uint8_t* dest = nullptr;
  Gate* copy_gate = nullptr;
  bool fail = false;

  explicit NativeSource(uint8_t value) {
    y.fill(0xef);
    uv.fill(0xf1);
    for (size_t i = 0; i < 4; ++i)
      std::fill_n(y.data() + i * 8, 4, value);
    for (size_t i = 0; i < 2; ++i)
      std::fill_n(uv.data() + i * 6, 4, value + 1);
  }

  static int Copy(void* owner, uint8_t* out, size_t len) {
    auto& source = *static_cast<NativeSource*>(owner);
    ++source.copies;
    source.dest = out;
    if (source.copy_gate) source.copy_gate->Enter();
    if (len != 24) return -1;
    // Failure can partially write output; old snapshot must still be valid.
    if (source.fail) {
      out[0] = 0xf8;
      return -1;
    }
    for (size_t i = 0; i < 4; ++i)
      std::copy_n(source.y.data() + i * 8, 4, out + i * 4);
    for (size_t i = 0; i < 2; ++i)
      std::copy_n(source.uv.data() + i * 6, 4, out + 16 + i * 4);
    return 0;
  }

  MiniRtcNativeVideoFrame Descriptor(
      MiniRtcNativeVideoFrameType type = MiniRtcNativeVideoFrameCpuNv12) {
    MiniRtcNativeVideoFrame frame{};
    frame.struct_size = sizeof(frame);
    frame.type = type;
    frame.owner = this;
    frame.width = frame.height = 4;
    if (type == MiniRtcNativeVideoFrameCpuNv12)
      frame.payload.cpu_nv12 = {y.data(), uv.data(), 8, 6};
    frame.copy_to_nv12 = &Copy;
    return frame;
  }
};

using Callback = std::function<std::remove_pointer_t<ExpectedCallback>>;

void Dispatch(void* context, const char* id, int32_t w, int32_t h,
              const uint8_t* data, size_t size, void* native, uint64_t seq) {
  (*static_cast<Callback*>(context))(context, id, w, h, data, size, native, seq);
}

struct Harness {
  Callback callback;
  std::shared_ptr<std::mutex> callback_mutex = std::make_shared<std::mutex>();
  std::shared_ptr<FarlinkVideoFrameCallback> function =
      std::make_shared<FarlinkVideoFrameCallback>(&Dispatch);
  std::shared_ptr<void*> context = std::make_shared<void*>(&callback);
  CoreVideoBridge bridge{"default", callback_mutex, function, context};
};

bool PackedMatches(const uint8_t* pixels, size_t size, uint8_t value) {
  return pixels && size == 24 &&
         std::all_of(pixels, pixels + 16, [&](auto x) { return x == value; }) &&
         std::all_of(pixels + 16, pixels + 24, [&](auto x) { return x == value + 1; });
}

void CheckLatest(const Harness& test, uint8_t value) {
  int w = 0, h = 0;
  std::vector<uint8_t> latest;
  Check(test.bridge.CopyLatestNv12({}, &latest, &w, &h) && w == 4 && h == 4 &&
            PackedMatches(latest.data(), latest.size(), value),
        "snapshot values and dimensions");
}

void TestNativeDeliveryAndSnapshot() {
  Harness test;
  NativeSource cpu(50);
  unsigned seen = 0;
  uint64_t last_seq = 0;
  test.callback = [&](void*, const char* id, int32_t w, int32_t h,
                      const uint8_t* pixels, size_t size, void* native, uint64_t seq) {
    Check(std::string_view(id) == "default" && w == 4 && h == 4 &&
              pixels == cpu.dest && PackedMatches(pixels, size, 50) &&
              !native && seq == ++last_seq,
          "ABI callback receives packed readback pointer without extra staging");
    // Synchronous snapshot must see the published frame without deadlocking.
    CheckLatest(test, 50);
    ++seen;
  };
  Check(test.bridge.SubmitNativeFrame({}, cpu.Descriptor(), {}) ==
            SubmitResult::submitted && cpu.copies == 1 && seen == 1,
        "padded software decoder input accepted and materialized once");
  cpu.y.fill(0);
  cpu.uv.fill(0);
  CheckLatest(test, 50);

  NativeSource fail(77);
  fail.fail = true;
  Check(test.bridge.SubmitNativeFrame({}, fail.Descriptor(), {}) ==
            SubmitResult::dropped && fail.copies == 1 && seen == 1,
        "failed CPU readback does not trigger dispatcher retry");
  CheckLatest(test, 50);

#ifdef __APPLE__
  CVPixelBufferRef buffer = nullptr;
  Check(CVPixelBufferCreate(nullptr, 4, 4, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                            nullptr, &buffer) == kCVReturnSuccess, "create native NV12 input");
  Check(CVPixelBufferLockBaseAddress(buffer, 0) == kCVReturnSuccess, "lock native thumbnail source");
  for (size_t plane = 0; plane < 2; ++plane) {
    auto* data = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer, plane));
    const size_t stride = CVPixelBufferGetBytesPerRowOfPlane(buffer, plane);
    for (size_t row = 0; row < CVPixelBufferGetHeightOfPlane(buffer, plane); ++row)
      std::fill_n(data + row * stride, 4, 80 + plane);
  }
  CVPixelBufferUnlockBaseAddress(buffer, 0);
  MiniRtcNativeVideoFrame native{};
  native.type = MiniRtcNativeVideoFrameCVPixelBuffer;
  native.width = native.height = 4;
  native.payload.cv_pixel_buffer = buffer;
  test.callback = [&](void*, const char* id, int32_t w, int32_t h,
                      const uint8_t* pixels, size_t size, void* obj, uint64_t seq) {
    Check(std::string_view(id) == "apple" && w == 4 && h == 4 && !pixels &&
              size == 0 && obj == buffer && seq == 2,
          "Apple passes the original borrowed CVPixelBuffer through ABI 2");
    ++seen;
  };
  Check(test.bridge.SubmitNativeFrame("apple", native, {}) ==
            SubmitResult::submitted && seen == 2, "unchanged Apple native path");
  Check(std::string_view(test.bridge.MediaOutput().chroma) == "420", "observed native NV12");
  CVBufferSetAttachment(buffer, kCVImageBufferTransferFunctionKey,
      kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ, kCVAttachmentMode_ShouldPropagate);
  Check(test.bridge.SubmitNativeFrame("apple", native, {}) == SubmitResult::dropped &&
            test.bridge.MediaOutput().hdr_input && seen == 2, "HDR cannot reach an SDR texture");
  CFRelease(buffer);
  CheckLatest(test, 80);
  test.bridge.DiscardStream("apple");
  Check(!test.bridge.CopyLatestNv12({}, nullptr, nullptr, nullptr),
        "discard retires the hardware thumbnail with the texture");
  test.callback = [](void*, const char*, int32_t, int32_t, const uint8_t*, size_t, void*, uint64_t) {};
  NativeSource replacement(50);
  Check(test.bridge.SubmitNativeFrame({}, replacement.Descriptor(), {}) == SubmitResult::submitted,
        "software playback resumes after discarding the Apple stream");
#endif
  CheckLatest(test, 50);
  auto deferred = test.bridge.PinLatestNv12({});
  test.bridge.SetSelectedStream("selected");
  std::vector<uint8_t> pixels;
  int w = 0, h = 0;
  Check(deferred && deferred(&pixels, &w, &h) && w == 4 && h == 4 &&
            PackedMatches(pixels.data(), pixels.size(), 50),
        "pinned preview is immutable across stream replacement");
  Check(std::string_view(test.bridge.MediaOutput().chroma) == "unknown", "discard retired format");
  Check(!test.bridge.CopyLatestNv12({}, nullptr, nullptr, nullptr),
        "previous stream can't become the new stream snapshot");
}

void TestConcurrentCallbackLease() {
  Harness test;
  Gate callback_gate;
  NativeSource first(11), second(21);
  test.callback = [&](void*, const char*, int32_t, int32_t, const uint8_t* data,
                      size_t size, void*, uint64_t seq) {
    if (seq == 1) {
      callback_gate.Enter();
      Check(PackedMatches(data, size, 11),
            "callback buffer survives subsequent native/packed submissions");
    } else if (seq == 2) {
      Check(data != first.dest && PackedMatches(data, size, 21),
            "second native frame uses independent storage");
    } else {
      Check(PackedMatches(data, size, 31), "previously packed ABI path intact");
    }
  };
  std::thread worker([&] {
    Check(test.bridge.SubmitNativeFrame(
              "session", first.Descriptor(MiniRtcNativeVideoFrameD3D11Nv12), {}) ==
              SubmitResult::submitted, "submit borrowed native frame from worker");
  });
  callback_gate.Wait();
  Check(test.bridge.SubmitNativeFrame("session", second.Descriptor(), {}) ==
            SubmitResult::submitted, "producer is not held by another ABI callback");
  CheckLatest(test, 21);
  std::array<uint8_t, 24> packed{};
  std::fill_n(packed.data(), 16, 31);
  std::fill_n(packed.data() + 16, 8, 32);
  Check(test.bridge.SubmitCachedNv12("session", packed.data(), packed.size(),
                                    4, 4, {}) == SubmitResult::submitted,
        "accept cached packed frame");
  test.bridge.DiscardStream("session");
  Check(!test.bridge.CopyLatestNv12({}, nullptr, nullptr, nullptr),
        "latest snapshot cleared with callback still reading");
  callback_gate.Open();
  worker.join();
  Check(std::string_view(test.bridge.MediaOutput().chroma) == "unknown",
        "a late callback must not restore the retired stream's format");
}

void TestDiscardDuringReadback() {
  Harness test;
  Gate gate;
  NativeSource source(8);
  source.copy_gate = &gate;
  test.callback = [](void*, const char*, int32_t, int32_t, const uint8_t*, size_t,
                     void*, uint64_t) { Check(false, "discarded input not delivered"); };
  std::thread producer([&] {
    Check(test.bridge.SubmitNativeFrame({}, source.Descriptor(), {}) ==
              SubmitResult::dropped, "discarded in-flight readback not published");
  });
  gate.Wait();
  test.bridge.DiscardStream({});
  gate.Open();
  producer.join();
  Check(source.copies == 1 &&
            !test.bridge.CopyLatestNv12({}, nullptr, nullptr, nullptr),
        "native work cannot resurrect a discarded snapshot");
}

#ifdef _WIN32
void TestWindowsSharedBgra() {
  // WARP supplies a real, readable texture on headless Windows CI. The sink
  // models the engine's successful import and cross-adapter rejection.
  using Microsoft::WRL::ComPtr;
  ComPtr<ID3D11Device> device;
  Check(SUCCEEDED(D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)),
        "create headless D3D11 device");
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = desc.Height = 4;
  desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  std::array<uint32_t, 16> pixels{};
  pixels.fill(0xff112233);
  const D3D11_SUBRESOURCE_DATA data{pixels.data(), 4 * 4, 0};
  ComPtr<ID3D11Texture2D> texture;
  Check(SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)),
        "create BGRA source texture");

  struct Source : NativeSource {
    Source() : NativeSource(60) {}
    int refs = 1;
    int offers = 0;
    bool accept = true;
  } source;
  Harness test;
  auto sink = std::make_shared<FarlinkWindowsVideoSink>();
  sink->submit = [](void*, const char* id, const FarlinkD3D11Frame* gpu) -> int32_t {
    auto* owner = static_cast<Source*>(gpu->owner);
    ++owner->offers;
    Check(std::string_view(id) == "session" && gpu->shared_handle == owner &&
              gpu->width == 4 && gpu->height == 4 && !gpu->hdr10_texture,
          "offer the same borrowed handle and geometry to the Windows sink");
    return owner->accept;
  };
  test.bridge.SetWindowsSink(sink);
  int packed = 0;
  test.callback = [&](void*, const char*, int32_t, int32_t, const uint8_t* bytes,
                      size_t size, void*, uint64_t) {
    Check(size == sizeof(pixels) && std::memcmp(bytes, pixels.data(), size) == 0,
          "failed import publishes the original BGRA pixels");
    ++packed;
  };
  auto frame = source.Descriptor(MiniRtcNativeVideoFrameD3D11Bgra);
  frame.owner = &source;
  frame.retain = [](void* p) { ++static_cast<Source*>(p)->refs; };
  frame.release = [](void* p) { --static_cast<Source*>(p)->refs; };
  frame.copy_to_nv12 = [](void* p, uint8_t* dst, size_t len) {
    return NativeSource::Copy(static_cast<Source*>(p), dst, len);
  };
  // The stub sink uses the owner address as an opaque handle.
  auto& gpu = frame.payload.d3d11_bgra;
  gpu = {texture.Get(), device.Get(), &source, 0, nullptr};
  for (int bits : {0, 8, 10, 0}) {
    gpu.source_444_bits = static_cast<uint8_t>(bits);
    Check(test.bridge.SubmitNativeFrame("session", frame, {}) == SubmitResult::submitted,
          "publish both 4:2:0 and 4:4:4 over DXGI");
    const auto media = test.bridge.MediaOutput();
    Check(std::string_view(media.chroma) == (bits ? "444" : "420") &&
              media.decoded_bits == (bits ? bits : 8) &&
              std::string_view(media.texture) == "dxgi_bgra8" &&
              source.refs == 2 && !packed && !source.copies,
          "shared presentation retains one frame and performs no CPU readback");
  }
  Check(source.offers == 4, "all four source formats were offered");
  CheckLatest(test, 60);
  Check(source.copies == 1, "only the explicit snapshot reads the GPU frame");
  {
    auto pending = test.bridge.PinLatestNv12("session");
    test.bridge.DiscardStream("session");
    Check(pending && source.copies == 1 && source.refs == 2,
          "closing pins a slot without UI or ICE thread readback");
    std::vector<uint8_t> pixels;
    int w = 0, h = 0;
    std::thread worker([&] {
      Check(pending(&pixels, &w, &h), "deferred readback succeeds on cleanup queue");
    });
    worker.join();
    Check(source.copies == 2 && w == 4 && h == 4 &&
              PackedMatches(pixels.data(), pixels.size(), 60), "read pinned surface after discard");
  }
  Check(source.refs == 1, "cleanup releases the last decoder lease");
  source.accept = false;
  Check(test.bridge.SubmitNativeFrame("session", frame, {}) == SubmitResult::submitted &&
            packed == 1 && source.offers == 5 && source.refs == 1,
        "rejected import falls back and releases previous owner");
  const auto fallback = test.bridge.MediaOutput();
  Check(std::string_view(fallback.chroma) == "420" && fallback.decoded_bits == 8 &&
            std::string_view(fallback.texture) == "bgra8" && !fallback.hdr_input,
        "packed 4:2:0 fallback reports BGRA without DXGI or HDR");
  gpu.shared_handle = nullptr;
  Check(test.bridge.SubmitNativeFrame("session", frame, {}) == SubmitResult::submitted &&
            packed == 2 && source.offers == 5,
        "non-shareable BGRA is never offered to the sink");
  gpu.shared_handle = &source;
  source.accept = true;
  Check(test.bridge.SubmitNativeFrame("session", frame, {}) == SubmitResult::submitted &&
            source.refs == 2 && packed == 2,
        "return to DXGI after CPU fallback");
  test.bridge.DiscardStream("session");
  Check(source.refs == 1 && !test.bridge.CopyLatestNv12({}, nullptr, nullptr, nullptr),
        "discard releases the borrowed GPU frame");
}
#endif

void TestPlanarCheckerboard() {
  Harness test;
  constexpr int w = 8, h = 4;
  std::array<uint8_t, h * 20> y{}, u{}, v{};
  MiniRtcNativeVideoFrame frame{};
  frame.struct_size = sizeof(frame);
  frame.type = MiniRtcNativeVideoFrameCpuI444;
  frame.width = w;
  frame.height = h;
  auto& p = frame.payload.cpu_i444;
  p = {{y.data(), u.data(), v.data()}, {16, 18, 20}, 8, 0};
  int calls = 0;
  test.callback = [&](void*, const char*, int32_t width, int32_t height,
                      const uint8_t* data, size_t size, void* native, uint64_t) {
    Check(width == w && height == h, "checkerboard dimensions survive conversion");
    size_t pitch = w * 4;
#ifdef __APPLE__
    auto buffer = static_cast<CVPixelBufferRef>(native);
    Check(buffer && !data && !size && CVPixelBufferGetPixelFormatType(buffer) == kCVPixelFormatType_32BGRA &&
          CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess,
          "planar decode produces a native BGRA texture");
    data = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(buffer));
    pitch = CVPixelBufferGetBytesPerRow(buffer);
#else
    Check(!native && data && size == w * h * 4, "planar decode produces packed BGRA");
#endif
    for (int row = 0; row < h; ++row) {
      for (int x = 0; x < w; ++x) {
        const auto* pixel = data + row * pitch + x * 4;
        const bool blue = (row + x) & 1;
        Check(pixel[blue ? 0 : 2] >= 252 && pixel[blue ? 2 : 0] <= 2 &&
              pixel[1] <= 2 && pixel[3] == 255, "every pixel preserves its own chroma");
      }
    }
#ifdef __APPLE__
    CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
#endif
    ++calls;
  };
  for (int bits : {8, 10}) {
    p.bit_depth = static_cast<uint8_t>(bits);
    for (int row = 0; row < h; ++row) {
      for (int x = 0; x < w; ++x) {
        const bool blue = (row + x) & 1;
        const auto put = [&](uint8_t* plane, int stride, int sample) {
          auto* dst = plane + row * stride + x * (bits == 8 ? 1 : 2);
          if (bits == 10) {
            dst[0] = static_cast<uint8_t>(sample << 2);
            dst[1] = static_cast<uint8_t>(sample >> 6);
          } else dst[0] = static_cast<uint8_t>(sample);
        };
        put(y.data(), p.strides[0], blue ? 18 : 54);
        put(u.data(), p.strides[1], blue ? 255 : 99);
        put(v.data(), p.strides[2], blue ? 116 : 255);
      }
    }
    Check(test.bridge.SubmitNativeFrame("session", frame, {}) == SubmitResult::submitted,
          "I444 without an NV12 callback is valid");
    const auto report = test.bridge.MediaOutput();
    Check(std::string_view(report.chroma) == "444" && report.decoded_bits == bits &&
          std::string_view(report.texture) == "bgra8", "report planar input precision");
  }
  p.strides[1] = 7;
  Check(test.bridge.SubmitNativeFrame("session", frame, {}) == SubmitResult::failed && calls == 2,
        "truncated chroma stride must never be read or delivered");
}

#ifdef __APPLE__
void TestTrueColorTexture() {
  Harness test;
  bool delivered = false;
  test.callback = [&](void*, const char*, int32_t, int32_t, const uint8_t* pixels,
                      size_t size, void* image, uint64_t) {
    Check(!pixels && !size && image && CVPixelBufferGetPixelFormatType(
        static_cast<CVPixelBufferRef>(image)) == kCVPixelFormatType_32BGRA,
        "4:4:4 output reaches a Flutter-supported RGB texture");
    delivered = true;
  };
  const bool playback = crossdesk::MacTrueColorTexture::PlaybackAvailable();
  std::printf("HEVC 4:4:4 hardware encoder=%d, Flutter texture=%d\n",
              crossdesk::MacTrueColorEncoderAvailable(), playback);
  if (!playback) return;
  CVPixelBufferRef input = nullptr;
  Check(CVPixelBufferCreate(nullptr, 64, 64, kCVPixelFormatType_444YpCbCr10BiPlanarFullRange,
                            nullptr, &input) == kCVReturnSuccess, "create a real 10-bit 4:4:4 source");
  MiniRtcNativeVideoFrame frame{};
  frame.type = MiniRtcNativeVideoFrameCVPixelBuffer;
  frame.width = frame.height = 64;
  frame.payload.cv_pixel_buffer = input;
  Check(test.bridge.SubmitNativeFrame("apple", frame, {}) == SubmitResult::submitted && delivered,
        "deliver the converted image");
  CFRelease(input);
  int width = 0, height = 0;
  std::vector<uint8_t> preview;
  Check(test.bridge.CopyLatestNv12({}, &preview, &width, &height) && width == 64 &&
            height == 64 && preview.size() == 64 * 64 * 3 / 2,
        "true-color texture can be saved as a packed screenshot after delivery");
  const auto report = test.bridge.MediaOutput();
  Check(std::string_view(report.chroma) == "444" && report.decoded_bits == 10 &&
        std::string_view(report.texture) == "bgra8" && !report.hdr_input,
        "report decoder precision separately from the SDR output texture");
  test.bridge.SetHdrOutputEnabled(true);
  minirtc::I444FramePool capture;
  std::vector<uint32_t> pq(64 * 64, 769u | (512u << 10) | (512u << 20));
  const auto* source = capture.UnpackPq(reinterpret_cast<const uint8_t*>(pq.data()), 64 * 4, 64, 64);
  delivered = false;
  test.callback = [&](void*, const char*, int32_t, int32_t, const uint8_t*, size_t, void* image, uint64_t) {
    auto buffer = static_cast<CVPixelBufferRef>(image);
    Check(buffer && CVPixelBufferGetIOSurface(buffer) && crossdesk::MacPixelBufferHdr(buffer) &&
          CVPixelBufferGetPixelFormatType(buffer) == kCVPixelFormatType_444YpCbCr10BiPlanarFullRange,
          "PQ frame lost its transfer function or chroma");
    CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
    const auto code = *static_cast<uint16_t*>(CVPixelBufferGetBaseAddressOfPlane(buffer, 0));
    CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
    Check(code == (769 << 6), "10-bit code shifted or clipped before EDR presentation");
    delivered = true;
  };
  Check(source && test.bridge.SubmitNativeFrame("apple", *source, {}) == SubmitResult::submitted &&
        delivered && test.bridge.MediaOutput().hdr_input, "deliver genuine PQ video");
}
#endif

}  // namespace

int main() {
  TestNativeDeliveryAndSnapshot();
  TestPlanarCheckerboard();
#ifdef _WIN32
  TestWindowsSharedBgra();
#endif
#ifdef __APPLE__
  TestTrueColorTexture();
#endif
  TestConcurrentCallbackLease();
  TestDiscardDuringReadback();
  std::puts("core_video_bridge_test passed");
}

#include "farlink_remote_frame.h"

#include <cstdio>
#include <cstdlib>
#include <limits>

#ifdef _WIN32
#include "farlink_remote_frame_win.h"
#endif

namespace {
using namespace farlink::windows_runner;

void Check(bool ok, const char* message) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
  }
}

void CheckSize() {
  const auto check = [](uint32_t width, uint32_t height, int64_t max_width,
                        int64_t max_height, uint32_t w, uint32_t h) {
    const auto size = FitRemoteFrame(width, height, max_width, max_height);
    Check(size.width == w && size.height == h, "aspect fit");
  };
  check(1920, 1080, 800, 800, 800, 450);
  check(1080, 1920, 800, 800, 450, 800);
  check(1920, 1080, 4096, 720, 1280, 720);
  check(640, 480, 1024, 768, 640, 480);
  check(16384, 2, 1, 1, 1, 1);
  check(2, 16384, 1, 1, 1, 1);
  check(320, 180, 99, 100, 99, 56);
  const auto large = std::numeric_limits<int64_t>::max();
  check(3840, 2160, large, large, 3840, 2160);
  check(0, 2, 10, 10, 0, 0);
  check(16385, 2, 10, 10, 0, 0);
  check(2, 2, -1, 2, 0, 0);
  check(2, 2, 2, 0, 0, 0);
}

void CheckRequests() {
  RemoteFrameRequests old;
  Check(old.Begin() && !old.Begin(), "bounded concurrent requests");
  old.Finish([](bool valid) { Check(valid, "active registration"); });
  Check(old.Begin(), "request slot released");
  old.Invalidate();
  Check(!old.IsRegistered(), "queued work sees unregistration");
  RemoteFrameRequests replacement;
  Check(replacement.Begin(), "replacement can capture immediately");
  old.Finish([](bool valid) { Check(!valid, "discard stale reply"); });
  Check(!old.Begin(), "invalidated registration stays closed");
  replacement.Finish([](bool valid) { Check(valid, "independent replacement"); });
}

#ifdef _WIN32
void CheckSurfaceLease() {
  int refs = 1;
  VideoSurface decoder;
  decoder.lease = {&refs, [](void* p) { --*static_cast<int*>(p); }};
  decoder.retain = [](void* p) { ++*static_cast<int*>(p); };
  decoder.handle = &refs;
  auto latest = decoder.Pin();
  decoder = {};
  auto capture = latest.Pin();
  latest = {};
  Check(refs == 1 && capture.handle == &refs, "capture pins reused decoder slot");
  capture = {};
  Check(refs == 0, "decoder slot released");

  VideoSurface uploaded;
  uploaded.upload = std::make_shared<DxgiSurface::Upload>();
  std::weak_ptr<DxgiSurface::Upload> slot = uploaded.upload;
  capture = uploaded.Pin();
  uploaded = {};
  Check(!slot.expired(), "capture pins uploaded slot");
  capture = {};
  Check(slot.expired(), "uploaded slot released");
}

void CheckJpeg() {
  using Microsoft::WRL::ComPtr;
  ComPtr<IWICImagingFactory> factory;
  Check(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                   CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))), "WIC");
  Check(remote_jpeg::Encode(factory.Get(), nullptr, {1, 1}).empty(), "missing bitmap");
  for (bool bgra : {false, true}) {
    // Solid red, with padding to model GPU row pitch.
    constexpr UINT pitch = 144;
    BYTE pixels[16 * pitch]{};
    for (UINT y = 0; y < 16; ++y) {
      for (UINT x = 0; x < 32; ++x) {
        auto* pixel = pixels + y * pitch + x * 4;
        pixel[bgra ? 2 : 0] = pixel[3] = 255;
      }
    }
    ComPtr<IWICBitmap> bitmap;
    Check(SUCCEEDED(factory->CreateBitmapFromMemory(
        32, 16, bgra ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat32bppRGBA,
        pitch, sizeof(pixels), pixels, &bitmap)), "synthetic bitmap");
    for (int limit : {1, 16, 64}) {
      const auto size = FitRemoteFrame(32, 16, limit, limit);
      auto bytes = remote_jpeg::Encode(factory.Get(), bitmap.Get(), size);
      Check(bytes.size() > 2 && bytes[0] == 0xff && bytes[1] == 0xd8, "JPEG header");
      ComPtr<IWICStream> stream;
      ComPtr<IWICBitmapDecoder> decoder;
      ComPtr<IWICBitmapFrameDecode> frame;
      UINT w = 0, h = 0;
      Check(SUCCEEDED(factory->CreateStream(&stream)) &&
            SUCCEEDED(stream->InitializeFromMemory(bytes.data(), static_cast<DWORD>(bytes.size()))) &&
            SUCCEEDED(factory->CreateDecoderFromStream(
                stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &frame)) &&
            SUCCEEDED(frame->GetSize(&w, &h)) && w == size.width && h == size.height,
            "decoded JPEG dimensions");
      ComPtr<IWICBitmapSource> bgr;
      WICRect last{static_cast<INT>(w - 1), static_cast<INT>(h - 1), 1, 1};
      BYTE rgb[3]{};
      Check(SUCCEEDED(WICConvertBitmapSource(GUID_WICPixelFormat24bppBGR, frame.Get(), &bgr)) &&
            SUCCEEDED(bgr->CopyPixels(&last, 3, 3, rgb)) &&
            rgb[0] < 20 && rgb[1] < 20 && rgb[2] > 230, "JPEG channel order and pitch");
    }
  }
}
#endif
}  // namespace

int main() {
  CheckSize();
  CheckRequests();
#ifdef _WIN32
  CheckSurfaceLease();
  Check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "COM initialization");
  CheckJpeg();
  CoUninitialize();
#endif
  std::puts("PASS: remote frame capture");
}

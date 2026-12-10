/*
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 *
 * Pointer overlay checks for the DXGI capture path.
 *
 * The clipping vectors run on every desktop host. On Windows the test also
 * drives the production DxgiCursorCompositor over a headless WARP device with
 * synthetic desktop and icon bitmaps: no window, no network and no access to
 * the real desktop. Every GPU result is read back and compared byte-for-byte
 * with the production CPU compositor. Cursor-only updates are timed against
 * clean frames to show that only the pointer rectangle is read back.
 */

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#ifdef CROSSDESK_CURSOR_TEST_NO_EXIT
#include <stdexcept>
#endif

#include "cursor_capture_rect.h"

#ifdef _WIN32
#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <string>

#include "cursor_frame_compositor.h"
#include "dxgi_cursor_compositor.h"
#endif

namespace {

void Fail(const std::string& message) {
  std::cerr << message << '\n';
#ifdef CROSSDESK_CURSOR_TEST_NO_EXIT
  // The headless GUI harness records the failure in a result file instead of
  // exiting without flushing a console that does not exist.
  throw std::runtime_error(message);
#else
  std::exit(1);
#endif
}

void Expect(bool value, const std::string& message) {
  if (!value) Fail(message);
}

void RunClipChecks() {
  using crossdesk::ClipCursorToCapture;
  using crossdesk::CursorCaptureRect;

  CursorCaptureRect rect;
  Expect(ClipCursorToCapture(10, 12, 16, 16, 100, 80, &rect),
         "inside pointer must intersect");
  Expect(rect.x == 10 && rect.y == 12 && rect.width == 16 && rect.height == 16,
         "inside pointer must keep the icon bounds");

  Expect(ClipCursorToCapture(-5, -7, 16, 16, 100, 80, &rect),
         "top-left clipped pointer must intersect");
  Expect(rect.x == 0 && rect.y == 0 && rect.width == 11 && rect.height == 9,
         "top-left clipping must keep only the visible icon part");

  Expect(ClipCursorToCapture(95, 75, 16, 16, 100, 80, &rect),
         "bottom-right clipped pointer must intersect");
  Expect(rect.x == 95 && rect.y == 75 && rect.width == 5 && rect.height == 5,
         "bottom-right clipping must keep only the visible icon part");

  Expect(ClipCursorToCapture(0, 0, 100, 80, 100, 80, &rect),
         "exact-fit pointer must intersect");
  Expect(rect.width == 100 && rect.height == 80,
         "exact-fit pointer must keep the full bounds");

  Expect(!ClipCursorToCapture(100, 0, 16, 16, 100, 80, &rect),
         "pointer beyond the right edge must not intersect");
  Expect(!ClipCursorToCapture(-16, 0, 16, 16, 100, 80, &rect),
         "pointer beyond the left edge must not intersect");
  Expect(!ClipCursorToCapture(0, 80, 16, 16, 100, 80, &rect),
         "pointer beyond the bottom edge must not intersect");
  Expect(!ClipCursorToCapture(0, -16, 16, 16, 100, 80, &rect),
         "pointer beyond the top edge must not intersect");
  Expect(!ClipCursorToCapture(0, 0, 0, 16, 100, 80, &rect),
         "zero-width icon must not intersect");
  Expect(!ClipCursorToCapture(0, 0, 16, 0, 100, 80, &rect),
         "zero-height icon must not intersect");
  Expect(!ClipCursorToCapture(0, 0, 16, 16, 0, 80, &rect),
         "zero-width capture must not intersect");
}

#ifdef _WIN32

using Microsoft::WRL::ComPtr;

std::vector<uint8_t> MakeDesktop(int width, int height) {
  std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const size_t offset = (static_cast<size_t>(y) * width + x) * 4;
      pixels[offset + 0] = static_cast<uint8_t>((x * 7 + y * 3) & 0xff);
      pixels[offset + 1] = static_cast<uint8_t>((x * 13 + y * 5) & 0xff);
      pixels[offset + 2] = static_cast<uint8_t>((x * 17 + y * 11) & 0xff);
      pixels[offset + 3] = 255;
    }
  }
  return pixels;
}

ComPtr<ID3D11Texture2D> CreateBgraTexture(ID3D11Device* device, UINT width,
                                          UINT height,
                                          const std::vector<uint8_t>* pixels) {
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  D3D11_SUBRESOURCE_DATA data{};
  if (pixels) {
    data.pSysMem = pixels->data();
    data.SysMemPitch = width * 4;
  }
  ComPtr<ID3D11Texture2D> texture;
  if (FAILED(device->CreateTexture2D(&desc, pixels ? &data : nullptr,
                                     texture.GetAddressOf()))) {
    return {};
  }
  return texture;
}

std::vector<uint8_t> ReadBgra(ID3D11Device* device,
                              ID3D11DeviceContext* context,
                              ID3D11Texture2D* texture, UINT width,
                              UINT height) {
  D3D11_TEXTURE2D_DESC desc{};
  texture->GetDesc(&desc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;
  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(device->CreateTexture2D(&desc, nullptr,
                                     staging.GetAddressOf()))) {
    return {};
  }
  context->CopyResource(staging.Get(), texture);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
    return {};
  }
  std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4);
  for (UINT row = 0; row < height; ++row) {
    std::memcpy(pixels.data() + static_cast<size_t>(row) * width * 4,
                static_cast<const uint8_t*>(mapped.pData) +
                    static_cast<size_t>(row) * mapped.RowPitch,
                static_cast<size_t>(width) * 4);
  }
  context->Unmap(staging.Get(), 0);
  return pixels;
}

HBITMAP CreateMaskBitmap(int width, int height, bool pattern) {
  const size_t stride = static_cast<size_t>((width + 15) / 16) * 2;
  std::vector<uint8_t> bits(stride * height, 0);
  if (pattern) {
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        if (((x / 4) + (y / 4)) & 1) {
          bits[static_cast<size_t>(y) * stride + x / 8] |=
              static_cast<uint8_t>(0x80u >> (x & 7));
        }
      }
    }
  }
  return CreateBitmap(width, height, 1, 1, bits.data());
}

HICON CreateColorCursor(int width, int height, int hotspot_x, int hotspot_y) {
  HDC dc = CreateCompatibleDC(nullptr);
  if (!dc) return nullptr;
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP color =
      CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  DeleteDC(dc);
  if (!color || !bits) return nullptr;
  auto* pixels = static_cast<uint8_t*>(bits);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      uint8_t* pixel = pixels + (static_cast<size_t>(y) * width + x) * 4;
      if (x < width / 2) {
        pixel[0] = 30;
        pixel[1] = 60;
        pixel[2] = 220;
        pixel[3] = 255;
      } else if (x < width * 3 / 4) {
        pixel[0] = 220;
        pixel[1] = 180;
        pixel[2] = 20;
        pixel[3] = 128;
      } else {
        pixel[0] = 255;
        pixel[1] = 255;
        pixel[2] = 255;
        pixel[3] = 0;
      }
    }
  }
  HBITMAP mask = CreateMaskBitmap(width, height, false);
  ICONINFO icon{};
  icon.fIcon = FALSE;
  icon.xHotspot = hotspot_x;
  icon.yHotspot = hotspot_y;
  icon.hbmMask = mask;
  icon.hbmColor = color;
  HICON cursor = CreateIconIndirect(&icon);
  DeleteObject(color);
  DeleteObject(mask);
  return cursor;
}

HICON CreateMonoCursor(int width, int height, int hotspot_x, int hotspot_y) {
  HBITMAP mask = CreateMaskBitmap(width, height * 2, true);
  ICONINFO icon{};
  icon.fIcon = FALSE;
  icon.xHotspot = hotspot_x;
  icon.yHotspot = hotspot_y;
  icon.hbmMask = mask;
  icon.hbmColor = nullptr;
  HICON cursor = CreateIconIndirect(&icon);
  DeleteObject(mask);
  return cursor;
}

struct CursorFixture {
  HICON icon = nullptr;
  CURSORINFO info{};
  CursorFixture(HICON handle, int x, int y) : icon(handle) {
    info.cbSize = sizeof(info);
    info.flags = CURSOR_SHOWING;
    info.hCursor = handle;
    info.ptScreenPos = {x, y};
  }
  ~CursorFixture() {
    if (icon) DestroyIcon(icon);
  }
  CursorFixture(const CursorFixture&) = delete;
  CursorFixture& operator=(const CursorFixture&) = delete;
};

std::vector<uint8_t> CpuComposite(const std::vector<uint8_t>& desktop,
                                  int width, int height,
                                  const CURSORINFO& cursor, int display_left,
                                  int display_top, bool* drawn) {
  crossdesk::CursorFrameCompositor compositor;
  const auto* result = compositor.Draw(desktop.data(), width * 4, width, height,
                                       cursor, display_left, display_top);
  if (!result) {
    *drawn = false;
    return desktop;
  }
  *drawn = true;
  return std::vector<uint8_t>(
      result, result + static_cast<size_t>(width) * height * 4);
}

void ComparePixels(const std::vector<uint8_t>& expected,
                   const std::vector<uint8_t>& actual, UINT width,
                   const std::string& label) {
  Expect(expected.size() == actual.size(), label + ": readback size mismatch");
  for (size_t i = 0; i < expected.size(); ++i) {
    if (expected[i] == actual[i]) continue;
    std::cerr << label << ": pixel byte " << i << " expected "
              << static_cast<int>(expected[i]) << " got "
              << static_cast<int>(actual[i]) << " at (" << (i / 4) % width
              << "," << (i / 4) / width << ")\n";
    Fail(label + ": GPU cursor composite differs from the CPU path");
  }
}

void CheckCompose(ID3D11Device* device, ID3D11DeviceContext* context,
                  const std::vector<uint8_t>& desktop, UINT width, UINT height,
                  const CURSORINFO& cursor, int display_left, int display_top,
                  bool refresh_all, bool expect_drawn,
                  UINT expected_readback, const std::string& label) {
  auto clean = CreateBgraTexture(device, width, height, &desktop);
  auto target = CreateBgraTexture(device, width, height, nullptr);
  Expect(clean && target, label + ": texture creation failed");
  crossdesk::DxgiCursorCompositor compositor(device);
  bool drawn = false;
  Expect(compositor.Compose(clean.Get(), target.Get(), cursor, display_left,
                            display_top, refresh_all, &drawn),
         label + ": Compose failed");
  Expect(drawn == expect_drawn, label + ": cursor draw state mismatch");
  Expect(compositor.LastReadbackPixels() == expected_readback,
         label + ": readback must cover only the clipped pointer");
  const auto actual = ReadBgra(device, context, target.Get(), width, height);
  Expect(actual.size() == desktop.size(), label + ": target readback failed");
  bool reference_drawn = false;
  const auto expected = CpuComposite(desktop, width, height, cursor, display_left,
                                     display_top, &reference_drawn);
  Expect(reference_drawn == expect_drawn, label + ": CPU reference draw state");
  ComparePixels(expected, actual, width, label);
  // The clean desktop is reused by later frames and must never gain a pointer.
  const auto clean_after = ReadBgra(device, context, clean.Get(), width, height);
  ComparePixels(desktop, clean_after, width, label + " clean desktop");
}

bool CreateTestDevice(D3D_DRIVER_TYPE driver, ComPtr<ID3D11Device>* device,
                      ComPtr<ID3D11DeviceContext>* context, HRESULT* result) {
  D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0,
                                D3D_FEATURE_LEVEL_10_1,
                                D3D_FEATURE_LEVEL_10_0};
  D3D_FEATURE_LEVEL level{};
  device->Reset();
  context->Reset();
  const HRESULT hr = D3D11CreateDevice(
      nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
      ARRAYSIZE(levels), D3D11_SDK_VERSION, device->GetAddressOf(), &level,
      context->GetAddressOf());
  if (result) *result = hr;
  return SUCCEEDED(hr) && *device && *context;
}

void RunDeviceChecksFor(const ComPtr<ID3D11Device>& device,
                        const ComPtr<ID3D11DeviceContext>& context,
                        const char* driver_name) {
  constexpr UINT kWidth = 320;
  constexpr UINT kHeight = 200;
  const auto desktop = MakeDesktop(kWidth, kHeight);

  CursorFixture color(CreateColorCursor(32, 32, 5, 5), 100, 80);
  Expect(color.icon != nullptr, "color cursor creation failed");
  CheckCompose(device.Get(), context.Get(), desktop, kWidth, kHeight,
               color.info, 0, 0, true, true, 32 * 32, "color cursor inside");

  CursorFixture offset(CreateColorCursor(32, 32, 5, 5), 2000, 100);
  CheckCompose(device.Get(), context.Get(), desktop, kWidth, kHeight,
               offset.info, 1920, 0, true, true, 32 * 32,
               "display origin and hotspot");

  CursorFixture left_edge(CreateColorCursor(32, 32, 5, 5), -10, 40);
  CheckCompose(device.Get(), context.Get(), desktop, kWidth, kHeight,
               left_edge.info, 0, 0, true, true, 17 * 32, "left edge clip");

  CursorFixture top_edge(CreateColorCursor(32, 32, 5, 5), 50, -12);
  CheckCompose(device.Get(), context.Get(), desktop, kWidth, kHeight,
               top_edge.info, 0, 0, true, true, 32 * 15, "top edge clip");

  CursorFixture right_edge(CreateColorCursor(32, 32, 5, 5), 310, 60);
  CheckCompose(device.Get(), context.Get(), desktop, kWidth, kHeight,
               right_edge.info, 0, 0, true, true, 15 * 32, "right edge clip");

  CursorFixture bottom_edge(CreateColorCursor(32, 32, 5, 5), 80, 190);
  CheckCompose(device.Get(), context.Get(), desktop, kWidth, kHeight,
               bottom_edge.info, 0, 0, true, true, 32 * 15,
               "bottom edge clip");

  CursorFixture mono(CreateMonoCursor(24, 24, 4, 9), 120, 90);
  Expect(mono.icon != nullptr, "monochrome cursor creation failed");
  CheckCompose(device.Get(), context.Get(), desktop, kWidth, kHeight,
               mono.info, 0, 0, true, true, 24 * 24, "XOR monochrome cursor");

  CursorFixture outside(CreateColorCursor(32, 32, 5, 5), -100, -100);
  CheckCompose(device.Get(), context.Get(), desktop, kWidth, kHeight,
               outside.info, 0, 0, true, false, 0, "cursor outside");

  CursorFixture hidden(CreateColorCursor(32, 32, 5, 5), 100, 80);
  hidden.info.flags = 0;
  CheckCompose(device.Get(), context.Get(), desktop, kWidth, kHeight,
               hidden.info, 0, 0, true, false, 0, "hidden cursor");

  // Sequential pointer-only moves must erase the previous icon by restoring
  // from the clean desktop. The full surface is compared after every move.
  {
    auto clean = CreateBgraTexture(device.Get(), kWidth, kHeight, &desktop);
    auto target =
        CreateBgraTexture(device.Get(), kWidth, kHeight, nullptr);
    Expect(clean && target, "move textures failed");
    crossdesk::DxgiCursorCompositor compositor(device.Get());
    const int positions[][2] = {{30, 20},  {210, 130}, {290, 10},
                                {10, 180}, {150, 60},  {300, 170}};
    for (size_t i = 0; i < ARRAYSIZE(positions); ++i) {
      CursorFixture moving(CreateColorCursor(32, 32, 5, 5), positions[i][0],
                           positions[i][1]);
      bool drawn = false;
      Expect(compositor.Compose(clean.Get(), target.Get(), moving.info, 0, 0,
                                i == 0, &drawn),
             "sequential move Compose failed");
      Expect(drawn, "sequential move did not draw the pointer");
      const auto actual =
          ReadBgra(device.Get(), context.Get(), target.Get(), kWidth, kHeight);
      bool reference_drawn = false;
      const auto expected =
          CpuComposite(desktop, kWidth, kHeight, moving.info, 0, 0,
                       &reference_drawn);
      Expect(reference_drawn, "sequential CPU reference did not draw");
      ComparePixels(expected, actual, kWidth, "sequential pointer move");
    }
  }

  // Reject mismatched resources instead of copying a partial overlay.
  {
    auto clean = CreateBgraTexture(device.Get(), kWidth, kHeight, &desktop);
    auto smaller = CreateBgraTexture(device.Get(), kWidth / 2, kHeight / 2,
                                     nullptr);
    crossdesk::DxgiCursorCompositor compositor(device.Get());
    bool drawn = false;
    Expect(!compositor.Compose(clean.Get(), smaller.Get(), color.info, 0, 0, true,
                               &drawn),
           "mismatched texture sizes must be rejected");
    crossdesk::DxgiCursorCompositor invalid(nullptr);
    Expect(!invalid.Compose(clean.Get(), clean.Get(), color.info, 0, 0, true,
                            &drawn),
           "null device must be rejected");
  }

  // Frame cost with and without a pointer. The compositor's cursor-only path
  // reads back exactly the icon rectangle; the full refresh is shown for
  // comparison, together with the GPU clean-copy and the old full-frame CPU
  // compositor. Timings are informative because CI hosts vary.
  {
    constexpr UINT kLargeWidth = 1920;
    constexpr UINT kLargeHeight = 1080;
    const auto large = MakeDesktop(kLargeWidth, kLargeHeight);
    auto clean =
        CreateBgraTexture(device.Get(), kLargeWidth, kLargeHeight, &large);
    auto target = CreateBgraTexture(device.Get(), kLargeWidth, kLargeHeight,
                                    nullptr);
    Expect(clean && target, "large textures failed");
    crossdesk::DxgiCursorCompositor compositor(device.Get());
    CursorFixture large_cursor(CreateColorCursor(32, 32, 5, 5), 900, 500);
    Expect(large_cursor.icon != nullptr, "large cursor creation failed");
    bool drawn = false;
    Expect(compositor.Compose(clean.Get(), target.Get(), large_cursor.info, 0,
                              0, true, &drawn) &&
               drawn,
           "large warmup compose failed");

    constexpr int kIterations = 8;
    std::vector<double> region_us, refresh_us, copy_us, cpu_us;
    for (int i = 0; i < kIterations; ++i) {
      CursorFixture moving(CreateColorCursor(32, 32, 5, 5), 400 + i * 37,
                           300 + i * 19);
      const auto start = std::chrono::steady_clock::now();
      Expect(compositor.Compose(clean.Get(), target.Get(), moving.info, 0, 0,
                                false, &drawn) &&
                 drawn,
             "large region compose failed");
      const auto end = std::chrono::steady_clock::now();
      region_us.push_back(
          std::chrono::duration<double, std::micro>(end - start).count());
    }
    Expect(compositor.LastReadbackPixels() <= 32 * 32,
           "cursor-only compose must read back only the icon rectangle");

    for (int i = 0; i < kIterations; ++i) {
      const auto start = std::chrono::steady_clock::now();
      Expect(compositor.Compose(clean.Get(), target.Get(), large_cursor.info, 0,
                                0, true, &drawn) &&
                 drawn,
             "large refresh compose failed");
      const auto end = std::chrono::steady_clock::now();
      refresh_us.push_back(
          std::chrono::duration<double, std::micro>(end - start).count());
    }
    // Force the full copy to complete with a one-pixel staging map so the
    // clean-frame number is comparable to the compositor paths, which also
    // synchronize through their small cursor readback.
    D3D11_TEXTURE2D_DESC sync_desc{};
    sync_desc.Width = sync_desc.Height = 1;
    sync_desc.MipLevels = sync_desc.ArraySize = 1;
    sync_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sync_desc.SampleDesc.Count = 1;
    sync_desc.Usage = D3D11_USAGE_STAGING;
    sync_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> sync_texture;
    Expect(SUCCEEDED(device->CreateTexture2D(
               &sync_desc, nullptr, sync_texture.GetAddressOf())),
           "sync texture creation failed");
    const D3D11_BOX one_pixel{0, 0, 0, 1, 1, 1};
    for (int i = 0; i < kIterations; ++i) {
      const auto start = std::chrono::steady_clock::now();
      context->CopyResource(target.Get(), clean.Get());
      context->CopySubresourceRegion(sync_texture.Get(), 0, 0, 0, 0,
                                     target.Get(), 0, &one_pixel);
      D3D11_MAPPED_SUBRESOURCE mapped{};
      Expect(SUCCEEDED(context->Map(sync_texture.Get(), 0, D3D11_MAP_READ, 0,
                                    &mapped)),
             "clean-copy synchronization failed");
      context->Unmap(sync_texture.Get(), 0);
      const auto end = std::chrono::steady_clock::now();
      copy_us.push_back(
          std::chrono::duration<double, std::micro>(end - start).count());
    }
    crossdesk::CursorFrameCompositor cpu_compositor;
    for (int i = 0; i < kIterations; ++i) {
      const auto start = std::chrono::steady_clock::now();
      const auto* composited = cpu_compositor.Draw(
          large.data(), kLargeWidth * 4, kLargeWidth, kLargeHeight,
          large_cursor.info, 0, 0);
      const auto end = std::chrono::steady_clock::now();
      Expect(composited != nullptr, "large CPU composite failed");
      cpu_us.push_back(
          std::chrono::duration<double, std::micro>(end - start).count());
    }
    const auto median = [](std::vector<double> values) {
      std::sort(values.begin(), values.end());
      return values[values.size() / 2];
    };
    std::cout << '[' << driver_name
              << "] 1920x1080 composite medians (us): clean-copy="
              << median(copy_us) << " cursor-region=" << median(region_us)
              << " cursor-full-refresh=" << median(refresh_us)
              << " cpu-full-frame=" << median(cpu_us) << '\n';
  }
}

void RunDeviceChecks() {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  HRESULT hr = S_OK;
  if (!CreateTestDevice(D3D_DRIVER_TYPE_WARP, &device, &context, &hr)) {
    std::cerr << "WARP D3D11 device creation failed: 0x" << std::hex
              << static_cast<unsigned>(hr) << '\n';
    std::exit(1);
  }
  std::cout << "running cursor compositor checks on WARP\n";
  RunDeviceChecksFor(device, context, "WARP");

  if (CreateTestDevice(D3D_DRIVER_TYPE_HARDWARE, &device, &context, &hr)) {
    std::cout << "running cursor compositor checks on the hardware device\n";
    RunDeviceChecksFor(device, context, "hardware");
  } else {
    std::cout << "hardware D3D11 device unavailable (0x" << std::hex
              << static_cast<unsigned>(hr)
              << "); hardware checks skipped\n";
  }
}

#endif  // _WIN32

}  // namespace

int main() {
  RunClipChecks();
#ifdef _WIN32
  RunDeviceChecks();
  std::cout << "DXGI cursor compositor checks passed (clipping + WARP)\n";
#else
  std::cout << "DXGI cursor clipping checks passed (device checks on Windows)\n";
#endif
  return 0;
}

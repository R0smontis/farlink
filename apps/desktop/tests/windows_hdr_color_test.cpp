/*
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 *
 * Windows HDR capture color checks.
 *
 * The policy vectors run on every desktop host. On Windows the test also
 * creates a headless WARP D3D11 device and drives the production
 * ScRgbNormalizer::Convert shader over an FP16 scRGB patch, so the actual
 * GPU-side transfer function, highlight shoulder and BGRA channel order are
 * covered. Expected bytes below are independently derived from the documented
 * sRGB curve and the analytic shoulder; they do not call production helpers.
 */

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

#include "hdr_color.h"

#ifdef _WIN32
#include <d3d11.h>
#include <wrl/client.h>

#include "scrgb_normalizer.h"
#endif

namespace {

void Fail(const char* message) {
  std::cerr << message << '\n';
  std::exit(1);
}

void Expect(bool value, const char* message) {
  if (!value) Fail(message);
}

#ifdef _WIN32
using Microsoft::WRL::ComPtr;

struct HalfRgba {
  uint16_t r;
  uint16_t g;
  uint16_t b;
  uint16_t a;
};
static_assert(sizeof(HalfRgba) == 8, "FP16 pixel layout");

// IEEE 754 binary32 to binary16, enough for the finite test values.
uint16_t FloatToHalf(float value) {
  uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  const uint16_t sign = static_cast<uint16_t>((bits >> 16) & 0x8000u);
  const uint32_t biased_exponent = (bits >> 23) & 0xffu;
  int exponent = static_cast<int>(biased_exponent) - 127;
  uint32_t mantissa = bits & 0x7fffffu;
  if (biased_exponent == 0) return sign;
  if (exponent > 15) return static_cast<uint16_t>(sign | 0x7c00u);
  if (exponent < -14) {
    mantissa |= 0x800000u;
    const int shift = -exponent - 1;
    uint32_t result = mantissa >> shift;
    if ((mantissa >> (shift - 1)) & 1u) ++result;
    return static_cast<uint16_t>(sign | static_cast<uint16_t>(result));
  }
  mantissa += 0x1000u;
  if (mantissa & 0x800000u) {
    mantissa = 0;
    ++exponent;
  }
  if (exponent >= 16) return static_cast<uint16_t>(sign | 0x7c00u);
  return static_cast<uint16_t>(
      sign | (static_cast<uint16_t>(exponent + 15) << 10) |
      static_cast<uint16_t>(mantissa >> 13));
}

HalfRgba HalfPixel(float r, float g, float b) {
  return {FloatToHalf(r), FloatToHalf(g), FloatToHalf(b), 0x3c00};
}

ComPtr<ID3D11Texture2D> CreateScRgbTexture(
    ID3D11Device* device, UINT width, UINT height,
    const std::vector<HalfRgba>& pixels, bool shader_readable) {
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = shader_readable ? D3D11_BIND_SHADER_RESOURCE : 0;
  D3D11_SUBRESOURCE_DATA data{};
  data.pSysMem = pixels.data();
  data.SysMemPitch = width * static_cast<UINT>(sizeof(HalfRgba));
  ComPtr<ID3D11Texture2D> texture;
  if (FAILED(device->CreateTexture2D(&desc, &data,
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

void ExpectPixel(const std::vector<uint8_t>& bgra, UINT width, UINT x,
                 UINT y, int b, int g, int r, const char* label) {
  const size_t offset = (static_cast<size_t>(y) * width + x) * 4;
  if (bgra.size() < offset + 4) Fail("readback buffer is too small");
  const auto check = [&](int actual, int expected, const char* channel) {
    if (std::abs(actual - expected) > 1) {
      std::cerr << label << ' ' << channel << ": expected " << expected
                << " +/-1, got " << actual << '\n';
      std::exit(1);
    }
  };
  check(bgra[offset + 0], b, "B");
  check(bgra[offset + 1], g, "G");
  check(bgra[offset + 2], r, "R");
  if (bgra[offset + 3] != 255) {
    std::cerr << label << " A: expected 255, got "
              << static_cast<int>(bgra[offset + 3]) << '\n';
    std::exit(1);
  }
}

void RunWarpChecks() {
  D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0,
                                D3D_FEATURE_LEVEL_10_1,
                                D3D_FEATURE_LEVEL_10_0};
  D3D_FEATURE_LEVEL level{};
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  const HRESULT device_hr = D3D11CreateDevice(
      nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
      D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels),
      D3D11_SDK_VERSION, device.GetAddressOf(), &level,
      context.GetAddressOf());
  if (FAILED(device_hr) || !device || !context) {
    std::cerr << "WARP D3D11 device creation failed: 0x" << std::hex
              << static_cast<unsigned>(device_hr) << '\n';
    std::exit(1);
  }

  crossdesk::ScRgbNormalizer normalizer(device.Get());
  if (!normalizer.Initialize()) {
    Fail("production ScRgbNormalizer shader failed to initialize on WARP");
  }

  // Confirmed HDR: SDR white = 2.5 scRGB. Values chosen to cover black,
  // midtone, diffuse white (~240), increasing highlights, saturated color,
  // out-of-gamut input and distinct BGRA channels.
  constexpr UINT kHdrWidth = 4;
  constexpr UINT kHdrHeight = 3;
  const std::vector<HalfRgba> hdr_pixels = {
      HalfPixel(0.0f, 0.0f, 0.0f),          // 0 black
      HalfPixel(0.25f, 0.25f, 0.25f),       // 1 mid-gray
      HalfPixel(2.5f, 2.5f, 2.5f),          // 2 SDR white / diffuse white
      HalfPixel(3.75f, 3.75f, 3.75f),       // 3 normalized peak 1.5
      HalfPixel(5.0f, 5.0f, 5.0f),          // 4 normalized peak 2.0
      HalfPixel(10.0f, 10.0f, 10.0f),       // 5 normalized peak 4.0
      HalfPixel(25.0f, 25.0f, 25.0f),       // 6 normalized peak 10.0
      HalfPixel(1.25f, 0.25f, 0.25f),       // 7 saturated red midtone
      HalfPixel(3.75f, 1.25f, 1.25f),       // 8 saturated red highlight
      HalfPixel(-0.5f, 0.5f, 0.5f),         // 9 out-of-gamut negative red
      HalfPixel(1.0f, 0.25f, 0.5f),         // 10 distinct channels
      HalfPixel(0.5f, 0.5f, 0.5f),          // 11 mid-gray code
  };
  auto hdr_source =
      CreateScRgbTexture(device.Get(), kHdrWidth, kHdrHeight, hdr_pixels,
                         true);
  Expect(hdr_source != nullptr, "shader-readable FP16 source creation failed");
  const auto hdr_plan = crossdesk::PlanSdrNormalization(true, true, 2500);
  Expect(hdr_plan.normalize && hdr_plan.highlight_rolloff,
         "HDR policy must normalize and enable the shoulder");
  auto* hdr_output = normalizer.Convert(hdr_source.Get(), hdr_plan);
  Expect(hdr_output != nullptr, "HDR ScRgbNormalizer::Convert failed");
  const auto hdr = ReadBgra(device.Get(), context.Get(), hdr_output,
                            kHdrWidth, kHdrHeight);
  Expect(hdr.size() == static_cast<size_t>(kHdrWidth) * kHdrHeight * 4,
         "HDR readback failed");

  ExpectPixel(hdr, kHdrWidth, 0, 0, 0, 0, 0, "HDR black");
  ExpectPixel(hdr, kHdrWidth, 1, 0, 89, 89, 89, "HDR mid-gray");
  ExpectPixel(hdr, kHdrWidth, 2, 0, 240, 240, 240, "HDR diffuse white");
  ExpectPixel(hdr, kHdrWidth, 3, 0, 248, 248, 248, "HDR peak 1.5");
  ExpectPixel(hdr, kHdrWidth, 4, 0, 250, 250, 250, "HDR peak 2.0");
  ExpectPixel(hdr, kHdrWidth, 5, 0, 253, 253, 253, "HDR peak 4.0");
  ExpectPixel(hdr, kHdrWidth, 6, 0, 254, 254, 254, "HDR peak 10.0");
  ExpectPixel(hdr, kHdrWidth, 7, 0, 89, 89, 188,
              "HDR saturated midtone preserves hue");
  ExpectPixel(hdr, kHdrWidth, 8, 0, 152, 152, 248,
              "HDR saturated highlight preserves hue");
  Expect(hdr[7 * 4 + 1] == hdr[7 * 4 + 0],
         "HDR saturated midtone must keep equal green/blue");
  Expect(hdr[8 * 4 + 1] == hdr[8 * 4 + 0],
         "HDR saturated highlight must keep equal green/blue");
  ExpectPixel(hdr, kHdrWidth, 9, 0, 124, 124, 0,
              "HDR out-of-gamut red clamps");
  ExpectPixel(hdr, kHdrWidth, 10, 0, 124, 89, 170,
              "HDR BGRA channel order");
  ExpectPixel(hdr, kHdrWidth, 11, 0, 124, 124, 124, "HDR half-gray");

  // The shoulder must keep brighter peaks distinct instead of clipping them
  // all to 255.
  int previous = -1;
  for (UINT x = 2; x <= 6; ++x) {
    const int red = hdr[static_cast<size_t>(x) * 4 + 2];
    if (red <= previous) {
      Fail("HDR highlight ordering is not strictly increasing");
    }
    previous = red;
  }

  auto* packed = normalizer.Convert(hdr_source.Get(), hdr_plan, true);
  Expect(packed != nullptr, "failed to select PQ output");
  const auto pq = ReadBgra(device.Get(), context.Get(), packed, kHdrWidth, kHdrHeight);
  Expect(pq.size() == hdr.size(), "PQ readback failed");
  for (const int i : {0, 1, 2, 3, 4, 5, 6}) {
    uint32_t word;
    std::memcpy(&word, pq.data() + 4 * i, sizeof(word));
    const double nits[] = {0, 20, 200, 300, 400, 800, 2000};
    const double p = std::pow(nits[i] / 10000.0, 2610.0 / 16384);
    const double code = 1023.0 * std::pow((3424 + 2413 * 32 * p) / (4096 + 2392 * 32 * p), 2523.0 / 32);
    Expect(std::abs(static_cast<int>(word & 1023) - code) < 2 &&
           std::abs(static_cast<int>((word >> 10) & 1023) - 512) <= 1 &&
           std::abs(static_cast<int>((word >> 20) & 1023) - 512) <= 1,
           "scRGB light level did not survive the ST 2084 conversion");
  }
  // Host SDR white at 480 nits should not wash out desktop HDR controls.
  // Main10 keeps the absolute code path tested above.
  auto* mapped = normalizer.Convert(hdr_source.Get(),
      crossdesk::PlanSdrNormalization(true, true, 6000), true, 0, true);
  Expect(mapped != nullptr, "desktop PQ reference mapping failed");
  const auto desktop = ReadBgra(device.Get(), context.Get(), mapped, kHdrWidth, kHdrHeight);
  auto y_code = [&](const auto& bytes, int i) {
    uint32_t word;
    std::memcpy(&word, bytes.data() + 4 * i, sizeof(word));
    return static_cast<int>(word & 1023);
  };
  Expect(y_code(desktop, 0) == 0 && y_code(desktop, 2) < y_code(desktop, 3) &&
         y_code(desktop, 3) < y_code(desktop, 4) && y_code(desktop, 4) < 590 &&
         y_code(desktop, 6) == y_code(pq, 6), "desktop mapping lost SDR detail or HDR peaks");
  auto* restored = normalizer.Convert(hdr_source.Get(), hdr_plan);
  Expect(restored && ReadBgra(device.Get(), context.Get(), restored, kHdrWidth, kHdrHeight) == hdr,
         "switching HDR off must restore the original SDR image at unchanged geometry");

  // A 2x reduction samples the centre of each 2x2 block in linear light.
  // Black/white columns must therefore produce sRGB 188, not 128 or an edge.
  std::vector<HalfRgba> checks(16);
  for (size_t i = 0; i < checks.size(); ++i) {
    const float level = static_cast<float>(i % 2);
    checks[i] = HalfPixel(level, level, level);
  }
  auto source4 = CreateScRgbTexture(device.Get(), 4, 4, checks, true);
  const auto linear = crossdesk::PlanSdrNormalization(true, false, 0);
  auto* scaled = normalizer.Convert(source4.Get(), linear, false, 2);
  Expect(scaled != nullptr, "reduced capture failed");
  D3D11_TEXTURE2D_DESC extent{};
  scaled->GetDesc(&extent);
  Expect(extent.Width == 2 && extent.Height == 2, "capture ignored explicit ceiling");
  const auto reduced_pixels = ReadBgra(device.Get(), context.Get(), scaled, 2, 2);
  ExpectPixel(reduced_pixels, 2, 1, 1, 188, 188, 188, "downscale before SDR transfer");
  auto* full = normalizer.Convert(source4.Get(), linear);
  Expect(full != nullptr, "full resolution restore failed");
  full->GetDesc(&extent);
  Expect(extent.Width == 4 && extent.Height == 4, "native viewer inherited the ceiling");

  // FP16 Advanced Color SDR (or WCG): plain sRGB transfer, no HDR shoulder.
  const std::vector<HalfRgba> sdr_pixels = {
      HalfPixel(0.1f, 0.1f, 0.1f),
      HalfPixel(0.5f, 0.5f, 0.5f),
      HalfPixel(1.0f, 1.0f, 1.0f),
      HalfPixel(2.0f, 2.0f, 2.0f),
  };
  auto sdr_source =
      CreateScRgbTexture(device.Get(), 4, 1, sdr_pixels, true);
  Expect(sdr_source != nullptr, "SDR FP16 source creation failed");
  const auto sdr_plan = crossdesk::PlanSdrNormalization(true, false, 0);
  Expect(sdr_plan.normalize && !sdr_plan.highlight_rolloff,
         "FP16 SDR must not enable the HDR shoulder");
  auto* sdr_output = normalizer.Convert(sdr_source.Get(), sdr_plan);
  Expect(sdr_output != nullptr, "SDR ScRgbNormalizer::Convert failed");
  const auto sdr =
      ReadBgra(device.Get(), context.Get(), sdr_output, 4, 1);
  Expect(sdr.size() == 16, "SDR readback failed");
  ExpectPixel(sdr, 4, 0, 0, 89, 89, 89, "SDR dark gray");
  ExpectPixel(sdr, 4, 1, 0, 188, 188, 188, "SDR mid-gray");
  ExpectPixel(sdr, 4, 2, 0, 255, 255, 255, "SDR white");
  ExpectPixel(sdr, 4, 3, 0, 255, 255, 255, "SDR above-white clips");

  // WGC frame-pool surfaces may not be shader readable. Force the private
  // copy path and verify it produces the same SDR normalization.
  const std::vector<HalfRgba> copy_pixels = {
      HalfPixel(2.5f, 2.5f, 2.5f),
      HalfPixel(3.75f, 1.25f, 1.25f),
      HalfPixel(1.0f, 0.25f, 0.5f),
  };
  auto copy_source =
      CreateScRgbTexture(device.Get(), 3, 1, copy_pixels, false);
  Expect(copy_source != nullptr, "non-shader-readable FP16 source failed");
  auto* copy_output = normalizer.Convert(copy_source.Get(), hdr_plan);
  Expect(copy_output != nullptr, "copy-path ScRgbNormalizer::Convert failed");
  const auto copied =
      ReadBgra(device.Get(), context.Get(), copy_output, 3, 1);
  Expect(copied.size() == 12, "copy-path readback failed");
  ExpectPixel(copied, 3, 0, 0, 240, 240, 240,
              "copy-path HDR diffuse white");
  ExpectPixel(copied, 3, 1, 0, 152, 152, 248,
              "copy-path HDR saturated highlight");
  ExpectPixel(copied, 3, 2, 0, 124, 89, 170,
              "copy-path HDR channel order");
}
#endif  // _WIN32

}  // namespace

int main() {
  using namespace crossdesk;

  Expect(CaptureExtentForShortEdge(5120, 2880, 1080) == std::make_pair(1920u, 1080u) &&
         CaptureExtentForShortEdge(2880, 5120, 1440) == std::make_pair(1440u, 2560u),
         "Retina capture should respect the largest requested short edge");
  Expect(CaptureExtentForShortEdge(3840, 2160, 1080) == std::make_pair(1920u, 1080u) &&
         CaptureExtentForShortEdge(2160, 3840, 1080) == std::make_pair(1080u, 1920u) &&
         CaptureExtentForShortEdge(3440, 1440, 1080) == std::make_pair(2580u, 1080u),
         "capture ceiling must preserve desktop aspect and orientation");
  Expect(CaptureExtentForShortEdge(3840, 2160, 0) == std::make_pair(3840u, 2160u) &&
         CaptureExtentForShortEdge(1280, 720, 1080) == std::make_pair(1280u, 720u),
         "do not change native or smaller sources");
  // DISPLAYCONFIG_SDR_WHITE_LEVEL units: 1000 == scRGB 1.0 / 80 nits.
  Expect(SdrWhiteScale(0) == 1.0f,
         "unreadable SDR white must use the nominal white");
  Expect(SdrWhiteScale(1000) == 1.0f,
         "80-nit SDR white must scale by unity");
  Expect(SdrWhiteScale(2500) == 2.5f,
         "200-nit SDR white must be scRGB 2.5");

  // Only FP16 frames are normalized. A BGRA8 desktop was already converted
  // by the OS, so normalizing it again would double tone map SDR.
  const auto bgra_plan = PlanSdrNormalization(false, true, 2500);
  Expect(!bgra_plan.normalize && !bgra_plan.highlight_rolloff,
         "BGRA8 frames must pass through");
  const auto hdr_plan = PlanSdrNormalization(true, true, 2500);
  Expect(hdr_plan.normalize && hdr_plan.highlight_rolloff,
         "FP16 HDR frames must normalize with the shoulder");
  Expect(hdr_plan.sdr_white_scale == 2.5f,
         "HDR white scale must come from the display setting");
  const auto unknown_white_plan = PlanSdrNormalization(true, true, 0);
  Expect(unknown_white_plan.normalize && unknown_white_plan.highlight_rolloff,
         "HDR without a white level still normalizes");
  Expect(unknown_white_plan.sdr_white_scale == 1.0f,
         "missing HDR white level must use the 80-nit nominal");
  const auto wcg_plan = PlanSdrNormalization(true, false, 2500);
  Expect(wcg_plan.normalize && !wcg_plan.highlight_rolloff,
         "display-referred Advanced Color SDR must skip the HDR shoulder");
  Expect(wcg_plan.sdr_white_scale == 1.0f,
         "display-referred Advanced Color SDR must use unity white");

#ifdef _WIN32
  RunWarpChecks();
  std::cout << "Windows HDR color checks passed (policy + WARP shader)\n";
#else
  std::cout << "Windows HDR color policy checks passed\n";
#endif
}

// SPDX-License-Identifier: GPL-3.0-only
// No window, adapter, monitor or HDR setting changes. Run on WARP in CI.
#include "../farlink_hdr_presenter.h"

#include <cstdint>
#include <cstdio>

using Microsoft::WRL::ComPtr;

static float Half(uint16_t bits) {
  const int exponent = (bits >> 10) & 31;
  const float mantissa = static_cast<float>(bits & 1023) / 1024.f;
  return (bits & 32768 ? -1.f : 1.f) *
      (exponent ? std::ldexp(1.f + mantissa, exponent - 15) : std::ldexp(mantissa, -14));
}

int main() {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                               D3D11_SDK_VERSION, &device, nullptr, &context))) return 1;
  farlink::windows_runner::HdrConversion shader;
  if (!shader.Initialize(device.Get())) return 2;
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = 32;
  desc.Height = 16;
  desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
  desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  constexpr auto gray = [](unsigned x) { return x | (x << 10) | (x << 20); };
  // PQ black, diffuse whites, high peaks, wide red, ~704 nits and a flat field.
  std::array<uint32_t, 32 * 16> codes;
  codes.fill(gray(769));
  codes[0] = 0;
  codes[1] = gray(497);
  codes[2] = gray(594);
  codes[4] = gray(1023);
  codes[5] = 497;
  codes[6] = gray(730);
  const D3D11_SUBRESOURCE_DATA data{codes.data(), 32 * sizeof(uint32_t), 0};
  ComPtr<ID3D11Texture2D> input, output, readback;
  if (FAILED(device->CreateTexture2D(&desc, &data, &input))) return 3;
  desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  desc.BindFlags = D3D11_BIND_RENDER_TARGET;
  ComPtr<ID3D11RenderTargetView> target;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, &output)) ||
      FAILED(device->CreateRenderTargetView(output.Get(), nullptr, &target))) return 4;
  desc.BindFlags = 0;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, &readback))) return 5;
  using farlink::windows_runner::HdrLayout;
  using Frame = std::array<uint16_t, 32 * 16 * 4>;
  ComPtr<ID3D11DeviceContext> deferred;
  if (FAILED(device->CreateDeferredContext(0, &deferred))) return 6;
  const auto render = [&](Frame& frame, const HdrLayout& layout, bool redraw) {
    if (!shader.Draw(device.Get(), redraw ? deferred.Get() : context.Get(), input.Get(),
                     target.Get(), 32, 16, layout)) return false;
    if (redraw) {
      ComPtr<ID3D11CommandList> commands;
      if (FAILED(deferred->FinishCommandList(FALSE, &commands))) return false;
      context->ExecuteCommandList(commands.Get(), TRUE);
    }
    context->CopyResource(readback.Get(), output.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
    for (unsigned y = 0; y < 16; ++y) {
      std::memcpy(frame.data() + 128 * y,
                  static_cast<const uint8_t*>(mapped.pData) + mapped.RowPitch * y, 256);
    }
    context->Unmap(readback.Get(), 0);
    return true;
  };
  HdrLayout normal;
  normal.settings = {48, 24, 1, 0};  // fractional DPI, output resized by DWM
  Frame px{}, overlay{}, reset{}, boosted{};
  if (!render(px, normal, false)) return 7;
  const float reference[] = {0.f, 80.f, 203.f, 1000.f, 10000.f};
  bool ok = true;
  for (unsigned i = 0; i < 5; ++i) {
    std::printf("gray %u = %.2f nits\n", i, 80 * Half(px[4 * i]));
    for (unsigned c = 0; c < 3; ++c)
      ok &= std::abs(80 * Half(px[4 * i + c]) - reference[i]) <= reference[i] * .012f;
    ok &= Half(px[4 * i + 3]) == 1;
  }
  ok &= Half(px[20]) > 1.6f && Half(px[21]) < -.12f && Half(px[22]) < -.017f;
  auto menu = normal;
  menu.Add(-6, 6, 9, 15, 0);
  menu.Add(12, 3, 24, 21, 0);
  menu.Add(30, 6, 42, 18, 6);
  menu.Add(48, 6, 72, 18, 0);
  menu.Add(31, 2, 30, 3, 0);
  if (menu.count() != 3 || !render(overlay, menu, true)) return 8;
  for (int y = 0; y < 16; ++y) {
    for (int x = 0; x < 32; ++x) {
      const float dx = static_cast<float>(x) - 23.5f, dy = static_cast<float>(y) - 7.5f;
      const bool transparent = (x < 6 && y >= 4 && y < 10) ||
          (x >= 8 && x < 16 && y >= 2 && y < 14) || dx * dx + dy * dy <= 16;
      for (int c = 0; c < 4; ++c) {
        const unsigned i = (y * 32 + x) * 4 + c;
        ok &= overlay[i] == (transparent ? 0 : px[i]);
      }
    }
  }
  if (!ok || !render(reset, normal, true) || reset != px) return 9;
  menu.settings[2] = 1.43f;
  if (!render(boosted, menu, false)) return 10;
  // Highlight controls must leave black and diffuse white bit-identical.
  for (unsigned i = 0; i < 12; ++i) ok &= boosted[i] == px[i];
  ok &= std::abs(80 * Half(boosted[24]) - 1006.f) < 3.f;
  std::printf("highlight %.2f -> %.2f nits\n", 80 * Half(px[24]), 80 * Half(boosted[24]));
  if (!render(reset, normal, false) || reset != px) return 11;
  if (!ok) return 12;
  farlink::windows_runner::HdrSignalMeter meter;
  const auto sample = [&]() { return meter.Sample(device.Get(), context.Get(), input.Get(), 32, 16); };
  if (sample() >= 0) return 13;
  float center = -1;
  for (int i = 0; i < 100 && center < 0; ++i) {
    Sleep(2);
    center = sample();
  }
  // The 10000 nit pixel at x=4 is outside the center patch. The panel and
  // its highlight slider must not affect the signal measured in the patch.
  std::printf("center %.2f nits\n", center);
  return std::abs(center - 999.f) < 1.f ? 0 : 14;
}

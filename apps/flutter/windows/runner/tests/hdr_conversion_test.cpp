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
  desc.Width = 7;
  desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
  desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  constexpr auto gray = [](unsigned x) { return x | (x << 10) | (x << 20); };
  // PQ black, 80-nit white, 203-nit white, 1000 nits, 10000 nits, red and HUD.
  const uint32_t codes[] = {0, gray(497), gray(594), gray(769), gray(1023), 497, gray(769)};
  const D3D11_SUBRESOURCE_DATA data{codes, sizeof(codes), 0};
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
  if (!shader.Draw(device.Get(), context.Get(), input.Get(), target.Get(), 7, 1, {6, 0, 7, 1})) return 6;
  context->CopyResource(readback.Get(), output.Get());
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return 7;
  const auto* px = static_cast<const uint16_t*>(mapped.pData);
  const float reference[] = {0.f, 80.f, 203.f, 1000.f, 10000.f};
  bool ok = true;
  for (unsigned i = 0; i < 5; ++i) {
    std::printf("gray %u = %.2f nits\n", i, 80 * Half(px[4 * i]));
    for (unsigned c = 0; c < 3; ++c)
      ok &= std::abs(80 * Half(px[4 * i + c]) - reference[i]) <= reference[i] * .012f;
    ok &= Half(px[4 * i + 3]) == 1;
  }
  ok &= Half(px[20]) > 1.6f && Half(px[21]) < -.12f && Half(px[22]) < -.017f;
  ok &= Half(px[24]) == 0 && Half(px[27]) == 0;
  context->Unmap(readback.Get(), 0);
  return ok ? 0 : 8;
}

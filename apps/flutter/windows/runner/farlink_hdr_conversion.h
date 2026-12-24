// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstring>

namespace farlink::windows_runner {

// The decoder returns full-range PQ RGB10 in Rec.2020 primaries. Convert
// before scaling and composition. DWM's FP16 scRGB uses 80 nits per unit.
// A 1024-entry LUT covers every input code exactly, without three pairs
// of pow instructions for every pixel on every 4K frame.
class HdrConversion {
  template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
 public:
  bool Initialize(ID3D11Device* device) {
    static auto compile = [] {
      auto dll = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
      auto proc = dll ? GetProcAddress(dll, "D3DCompile") : nullptr;
      decltype(&D3DCompile) fn = nullptr;
      static_assert(sizeof(fn) == sizeof(proc));
      std::memcpy(&fn, &proc, sizeof(fn));
      return fn;
    }();
    if (!compile) return false;
    static constexpr char shader[] = R"hlsl(
      float4 vs(uint id : SV_VertexID) : SV_Position {
        return float4(float2((id << 1) & 2, id & 2) * float2(2, -2) + float2(-1, 1), 0, 1);
      }
      Texture2D<float4> pq : register(t0);
      Texture1D<float> eotf : register(t1);
      cbuffer Layout : register(b0) { float4 hud; };
      float4 ps(float4 p : SV_Position) : SV_Target {
        if (all(p.xy >= hud.xy) && all(p.xy < hud.zw)) return 0;
        int3 c = int3(round(pq.Load(int3(int2(p.xy), 0)).rgb * 1023.0));
        float3 wide = float3(eotf.Load(int2(c.r, 0)), eotf.Load(int2(c.g, 0)), eotf.Load(int2(c.b, 0)));
        // Negative components and values above one are valid scRGB.
        return float4(mul(float3x3(
           1.660491, -0.587641, -0.072850,
          -0.124550,  1.132900, -0.008350,
          -0.018151, -0.100579,  1.118730), wide), 1.0);
      }
    )hlsl";
    Ptr<ID3DBlob> code;
    if (FAILED(compile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0",
                       0, 0, &code, nullptr)) ||
        FAILED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs_)) ||
        FAILED(compile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps", "ps_4_0",
                       0, 0, code.ReleaseAndGetAddressOf(), nullptr)) ||
        FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &ps_)))
      return false;

    std::array<float, 1024> values{};
    for (size_t i = 0; i < values.size(); ++i) {
      const double p = std::pow(static_cast<double>(i) / 1023., 1. / 78.84375);
      const double n = std::fmax(p - 0.8359375, 0.) / (18.8515625 - 18.6875 * p);
      values[i] = static_cast<float>(125. * std::pow(n, 1. / 0.1593017578125));
    }
    D3D11_TEXTURE1D_DESC desc{};
    desc.Width = 1024;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R32_FLOAT;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{values.data(), 0, 0};
    Ptr<ID3D11Texture1D> lut;
    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = 16;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    return SUCCEEDED(device->CreateTexture1D(&desc, &data, &lut)) &&
           SUCCEEDED(device->CreateShaderResourceView(lut.Get(), nullptr, &lut_)) &&
           SUCCEEDED(device->CreateBuffer(&cb, nullptr, &layout_));
  }

  bool Draw(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* input,
            ID3D11RenderTargetView* output, UINT width, UINT height, const std::array<float, 4>& hud) {
    D3D11_TEXTURE2D_DESC source{};
    input->GetDesc(&source);
    if (source.Format != DXGI_FORMAT_R10G10B10A2_UNORM || source.Width != width ||
        source.Height != height || source.SampleDesc.Count != 1) return false;
    Ptr<ID3D11ShaderResourceView> view;
    if (FAILED(device->CreateShaderResourceView(input, nullptr, &view))) return false;
    const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs_.Get(), nullptr, 0);
    context->PSSetShader(ps_.Get(), nullptr, 0);
    if (!configured_ || hud != hud_) {
      context->UpdateSubresource(layout_.Get(), 0, nullptr, hud.data(), 0, 0);
      hud_ = hud;
      configured_ = true;
    }
    context->PSSetConstantBuffers(0, 1, layout_.GetAddressOf());
    ID3D11ShaderResourceView* views[] = {view.Get(), lut_.Get()};
    context->PSSetShaderResources(0, 2, views);
    context->OMSetRenderTargets(1, &output, nullptr);
    context->Draw(3, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    ID3D11ShaderResourceView* empty[] = {nullptr, nullptr};
    context->PSSetShaderResources(0, 2, empty);
    context->PSSetShader(nullptr, nullptr, 0);
    context->VSSetShader(nullptr, nullptr, 0);
    ID3D11Buffer* none = nullptr;
    context->PSSetConstantBuffers(0, 1, &none);
    return true;
  }

 private:
  Ptr<ID3D11VertexShader> vs_;
  Ptr<ID3D11PixelShader> ps_;
  Ptr<ID3D11ShaderResourceView> lut_;
  Ptr<ID3D11Buffer> layout_;
  std::array<float, 4> hud_{};
  bool configured_ = false;
};

}  // namespace farlink::windows_runner

// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace farlink::windows_runner {

// Physical pixels relative to the video origin. Preserve the original
// corners even when a panel straddles the edge of letterboxed video.
struct HdrLayout {
  static constexpr UINT kCapacity = 8;
  using Vec = std::array<float, 4>;
  Vec settings{1.f, 1.f, 1.f, 0.f};  // viewport width, height, gain, panel count
  std::array<Vec, kCapacity> panels{};
  std::array<Vec, kCapacity> radii{};

  UINT count() const { return static_cast<UINT>(settings[3]); }
  void Add(float left, float top, float right, float bottom, float radius) {
    const auto n = count();
    if (n >= kCapacity || left >= right || top >= bottom || right <= 0 || bottom <= 0 ||
        left >= settings[0] || top >= settings[1]) return;
    panels[n] = {left, top, right, bottom};
    radii[n][0] = std::clamp(radius, 0.f, .5f * std::min(right - left, bottom - top));
    settings[3] += 1.f;
  }
  bool operator!=(const HdrLayout& other) const {
    return settings != other.settings || panels != other.panels || radii != other.radii;
  }
};
static_assert(sizeof(HdrLayout) == 17 * 16, "HLSL layout");

inline const std::array<float, 1024>& PqToScRgb() {
  static const auto values = [] {
    std::array<float, 1024> lut{};
    for (unsigned code = 0; code < lut.size(); ++code) {
      const double p = std::pow(static_cast<double>(code) / 1023., 1. / 78.84375);
      const double n = std::fmax(p - 0.8359375, 0.) / (18.8515625 - 18.6875 * p);
      lut[code] = static_cast<float>(125. * std::pow(n, 1. / 0.1593017578125));
    }
    return lut;
  }();
  return values;
}

// Optional diagnostic, polled only by the calibration menu. Sample the PQ
// companion before compensation and DWM. Never stall a frame for a reading.
class HdrSignalMeter {
  using Clock = std::chrono::steady_clock;
 public:
  float Sample(ID3D11Device* device, ID3D11DeviceContext* context,
               ID3D11Texture2D* texture, UINT width, UINT height) {
    if (!texture || width < 16 || height < 16) return -1;
    const auto now = Clock::now();
    float center = -1;
    if (!patch_) {
      D3D11_TEXTURE2D_DESC desc{};
      desc.Width = desc.Height = 16;
      desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
      desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
      desc.Usage = D3D11_USAGE_STAGING;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &patch_))) return -1;
    } else if (now - queued_ < std::chrono::seconds(1)) {
      // Ignore a stale sample left by a previous opening of the menu.
      D3D11_MAPPED_SUBRESOURCE map{};
      const HRESULT hr = context->Map(patch_.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &map);
      if (hr == DXGI_ERROR_WAS_STILL_DRAWING) return -1;
      if (FAILED(hr)) { patch_.Reset(); return -1; }
      const auto& lut = PqToScRgb();
      for (UINT row = 0; row < 16; ++row) {
        const auto* pixels = reinterpret_cast<const uint32_t*>(
            static_cast<const uint8_t*>(map.pData) + map.RowPitch * row);
        for (UINT i = 0; i < 16; ++i) {
          const uint32_t v = pixels[i];
          const float y = .2627f * lut[v & 1023] + .6780f * lut[(v >> 10) & 1023] +
                          .0593f * lut[(v >> 20) & 1023];
          center = std::max(center, y * 80.f);
        }
      }
      context->Unmap(patch_.Get(), 0);
    }
    const UINT x = width / 2 - 8, y = height / 2 - 8;
    const D3D11_BOX box{x, y, 0, x + 16, y + 16, 1};
    context->CopySubresourceRegion(patch_.Get(), 0, 0, 0, 0, texture, 0, &box);
    context->Flush();
    queued_ = now;
    return center;
  }

 private:
  Microsoft::WRL::ComPtr<ID3D11Texture2D> patch_;
  Clock::time_point queued_{};
};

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
      cbuffer Layout : register(b0) {
        float4 settings;
        float4 panels[8];
        float4 radii[8];
      };
      float4 ps(float4 p : SV_Position) : SV_Target {
        int3 c = int3(round(pq.Load(int3(int2(p.xy), 0)).rgb * 1023.0));
        float3 wide = float3(eotf.Load(int2(c.r, 0)), eotf.Load(int2(c.g, 0)), eotf.Load(int2(c.b, 0)));
        // Unity preserves absolute PQ. Scale highlights uniformly in linear light.
        if (settings.z != 1.0) {
          float peak = max(wide.r, max(wide.g, wide.b)) * 80.0;
          wide *= lerp(1.0, settings.z, smoothstep(203.0, 700.0, peak));
        }
        // Negative components and values above one are valid scRGB.
        return float4(mul(float3x3(
           1.660491, -0.587641, -0.072850,
          -0.124550,  1.132900, -0.008350,
          -0.018151, -0.100579,  1.118730), wide), 1.0);
      }
      // Draw only the UI cutouts in a second pass, so adding more panels
      // does not add work per video pixel.
      struct Panel {
        float4 pos : SV_Position;
        float2 local : TEXCOORD0;
        nointerpolation float3 shape : TEXCOORD1;
      };
      Panel panelVs(uint id : SV_VertexID, uint instance : SV_InstanceID) {
        float4 rect = panels[instance];
        float2 corner = float2(id & 1, id >> 1);
        float2 pixel = lerp(rect.xy, rect.zw, corner);
        Panel vertex;
        vertex.pos = float4(pixel / settings.xy * float2(2,-2) + float2(-1,1), 0, 1);
        vertex.local = pixel - (rect.xy + rect.zw) * 0.5;
        vertex.shape = float3((rect.zw - rect.xy) * 0.5, radii[instance].x);
        return vertex;
      }
      float4 panelPs(Panel v) : SV_Target {
        float2 q = max(abs(v.local) - v.shape.xy + v.shape.z, 0.0);
        clip(v.shape.z * v.shape.z - dot(q,q));
        return 0;
      }
    )hlsl";
    Ptr<ID3DBlob> code;
    if (FAILED(compile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0",
                       0, 0, &code, nullptr)) ||
        FAILED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs_)) ||
        FAILED(compile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps", "ps_4_0",
                       0, 0, code.ReleaseAndGetAddressOf(), nullptr)) ||
        FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &ps_)) ||
        FAILED(compile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "panelVs", "vs_4_0",
                       0, 0, code.ReleaseAndGetAddressOf(), nullptr)) ||
        FAILED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &panel_vs_)) ||
        FAILED(compile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "panelPs", "ps_4_0",
                       0, 0, code.ReleaseAndGetAddressOf(), nullptr)) ||
        FAILED(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &panel_ps_)))
      return false;

    const auto& values = PqToScRgb();
    D3D11_TEXTURE1D_DESC desc{};
    desc.Width = 1024;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R32_FLOAT;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{values.data(), 0, 0};
    Ptr<ID3D11Texture1D> lut;
    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(HdrLayout);
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    return SUCCEEDED(device->CreateTexture1D(&desc, &data, &lut)) &&
           SUCCEEDED(device->CreateShaderResourceView(lut.Get(), nullptr, &lut_)) &&
           SUCCEEDED(device->CreateBuffer(&cb, nullptr, &layout_));
  }

  bool Draw(ID3D11Device* device, ID3D11DeviceContext* context, ID3D11Texture2D* input,
            ID3D11RenderTargetView* output, UINT width, UINT height, const HdrLayout& layout) {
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
    if (!configured_ || layout != last_) {
      context->UpdateSubresource(layout_.Get(), 0, nullptr, &layout, 0, 0);
      last_ = layout;
      configured_ = true;
    }
    context->PSSetConstantBuffers(0, 1, layout_.GetAddressOf());
    ID3D11ShaderResourceView* views[] = {view.Get(), lut_.Get()};
    context->PSSetShaderResources(0, 2, views);
    context->OMSetRenderTargets(1, &output, nullptr);
    context->Draw(3, 0);
    if (layout.count()) {
      context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      context->VSSetConstantBuffers(0, 1, layout_.GetAddressOf());
      context->VSSetShader(panel_vs_.Get(), nullptr, 0);
      context->PSSetShader(panel_ps_.Get(), nullptr, 0);
      context->DrawInstanced(4, layout.count(), 0, 0);
      ID3D11Buffer* empty_buffer = nullptr;
      context->VSSetConstantBuffers(0, 1, &empty_buffer);
      context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }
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
  Ptr<ID3D11VertexShader> vs_, panel_vs_;
  Ptr<ID3D11PixelShader> ps_, panel_ps_;
  Ptr<ID3D11ShaderResourceView> lut_;
  Ptr<ID3D11Buffer> layout_;
  HdrLayout last_{};
  bool configured_ = false;
};

}  // namespace farlink::windows_runner

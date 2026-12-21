/*
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_SCRGB_NORMALIZER_H_
#define CROSSDESK_SCRGB_NORMALIZER_H_

#include <Windows.h>
#include <d3d11.h>
#include <d3dcommon.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstring>
#include <string>

#include "hdr_color.h"
#include "rd_log.h"

namespace crossdesk {
namespace hdr_detail {

using D3DCompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR,
                                      const D3D_SHADER_MACRO*, ID3DInclude*,
                                      LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**,
                                      ID3DBlob**);

// The compiler DLL is only needed on HDR desktops, so avoid an import-time
// dependency. The module stays loaded for the process because the captured
// function pointer must remain valid.
inline D3DCompileFn LoadD3DCompile() {
  static const D3DCompileFn compile = []() -> D3DCompileFn {
    const HMODULE module = LoadLibraryExW(
        L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return nullptr;
    return reinterpret_cast<D3DCompileFn>(GetProcAddress(module, "D3DCompile"));
  }();
  return compile;
}

constexpr char kVertexShaderSource[] = R"(
float4 main(uint id : SV_VertexID, out float2 uv : TEXCOORD0) : SV_Position {
  uv = float2((id << 1) & 2, id & 2);
  return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
)";

// scRGB (linear BT.709) to sRGB BGRA8. SDR white sits at inverse_sdr_white
// below 1.0 on HDR outputs; on display-referred Advanced Color SDR outputs the
// scale is unity.
//
// Confirmed HDR output additionally enables a continuous shoulder above 0.75
// normalized max RGB. HDR games place diffuse white and highlights above SDR
// white, so hard clipping would collapse distinct bright detail into 255.
// The shoulder scales RGB together to preserve hue, is monotonic, and is
// bounded below 1.0 so brighter finite peaks remain ordered instead of all
// hitting the same endpoint. Tradeoff: SDR white in HDR mode maps near 240/255
// rather than 255 to create highlight headroom, and this is a display-agnostic
// normalization, not mastering-metadata-aware tone mapping. Advanced Color
// SDR keeps the plain sRGB transfer with normal clipping.
constexpr char kPixelShaderSource[] = R"(
Texture2D<float4> source : register(t0);
SamplerState linear_clamp : register(s0);
cbuffer Params : register(b0) {
  float inverse_sdr_white;
  float highlight_rolloff;
  float hdr10;
  float resized;
};
static const float knee = 0.75;
float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  // Interpolate linear light, before the nonlinear shoulder and transfer.
  float3 sc;
  [branch] if (resized > 0.5) sc = source.SampleLevel(linear_clamp, uv, 0).rgb;
  else sc = source.Load(int3(position.xy, 0)).rgb;
  if (hdr10 > 0.5) {
    // scRGB is linear BT.709 at 80 nit/unit, including negative components
    // for wide-gamut colors. Change primaries before clamping or applying PQ.
    float3 wide = mul(float3x3(0.627404, 0.329283, 0.043313,
                               0.069097, 0.919540, 0.011363,
                               0.016391, 0.088013, 0.895596), sc);
    // The host's SDR brightness slider is already baked into scRGB. For
    // desktop viewers scale the entire diffuse range together, then return
    // smoothly to the original HDR peaks. Never clamp channels separately.
    if (hdr10 > 1.5) {
      float gain = min(1.0, (203.0 / 80.0) * inverse_sdr_white);
      float peak = max(sc.r, max(sc.g, sc.b));
      float diffuse = 1.0 / inverse_sdr_white;
      wide *= lerp(gain, 1.0, smoothstep(diffuse, max(12.5, diffuse * 2.0), peak));
    }
    float3 lm = pow(saturate(wide * (80.0 / 10000.0)), 0.1593017578125);
    float3 pq = pow((0.8359375 + 18.8515625 * lm) / (1.0 + 18.6875 * lm), 78.84375);
    float y = dot(pq, float3(0.2627, 0.6780, 0.0593));
    return float4(y, (pq.b - y) / 1.8814 + 512.0 / 1023.0,
                     (pq.r - y) / 1.4746 + 512.0 / 1023.0, 1.0);
  }
  float3 rgb = max(sc * inverse_sdr_white, 0.0);
  if (highlight_rolloff > 0.5) {
    float peak = max(rgb.r, max(rgb.g, rgb.b));
    if (peak > knee) {
      float over = peak - knee;
      float mapped = knee + (1.0 - knee) * over / (over + (1.0 - knee));
      rgb *= mapped / peak;
    }
  }
  rgb = saturate(rgb);
  float3 low = rgb * 12.92;
  float3 high = 1.055 * pow(rgb, 1.0 / 2.4) - 0.055;
  return float4(lerp(high, low, step(rgb, 0.0031308)), 1.0);
}
)";

struct ShaderConstants {
  float inverse_sdr_white;
  float highlight_rolloff;
  float hdr10;
  float resized;
};
static_assert(sizeof(ShaderConstants) == 16, "constant buffer layout");

}  // namespace hdr_detail

// Convert on the capture device to SDR BGRA8 or packed HDR10 Y/Cb/Cr.
// The returned texture stays valid until the next Convert() call and is owned
// by this object. Bound the render target before tone mapping and readback.
class ScRgbNormalizer {
 public:
  explicit ScRgbNormalizer(ID3D11Device* device) : device_(device) {
    if (device_) device_->GetImmediateContext(context_.GetAddressOf());
  }

  ScRgbNormalizer(const ScRgbNormalizer&) = delete;
  ScRgbNormalizer& operator=(const ScRgbNormalizer&) = delete;

  bool Initialize() {
    if (failed_) return false;
    if (initialized_) return true;
    if (!device_ || !context_) return false;
    compile_ = hdr_detail::LoadD3DCompile();
    if (!compile_) {
      Disable("d3dcompiler_47.dll is unavailable");
      return false;
    }
    Microsoft::WRL::ComPtr<ID3DBlob> vertex_code;
    Microsoft::WRL::ComPtr<ID3DBlob> pixel_code;
    if (!Compile(hdr_detail::kVertexShaderSource, "main", "vs_4_0",
                 vertex_code.GetAddressOf()) ||
        !Compile(hdr_detail::kPixelShaderSource, "main", "ps_4_0",
                 pixel_code.GetAddressOf())) {
      Disable("shader compilation failed");
      return false;
    }
    if (FAILED(device_->CreateVertexShader(
            vertex_code->GetBufferPointer(), vertex_code->GetBufferSize(),
            nullptr, vertex_shader_.GetAddressOf())) ||
        FAILED(device_->CreatePixelShader(
            pixel_code->GetBufferPointer(), pixel_code->GetBufferSize(),
            nullptr, pixel_shader_.GetAddressOf()))) {
      Disable("shader creation failed");
      return false;
    }
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxAnisotropy = 1;
    if (FAILED(device_->CreateSamplerState(&sampler, &sampler_))) {
      Disable("linear sampler creation failed");
      return false;
    }
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = sizeof(hdr_detail::ShaderConstants);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device_->CreateBuffer(&desc, nullptr,
                                     constants_.GetAddressOf()))) {
      Disable("constant buffer creation failed");
      return false;
    }
    initialized_ = true;
    return true;
  }

  bool available() const { return initialized_; }

  ID3D11Texture2D* Convert(ID3D11Texture2D* source,
                           const SdrNormalization& normalization, bool hdr10 = false,
                           int short_edge = 0, bool desktop_hdr_mapping = false) {
    if (!source || !normalization.normalize || !Initialize()) return nullptr;
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT ||
        desc.SampleDesc.Count != 1) {
      return nullptr;
    }
    const auto format = hdr10 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
    const auto [width, height] = CaptureExtentForShortEdge(desc.Width, desc.Height, short_edge);
    if (!EnsureTarget(width, height, format) || !EnsureSource(source)) {
      return nullptr;
    }

    hdr_detail::ShaderConstants constants{};
    constants.hdr10 = hdr10 ? (desktop_hdr_mapping ? 2.0f : 1.0f) : 0.0f;
    constants.resized = width != desc.Width || height != desc.Height ? 1.0f : 0.0f;
    constants.inverse_sdr_white =
        1.0f / (normalization.sdr_white_scale > 0.0f
                    ? normalization.sdr_white_scale
                    : 1.0f);
    constants.highlight_rolloff =
        normalization.highlight_rolloff ? 1.0f : 0.0f;
    context_->UpdateSubresource(constants_.Get(), 0, nullptr, &constants, 0, 0);

    const D3D11_VIEWPORT viewport{
        0.0f, 0.0f, static_cast<float>(width),
        static_cast<float>(height), 0.0f, 1.0f};
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(vertex_shader_.Get(), nullptr, 0);
    context_->PSSetShader(pixel_shader_.Get(), nullptr, 0);
    context_->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    context_->PSSetShaderResources(0, 1, source_view_.GetAddressOf());
    context_->RSSetViewports(1, &viewport);
    context_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
    context_->Draw(3, 0);

    // Release the source binding before the duplicate/recreated desktop
    // texture and the encoder-visible target can be reused. Dropping the
    // view also releases a frame-pool surface as soon as its copy is done.
    ID3D11ShaderResourceView* no_srv = nullptr;
    context_->PSSetShaderResources(0, 1, &no_srv);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->VSSetShader(nullptr, nullptr, 0);
    context_->PSSetShader(nullptr, nullptr, 0);
    source_view_.Reset();
    return target_.Get();
  }

 private:
  bool Compile(const char* source, const char* entry, const char* target,
               ID3DBlob** blob) {
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    const HRESULT result = compile_(
        source, std::strlen(source), nullptr, nullptr, nullptr, entry, target,
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, blob, errors.GetAddressOf());
    if (FAILED(result)) {
      std::string message("no compiler output");
      if (errors) {
        message.assign(
            static_cast<const char*>(errors->GetBufferPointer()),
            errors->GetBufferSize());
      }
      LOG_WARN("HDR: {} shader compilation failed ({:#x}): {}", target,
               static_cast<unsigned>(result), message);
      return false;
    }
    return true;
  }

  bool EnsureTarget(UINT width, UINT height, DXGI_FORMAT format) {
    if (target_ && target_width_ == width && target_height_ == height && target_format_ == format) {
      return true;
    }
    target_.Reset();
    rtv_.Reset();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr,
                                        target_.GetAddressOf())) ||
        FAILED(device_->CreateRenderTargetView(target_.Get(), nullptr,
                                               rtv_.GetAddressOf()))) {
      Disable("capture render target creation failed");
      return false;
    }
    target_width_ = width;
    target_format_ = format;
    target_height_ = height;
    return true;
  }

  bool EnsureSource(ID3D11Texture2D* source) {
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    // Frame-pool surfaces may lack D3D11_BIND_SHADER_RESOURCE even though
    // they can be copied. Only try a direct view when the resource declares
    // support, and remember a failed attempt so the copy path is stable.
    if (!copy_only_ && (desc.BindFlags & D3D11_BIND_SHADER_RESOURCE)) {
      if (SUCCEEDED(device_->CreateShaderResourceView(
              source, nullptr, source_view_.ReleaseAndGetAddressOf()))) {
        return true;
      }
      copy_only_ = true;
    }

    D3D11_TEXTURE2D_DESC existing{};
    if (source_copy_) source_copy_->GetDesc(&existing);
    if (!source_copy_ || existing.Width != desc.Width ||
        existing.Height != desc.Height || existing.Format != desc.Format) {
      source_copy_.Reset();
      copy_view_.Reset();
      desc.Usage = D3D11_USAGE_DEFAULT;
      desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      desc.CPUAccessFlags = 0;
      desc.MiscFlags = 0;
      if (FAILED(device_->CreateTexture2D(&desc, nullptr,
                                          source_copy_.GetAddressOf()))) {
        Disable("FP16 copy texture creation failed");
        return false;
      }
      if (FAILED(device_->CreateShaderResourceView(
              source_copy_.Get(), nullptr, copy_view_.GetAddressOf()))) {
        Disable("FP16 copy shader resource view creation failed");
        return false;
      }
    }
    context_->CopyResource(source_copy_.Get(), source);
    source_view_ = copy_view_;
    return true;
  }

  void Disable(const char* reason) {
    if (!failed_) LOG_WARN("HDR: scRGB normalization unavailable: {}", reason);
    failed_ = true;
  }

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_shader_;
  Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_shader_;
  Microsoft::WRL::ComPtr<ID3D11Buffer> constants_;
  Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> target_;
  Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv_;
  // View for the current draw only; releasing it drops any frame-pool
  // surface reference immediately.
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> source_view_;
  // WGC frame-pool surfaces can reject shader-resource views; render from a
  // private copy in that case and cache the copy's view.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> source_copy_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> copy_view_;
  DXGI_FORMAT target_format_ = DXGI_FORMAT_UNKNOWN;
  UINT target_width_ = 0;
  UINT target_height_ = 0;
  hdr_detail::D3DCompileFn compile_ = nullptr;
  bool initialized_ = false;
  bool failed_ = false;
  bool copy_only_ = false;
};

}  // namespace crossdesk

#endif  // CROSSDESK_SCRGB_NORMALIZER_H_

#pragma once

#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <mutex>
#include "farlink_hdr_conversion.h"

namespace farlink::windows_runner {

// Flutter's external Windows texture is BGRA8 only. Put the PQ companion on
// a separate, input-transparent composition plane, in the same client rect.
// The normal texture remains underneath for menus and SDR fallback.
class HdrPresenter {
  template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
  static constexpr auto kLinear = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
  static constexpr auto kPq = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
 public:
  // UI thread. Never call a window API while holding the decoder lock.
  int Layout(HWND window, RECT bounds, bool visible, RECT hud) {
    const auto monitor = window ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) : nullptr;
    const bool available = monitor && SupportsHdr(monitor);
    std::lock_guard lock(mutex_);
    if (window_ != window || !available) {
      Reset();
      window_ = available ? window : nullptr;
    }
    if (!available) return -1;
    hud_ = hud;
    visible = visible && !IsRectEmpty(&bounds);
    if (visible != visible_ || !EqualRect(&bounds, &bounds_)) {
      visible_ = visible;
      bounds_ = bounds;
      if (visual_ && !ApplyLayout()) Reset();
    }
    // A successful Present to a detached swap chain proves nothing about
    // what the user is seeing. Only acknowledge a committed, visible plane.
    return visible_ && presented_ ? 1 : 0;
  }

  void Clear() {
    std::lock_guard lock(mutex_);
    Reset();
    window_ = nullptr;
  }

  // The paired RGB10 texture and swap chain belong to the same D3D11 device.
  // Submit conversion on its immediate context before returning the decoder lease.
  void Present(ID3D11Device* device, ID3D11Texture2D* texture, UINT width, UINT height) {
    std::lock_guard lock(mutex_);
    if (!window_ || !visible_ || !device || !texture || !width || !height) return;
    if (source_.Get() != device || width != width_ || height != height_) {
      Reset();
      if (!Create(device, width, height)) { Reset(); return; }
    }
    std::array<float, 4> cutout{};
    RECT overlap{};
    if (IntersectRect(&overlap, &hud_, &bounds_)) {
      const float sx = static_cast<float>(width) / static_cast<float>(bounds_.right - bounds_.left);
      const float sy = static_cast<float>(height) / static_cast<float>(bounds_.bottom - bounds_.top);
      cutout = {static_cast<float>(overlap.left - bounds_.left) * sx,
                static_cast<float>(overlap.top - bounds_.top) * sy,
                static_cast<float>(overlap.right - bounds_.left) * sx,
                static_cast<float>(overlap.bottom - bounds_.top) * sy};
    }
    if (!conversion_.Draw(device, context_.Get(), texture, output_.Get(), width, height, cutout)) {
      Reset();
      return;
    }
    const HRESULT result = chain_->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) return;
    if (result != S_OK) { Reset(); return; }
    if (!presented_) {
      presented_ = true;
      if (!ApplyLayout()) Reset();
    }
  }

 private:
  static bool SupportsHdr(HMONITOR monitor) {
    Ptr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    for (UINT a = 0; ; ++a) {
      Ptr<IDXGIAdapter1> adapter;
      if (FAILED(factory->EnumAdapters1(a, &adapter))) return false;
      for (UINT n = 0; ; ++n) {
        Ptr<IDXGIOutput> output;
        if (FAILED(adapter->EnumOutputs(n, &output))) break;
        Ptr<IDXGIOutput6> advanced;
        DXGI_OUTPUT_DESC1 d{};
        if (SUCCEEDED(output.As(&advanced)) && SUCCEEDED(advanced->GetDesc1(&d)) && d.Monitor == monitor)
          return d.ColorSpace == kPq || d.ColorSpace == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
      }
    }
  }
  bool Create(ID3D11Device* device, UINT width, UINT height) {
    Ptr<IDXGIDevice> dxgi;
    Ptr<IDXGIAdapter> adapter;
    Ptr<IDXGIFactory2> factory;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) return false;
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = width;
    d.Height = height;
    d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    d.Scaling = DXGI_SCALING_STRETCH;
    d.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    Ptr<IDXGISwapChain1> chain;
    Ptr<ID3D11Texture2D> buffer;
    UINT support = 0;
    if (FAILED(factory->CreateSwapChainForComposition(device, &d, nullptr, &chain)) ||
        FAILED(chain.As(&chain_)) || FAILED(chain_->CheckColorSpaceSupport(kLinear, &support)) ||
        !(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) ||
        FAILED(chain_->SetColorSpace1(kLinear)) ||
        FAILED(chain_->GetBuffer(0, IID_PPV_ARGS(&buffer))) ||
        FAILED(device->CreateRenderTargetView(buffer.Get(), nullptr, &output_)) ||
        !conversion_.Initialize(device) ||
        FAILED(DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&composition_))) ||
        FAILED(composition_->CreateTargetForHwnd(window_, TRUE, &target_)) ||
        FAILED(composition_->CreateVisual(&visual_)) || FAILED(visual_->SetContent(chain_.Get()))) return false;
    source_ = device;
    device->GetImmediateContext(&context_);
    width_ = width;
    height_ = height;
    return true;
  }
  bool ApplyLayout() {
    D2D_MATRIX_3X2_F transform{};
    transform._11 = static_cast<float>(bounds_.right - bounds_.left) / width_;
    transform._22 = static_cast<float>(bounds_.bottom - bounds_.top) / height_;
    transform._31 = static_cast<float>(bounds_.left);
    transform._32 = static_cast<float>(bounds_.top);
    return SUCCEEDED(visual_->SetTransform(transform)) &&
           SUCCEEDED(target_->SetRoot(visible_ && presented_ ? visual_.Get() : nullptr)) &&
           SUCCEEDED(composition_->Commit());
  }
  void Reset() {
    if (target_) { target_->SetRoot(nullptr); composition_->Commit(); }
    target_.Reset();
    visual_.Reset();
    composition_.Reset();
    output_.Reset();
    conversion_ = HdrConversion{};
    chain_.Reset();
    context_.Reset();
    source_.Reset();
    presented_ = false;
  }
  std::mutex mutex_;
  HWND window_ = nullptr;
  RECT bounds_{}, hud_{};
  HdrConversion conversion_;
  Ptr<ID3D11RenderTargetView> output_;
  bool visible_ = false, presented_ = false;
  UINT width_ = 0, height_ = 0;
  Ptr<ID3D11Device> source_;
  Ptr<ID3D11DeviceContext> context_;
  Ptr<IDXGISwapChain3> chain_;
  Ptr<IDCompositionDevice> composition_;
  Ptr<IDCompositionTarget> target_;
  Ptr<IDCompositionVisual> visual_;
};

}  // namespace farlink::windows_runner

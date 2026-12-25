#pragma once

#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <chrono>
#include <memory>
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
  struct Levels {
    float center = -1, peak = 0, full_frame = 0;
  };

  // UI thread. Never call a window API while holding the decoder lock.
  int Layout(HWND window, RECT bounds, bool visible, const HdrLayout& layout, bool& redraw) {
    const auto monitor = window ? MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) : nullptr;
    // Do not enumerate adapters for every hover, drag or slider tick.
    const auto now = std::chrono::steady_clock::now();
    if (monitor != monitor_ || now >= next_probe_) {
      monitor_ = monitor;
      display_ = {};
      supported_ = monitor && SupportsHdr(monitor, display_);
      next_probe_ = now + std::chrono::seconds(1);
    }
    const bool available = supported_;
    std::lock_guard lock(mutex_);
    if (window_ != window || !available) {
      Reset();
      window_ = available ? window : nullptr;
    }
    if (!available) return -1;
    visible = visible && !IsRectEmpty(&bounds);
    if (layout != layout_ || visible != visible_) dirty_ = true;
    layout_ = layout;
    if (visible != visible_ || !EqualRect(&bounds, &bounds_)) {
      visible_ = visible;
      bounds_ = bounds;
      if (visual_ && !ApplyLayout()) Reset();
    }
    redraw = dirty_ && visible_ && last_texture_;
    // A successful Present to a detached swap chain proves nothing about
    // what the user is seeing. Only acknowledge a committed, visible plane.
    return visible_ && presented_ ? 1 : 0;
  }

  void Clear() {
    std::lock_guard lock(mutex_);
    Reset();
    window_ = nullptr;
  }

  // Keep only the newest decoder slot. AddRef on the D3D texture alone
  // would not prevent the pool from overwriting it on a static-screen redraw.
  void Present(ID3D11Device* device, ID3D11Texture2D* texture, UINT width, UINT height,
               void* owner, void (*retain)(void*), void (*release)(void*)) {
    std::lock_guard lock(mutex_);
    if (!window_ || !device || !texture || !width || !height) return;
    if (source_.Get() != device || width != width_ || height != height_) {
      Reset();
      if (!Create(device, width, height)) { Reset(); return; }
    }
    retain(owner);
    last_lease_ = {owner, release};
    last_texture_ = texture;
    if (visible_) Draw(false);
  }

  // Run on the existing worker, never wait for the remote screen to change.
  // If a live frame has already applied this layout there is nothing to do.
  bool Redraw() {
    std::lock_guard lock(mutex_);
    if (!visible_ || !dirty_ || !last_texture_) return false;
    Draw(true);
    return dirty_ && last_texture_;
  }

  Levels Luminance() {
    Levels levels{-1, display_.MaxLuminance, display_.MaxFullFrameLuminance};
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (lock && visible_ && presented_) {
      levels.center = meter_.Sample(source_.Get(), context_.Get(), last_texture_, width_, height_);
    }
    return levels;
  }

 private:
  void Draw(bool redraw) {
    // The HEVC device enables ID3D10Multithread protection. Record UI-only
    // redraws as one command list so they cannot interleave pipeline state
    // changes with a decoder Y410 -> PQ pass on the immediate context.
    if (redraw && !deferred_ && FAILED(source_->CreateDeferredContext(0, &deferred_))) {
      dirty_ = false;  // Wait for the next frame on devices without deferred contexts.
      return;
    }
    if (!conversion_.Draw(source_.Get(), redraw ? deferred_.Get() : context_.Get(),
                          last_texture_, output_.Get(), width_, height_, layout_)) {
      Reset();
      return;
    }
    if (redraw) {
      Ptr<ID3D11CommandList> commands;
      if (FAILED(deferred_->FinishCommandList(FALSE, &commands))) { Reset(); return; }
      context_->ExecuteCommandList(commands.Get(), TRUE);
    }
    const HRESULT result = chain_->Present(0, DXGI_PRESENT_DO_NOT_WAIT);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) return;
    if (result != S_OK) { Reset(); return; }
    dirty_ = false;
    if (!presented_) {
      presented_ = true;
      if (!ApplyLayout()) Reset();
    }
  }

  static bool SupportsHdr(HMONITOR monitor, DXGI_OUTPUT_DESC1& display) {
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
        if (SUCCEEDED(output.As(&advanced)) && SUCCEEDED(advanced->GetDesc1(&d)) && d.Monitor == monitor) {
          display = d;
          return d.ColorSpace == kPq || d.ColorSpace == DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
        }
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
    last_texture_ = nullptr;
    last_lease_.reset();
    meter_ = HdrSignalMeter{};
    deferred_.Reset();
    output_.Reset();
    conversion_ = HdrConversion{};
    chain_.Reset();
    context_.Reset();
    source_.Reset();
    presented_ = false;
  }
  std::mutex mutex_;
  HWND window_ = nullptr;
  RECT bounds_{};
  // Monitor probing and Luminance() are UI-thread-only.
  HMONITOR monitor_ = nullptr;
  std::chrono::steady_clock::time_point next_probe_{};
  DXGI_OUTPUT_DESC1 display_{};
  bool supported_ = false, dirty_ = false;
  HdrLayout layout_{};
  std::unique_ptr<void, void (*)(void*)> last_lease_{nullptr, nullptr};
  ID3D11Texture2D* last_texture_ = nullptr;
  HdrSignalMeter meter_;
  Ptr<ID3D11DeviceContext> deferred_;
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

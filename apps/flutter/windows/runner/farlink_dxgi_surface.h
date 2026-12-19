#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <memory>

#include "farlink_core.h"

namespace farlink::windows_runner {

// A shared handle does not own the texture. Pin the decoder pool slot (or the
// upload slot for CPU frames) through Flutter's use of the surface, not merely
// through the call to MarkTextureFrameAvailable.
struct DxgiSurface {
  struct Upload {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    HANDLE handle = nullptr;
    UINT width = 0, height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  };
  std::shared_ptr<Upload> upload;
  std::unique_ptr<void, void (*)(void*)> lease{nullptr, nullptr};
  Microsoft::WRL::ComPtr<IDXGIDevice2> producer;
  HANDLE handle = nullptr;
  UINT width = 0, height = 0;
};

class DxgiPresenter {
 public:
  ~DxgiPresenter() { if (ready_) CloseHandle(ready_); }

  bool Initialize(IDXGIAdapter* adapter) {
    if (!adapter || FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
          D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
          &device_, nullptr, &context_)) || FAILED(device_.As(&upload_device_))) return false;
    ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ready_) return false;
    // Flutter's texture type cannot be changed after registration. Check the
    // CPU upload path too, since sessions can switch codecs mid-stream.
    return Allocate(2, 2, DXGI_FORMAT_B8G8R8A8_UNORM) && Wait(upload_device_.Get());
  }

  // Called serially by the producer. Probe sharing on the actual engine
  // adapter when the decoder changes; cross-adapter sessions use CPU upload.
  bool Import(const FarlinkD3D11Frame& frame, DxgiSurface& out) {
    if (disabled_.load(std::memory_order_relaxed)) return false;
    auto* device = static_cast<ID3D11Device*>(frame.device);
    if (source_.Get() != device) {
      source_ = device;
      source_dxgi_.Reset();
      Microsoft::WRL::ComPtr<ID3D11Texture2D> opened;
      if (FAILED(device_->OpenSharedResource(frame.shared_handle, IID_PPV_ARGS(&opened))) ||
          FAILED(source_.As(&source_dxgi_))) return false;
    }
    if (!source_dxgi_) return false;
    frame.retain(frame.owner);
    out.lease = {frame.owner, frame.release};
    out.producer = source_dxgi_;
    out.handle = frame.shared_handle;
    out.width = frame.width;
    out.height = frame.height;
    return true;
  }

  // The worker alone touches the upload context and waits for GPU writes.
  // The decoder and Flutter raster thread both remain free to run.
  bool Finish(const DxgiSurface& frame) {
    if (Wait(frame.producer.Get())) return true;
    disabled_.store(true, std::memory_order_relaxed);
    return false;
  }

  bool Upload(const uint8_t* pixels, UINT width, UINT height, bool bgra, DxgiSurface& out) {
    const auto format = bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    for (auto& slot : uploads_) {
      if (slot && slot.use_count() != 1) continue;
      if (!slot || slot->width != width || slot->height != height || slot->format != format) {
        slot = Allocate(width, height, format);
        if (!slot) return false;
      }
      context_->UpdateSubresource(slot->texture.Get(), 0, nullptr, pixels, width * 4, 0);
      context_->Flush();
      if (!Wait(upload_device_.Get())) return false;
      out.upload = slot;
      out.width = width;
      out.height = height;
      out.handle = slot->handle;
      return true;
    }
    return false;
  }

 private:
  bool Wait(IDXGIDevice2* device) {
    if (!ready_) ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ready_ || FAILED(device->EnqueueSetEvent(ready_))) return false;
    if (WaitForSingleObject(ready_, 250) == WAIT_OBJECT_0) return true;
    // A late signal must never satisfy a different frame's wait.
    CloseHandle(ready_);
    ready_ = nullptr;
    return false;
  }

  std::shared_ptr<DxgiSurface::Upload> Allocate(UINT width, UINT height, DXGI_FORMAT format) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    auto slot = std::make_shared<DxgiSurface::Upload>();
    Microsoft::WRL::ComPtr<IDXGIResource> resource;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &slot->texture)) ||
        FAILED(slot->texture.As(&resource)) || FAILED(resource->GetSharedHandle(&slot->handle)) ||
        !slot->handle) return nullptr;
    slot->width = width;
    slot->height = height;
    slot->format = format;
    return slot;
  }

  HANDLE ready_ = nullptr;
  std::atomic<bool> disabled_{false};
  Microsoft::WRL::ComPtr<ID3D11Device> device_, source_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<IDXGIDevice2> upload_device_, source_dxgi_;
  std::array<std::shared_ptr<DxgiSurface::Upload>, 4> uploads_{};
};
}  // namespace farlink::windows_runner

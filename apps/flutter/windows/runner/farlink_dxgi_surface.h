#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_map>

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

  bool CanQueueWith(const DxgiSurface& other) const {
    return producer && producer.Get() == other.producer.Get() &&
           width == other.width && height == other.height;
  }
};

class DxgiPresenter {
 public:
  ~DxgiPresenter() {
    if (ready_) CloseHandle(ready_);
    if (present_ready_) CloseHandle(present_ready_);
  }

  bool Initialize(IDXGIAdapter* adapter) {
    if (!adapter || FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
          D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
          &device_, nullptr, &context_)) || FAILED(device_.As(&upload_device_))) return false;
    ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    present_ready_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ready_ || !present_ready_) return false;
    // Flutter's texture type cannot be changed after registration. Check the
    // CPU upload path too, since sessions can switch codecs mid-stream.
    return Allocate(2, 2, DXGI_FORMAT_B8G8R8A8_UNORM) &&
           WaitEvent(upload_device_.Get(), ready_);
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
      std::lock_guard lock(context_mutex_);
      opened_sources_.clear();
      opened_sources_[frame.shared_handle] = std::move(opened);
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

  // The worker waits for the decoder GPU writes on its own event without
  // taking context_mutex_, keeping both decoder and raster threads unblocked.
  bool Finish(const DxgiSurface& frame) {
    if (WaitEvent(frame.producer.Get(), ready_)) return true;
    disabled_.store(true, std::memory_order_relaxed);
    return false;
  }

  bool Upload(const uint8_t* pixels, UINT width, UINT height, bool bgra, DxgiSurface& out) {
    const auto format = bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    std::lock_guard lock(context_mutex_);
    for (auto& slot : uploads_) {
      if (slot && slot.use_count() != 1) continue;
      if (!slot || slot->width != width || slot->height != height || slot->format != format) {
        slot = Allocate(width, height, format);
        if (!slot) return false;
      }
      context_->UpdateSubresource(slot->texture.Get(), 0, nullptr, pixels, width * 4, 0);
      context_->Flush();
      if (!WaitEvent(upload_device_.Get(), ready_)) return false;
      out.upload = slot;
      out.width = width;
      out.height = height;
      out.handle = slot->handle;
      return true;
    }
    return false;
  }

  // Called on Flutter's raster thread immediately before ANGLE samples the
  // external texture. Copies the ready frame into ONE persistent shared
  // presentation texture so Flutter's ExternalTextureD3d keeps its bound
  // EGL surface alive (avoiding per-frame eglDestroySurface + OpenSharedResource
  // + eglCreatePbufferFromClientBuffer churn that caps 120/144Hz rendering).
  bool PresentToStable(const DxgiSurface& frame, HANDLE* out_handle,
                       DXGI_FORMAT* out_format) {
    if (!out_handle || !out_format || !frame.handle || !frame.width || !frame.height) {
      return false;
    }
    const DXGI_FORMAT format = frame.upload
        ? frame.upload->format
        : DXGI_FORMAT_B8G8R8A8_UNORM;
    std::lock_guard lock(context_mutex_);
    if (!present_ || present_->width != frame.width ||
        present_->height != frame.height || present_->format != format) {
      // OpenSharedResource retains the allocation even after a decoder
      // pool is retired. Do not pin its full 4K slots across size changes.
      opened_sources_.clear();
      present_ = Allocate(frame.width, frame.height, format);
      if (!present_) return false;
    }
    ID3D11Texture2D* src = nullptr;
    if (frame.upload) {
      src = frame.upload->texture.Get();
    } else {
      auto it = opened_sources_.find(frame.handle);
      if (it == opened_sources_.end()) {
        if (opened_sources_.size() >= 16) opened_sources_.clear();
        Microsoft::WRL::ComPtr<ID3D11Texture2D> opened;
        if (FAILED(device_->OpenSharedResource(frame.handle, IID_PPV_ARGS(&opened))) ||
            !opened) {
          return false;
        }
        src = opened.Get();
        opened_sources_.emplace(frame.handle, std::move(opened));
      } else {
        src = it->second.Get();
      }
    }
    if (!src) return false;
    context_->CopyResource(present_->texture.Get(), src);
    context_->Flush();
    if (!WaitEvent(upload_device_.Get(), present_ready_)) return false;
    *out_handle = present_->handle;
    *out_format = present_->format;
    return true;
  }

 private:
  static bool WaitEvent(IDXGIDevice2* device, HANDLE& event) {
    if (!device) return false;
    if (!event) event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event || FAILED(device->EnqueueSetEvent(event))) return false;
    if (WaitForSingleObject(event, 250) == WAIT_OBJECT_0) return true;
    // A late signal must never satisfy a different frame's wait.
    CloseHandle(event);
    event = nullptr;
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
  HANDLE present_ready_ = nullptr;
  std::atomic<bool> disabled_{false};
  std::mutex context_mutex_;
  Microsoft::WRL::ComPtr<ID3D11Device> device_, source_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<IDXGIDevice2> upload_device_, source_dxgi_;
  std::array<std::shared_ptr<DxgiSurface::Upload>, 4> uploads_{};
  std::shared_ptr<DxgiSurface::Upload> present_;
  std::unordered_map<HANDLE, Microsoft::WRL::ComPtr<ID3D11Texture2D>> opened_sources_;
};
}  // namespace farlink::windows_runner

#pragma once

#include <d3d11.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdint>
#include <limits>
#include <vector>

#include "farlink_dxgi_surface.h"
#include "farlink_remote_frame.h"

namespace farlink::windows_runner {

// The raster mailbox consumes its entries. Keep an independent lease on
// just the latest published slot, without copying pixels or the mutable
// presentation texture. A shared handle alone cannot prevent pool reuse.
struct VideoSurface : DxgiSurface {
  void (*retain)(void*) = nullptr;

  VideoSurface Pin() const {
    VideoSurface pin;
    if (upload) {
      pin.upload = upload;
    } else if (lease && retain) {
      retain(lease.get());
      pin.lease = {lease.get(), lease.get_deleter()};
      pin.retain = retain;
    } else {
      return {};
    }
    pin.handle = handle;
    pin.width = width;
    pin.height = height;
    return pin;
  }
};

namespace remote_jpeg {

using Microsoft::WRL::ComPtr;

// Only open the pinned, already completed decoder/upload surface. Use a
// private immediate context so readback never races with Flutter's raster
// copy or holds the presenter's context lock during a GPU wait.
inline ComPtr<IWICBitmap> ReadSurface(IWICImagingFactory* factory,
                                     IDXGIAdapter* adapter, HANDLE handle,
                                     UINT width, UINT height) {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<ID3D11Texture2D> source, staging;
  if (!adapter || !handle || !width || !height ||
      FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                               D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                               D3D11_SDK_VERSION, &device, nullptr, &context)) ||
      FAILED(device->OpenSharedResource(handle, IID_PPV_ARGS(&source)))) return {};

  D3D11_TEXTURE2D_DESC desc{};
  source->GetDesc(&desc);
  if (desc.Width != width || desc.Height != height || desc.MipLevels != 1 ||
      desc.ArraySize != 1 || desc.SampleDesc.Count != 1 ||
      (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
       desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)) return {};
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = desc.MiscFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return {};
  context->CopyResource(staging.Get(), source.Get());
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return {};
  const auto& format = desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM
      ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat32bppRGBA;
  ComPtr<IWICBitmap> bitmap;
  if (mapped.pData && mapped.RowPitch >= width * 4 &&
      mapped.RowPitch <= std::numeric_limits<UINT>::max() / height) {
    // CreateBitmapFromMemory copies the rows, including non-tight GPU pitch.
    if (FAILED(factory->CreateBitmapFromMemory(
            width, height, format, mapped.RowPitch, mapped.RowPitch * height,
            static_cast<BYTE*>(mapped.pData), &bitmap))) bitmap.Reset();
  }
  context->Unmap(staging.Get(), 0);
  return bitmap;
}

inline std::vector<uint8_t> Encode(IWICImagingFactory* factory, IWICBitmap* bitmap,
                                   RemoteFrameSize output) {
  UINT width = 0, height = 0;
  if (!bitmap || FAILED(bitmap->GetSize(&width, &height)) ||
      !output.width || !output.height) return {};
  IWICBitmapSource* source = bitmap;
  ComPtr<IWICBitmapScaler> scaler;
  if (width != output.width || height != output.height) {
    if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(bitmap, output.width, output.height,
                                  WICBitmapInterpolationModeFant))) return {};
    source = scaler.Get();
  }

  ComPtr<IWICBitmapSource> bgr;
  ComPtr<IStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
  if (FAILED(WICConvertBitmapSource(format, source, &bgr)) ||
      FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
      FAILED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) ||
      FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
      FAILED(encoder->CreateNewFrame(&frame, nullptr)) ||
      FAILED(frame->Initialize(nullptr)) ||
      FAILED(frame->SetSize(output.width, output.height)) ||
      FAILED(frame->SetPixelFormat(&format)) || format != GUID_WICPixelFormat24bppBGR ||
      FAILED(frame->WriteSource(bgr.Get(), nullptr)) ||
      FAILED(frame->Commit()) || FAILED(encoder->Commit())) return {};

  STATSTG stat{};
  if (FAILED(stream->Stat(&stat, STATFLAG_NONAME)) || stat.cbSize.HighPart ||
      !stat.cbSize.LowPart || FAILED(stream->Seek({}, STREAM_SEEK_SET, nullptr))) return {};
  std::vector<uint8_t> bytes(stat.cbSize.LowPart);
  ULONG read = 0;
  if (FAILED(stream->Read(bytes.data(), stat.cbSize.LowPart, &read)) ||
      read != stat.cbSize.LowPart) return {};
  return bytes;
}

}  // namespace remote_jpeg
}  // namespace farlink::windows_runner

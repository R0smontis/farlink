#pragma once

#include <d3d11.h>

#include <cstring>

#include "platform/windows/gui/d3d11_video_constants.h"

namespace crossdesk {

inline HRESULT CreateD3D11VideoConstantsBuffer(ID3D11Device* device,
                                               ID3D11Buffer** buffer) {
  D3D11_BUFFER_DESC desc{};
  desc.ByteWidth = sizeof(D3D11VideoConstants);
  desc.Usage = D3D11_USAGE_DYNAMIC;
  desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  return device->CreateBuffer(&desc, nullptr, buffer);
}

inline HRESULT UploadD3D11VideoConstants(ID3D11DeviceContext* context,
                                         ID3D11Buffer* buffer,
                                         const D3D11VideoConstants& constants) {
  D3D11_MAPPED_SUBRESOURCE mapped{};
  const HRESULT hr =
      context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
  if (SUCCEEDED(hr)) {
    std::memcpy(mapped.pData, &constants, sizeof(constants));
    context->Unmap(buffer, 0);
  }
  return hr;
}

}  // namespace crossdesk

#include "dxgi_cursor_compositor.h"

#include <cstring>

#include "cursor_capture_rect.h"
#include "cursor_draw.h"

namespace crossdesk {

DxgiCursorCompositor::DxgiCursorCompositor(ID3D11Device* device)
    : device_(device) {
  if (device_) device_->GetImmediateContext(context_.GetAddressOf());
}

DxgiCursorCompositor::~DxgiCursorCompositor() { Reset(); }

void DxgiCursorCompositor::Reset() {
  staging_.Reset();
  ResetSurface();
  last_rect_ = {};
  last_readback_pixels_ = 0;
  failed_ = false;
}

bool DxgiCursorCompositor::Compose(ID3D11Texture2D* clean,
                                   ID3D11Texture2D* target,
                                   const CURSORINFO& cursor, int display_left,
                                   int display_top, bool refresh_all,
                                   bool* cursor_drawn) {
  if (cursor_drawn) *cursor_drawn = false;
  last_readback_pixels_ = 0;
  if (failed_ || !device_ || !context_ || !clean || !target) return false;
  if (clean == target) return false;
  D3D11_TEXTURE2D_DESC clean_desc{}, target_desc{};
  clean->GetDesc(&clean_desc);
  target->GetDesc(&target_desc);
  if (clean_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
      target_desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
      clean_desc.Width != target_desc.Width ||
      clean_desc.Height != target_desc.Height || !target_desc.Width ||
      !target_desc.Height) {
    return false;
  }

  const bool restore_last =
      !refresh_all && last_rect_.right > last_rect_.left &&
      last_rect_.bottom > last_rect_.top &&
      last_rect_.left >= 0 && last_rect_.top >= 0 &&
      static_cast<UINT>(last_rect_.right) <= target_desc.Width &&
      static_cast<UINT>(last_rect_.bottom) <= target_desc.Height;
  if (refresh_all || (!restore_last && (last_rect_.right > last_rect_.left ||
                                        last_rect_.bottom > last_rect_.top))) {
    // A new desktop, a resized target or an unverified overlay state must not
    // inherit pixels from a previous frame.
    context_->CopyResource(target, clean);
    last_rect_ = {};
  } else if (restore_last) {
    const D3D11_BOX box{static_cast<UINT>(last_rect_.left),
                        static_cast<UINT>(last_rect_.top), 0,
                        static_cast<UINT>(last_rect_.right),
                        static_cast<UINT>(last_rect_.bottom), 1};
    context_->CopySubresourceRegion(target, 0, last_rect_.left, last_rect_.top,
                                    0, clean, 0, &box);
    last_rect_ = {};
  }

  CursorIconBounds icon;
  if (!GetCursorIconBounds(cursor, &icon)) return true;
  const int64_t icon_x = static_cast<int64_t>(cursor.ptScreenPos.x) -
                         display_left - icon.hotspot_x;
  const int64_t icon_y = static_cast<int64_t>(cursor.ptScreenPos.y) -
                         display_top - icon.hotspot_y;
  CursorCaptureRect clipped;
  if (!ClipCursorToCapture(icon_x, icon_y, icon.width, icon.height,
                           target_desc.Width, target_desc.Height, &clipped)) {
    return true;
  }
  const UINT width = static_cast<UINT>(clipped.width);
  const UINT height = static_cast<UINT>(clipped.height);
  const UINT left = static_cast<UINT>(clipped.x);
  const UINT top = static_cast<UINT>(clipped.y);
  if (!EnsureStaging(width, height)) {
    failed_ = true;
    return false;
  }

  const D3D11_BOX source_box{left, top, 0, left + width, top + height, 1};
  context_->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, clean, 0,
                                  &source_box);
  D3D11_MAPPED_SUBRESOURCE mapped{};
  if (FAILED(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
    failed_ = true;
    return false;
  }
  if (!EnsureSurface(static_cast<int>(width), static_cast<int>(height))) {
    context_->Unmap(staging_.Get(), 0);
    failed_ = true;
    return false;
  }
  const auto* source = static_cast<const uint8_t*>(mapped.pData);
  auto* destination = static_cast<uint8_t*>(bits_);
  const size_t row_bytes = static_cast<size_t>(width) * 4;
  const size_t destination_pitch = static_cast<size_t>(width_) * 4;
  for (UINT row = 0; row < height; ++row) {
    std::memcpy(destination + row * destination_pitch,
                source + static_cast<size_t>(row) * mapped.RowPitch, row_bytes);
  }
  context_->Unmap(staging_.Get(), 0);

  const int draw_x = static_cast<int>(icon_x - clipped.x);
  const int draw_y = static_cast<int>(icon_y - clipped.y);
  const bool drew =
      DrawIconEx(dc_, draw_x, draw_y, cursor.hCursor, 0, 0, 0, nullptr,
                 DI_NORMAL) != FALSE;
  GdiFlush();
  if (!drew) return true;

  const D3D11_BOX destination_box{left, top, 0, left + width, top + height, 1};
  context_->UpdateSubresource(target, 0, &destination_box, bits_,
                              static_cast<UINT>(width_) * 4, 0);
  last_rect_ = {static_cast<LONG>(left), static_cast<LONG>(top),
                static_cast<LONG>(left + width), static_cast<LONG>(top + height)};
  last_readback_pixels_ = width * height;
  if (cursor_drawn) *cursor_drawn = true;
  return true;
}

bool DxgiCursorCompositor::EnsureStaging(UINT width, UINT height) {
  D3D11_TEXTURE2D_DESC existing{};
  if (staging_) staging_->GetDesc(&existing);
  if (staging_ && existing.Width >= width && existing.Height >= height) {
    return true;
  }
  staging_.Reset();
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  desc.MiscFlags = 0;
  return SUCCEEDED(device_->CreateTexture2D(
      &desc, nullptr, staging_.ReleaseAndGetAddressOf()));
}

bool DxgiCursorCompositor::EnsureSurface(int width, int height) {
  if (bits_ && width_ >= width && height_ >= height) return true;
  ResetSurface();
  if (width <= 0 || height <= 0) return false;
  dc_ = CreateCompatibleDC(nullptr);
  if (!dc_) return false;
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits_, nullptr, 0);
  if (!bitmap_ || !bits_) {
    ResetSurface();
    return false;
  }
  previous_ = SelectObject(dc_, bitmap_);
  if (!previous_ || previous_ == HGDI_ERROR) {
    previous_ = nullptr;
    ResetSurface();
    return false;
  }
  width_ = width;
  height_ = height;
  return true;
}

void DxgiCursorCompositor::ResetSurface() {
  if (dc_ && previous_) SelectObject(dc_, previous_);
  if (bitmap_) DeleteObject(bitmap_);
  if (dc_) DeleteDC(dc_);
  dc_ = nullptr;
  bitmap_ = nullptr;
  previous_ = nullptr;
  bits_ = nullptr;
  width_ = 0;
  height_ = 0;
}

}  // namespace crossdesk

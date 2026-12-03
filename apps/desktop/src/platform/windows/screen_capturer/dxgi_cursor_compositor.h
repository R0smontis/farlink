/*
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef CROSSDESK_DXGI_CURSOR_COMPOSITOR_H_
#define CROSSDESK_DXGI_CURSOR_COMPOSITOR_H_

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>

namespace crossdesk {

// Composites the Windows pointer into a private BGRA desktop copy on the
// capture device. Only the pointer's clipped rectangle is read back, drawn by
// GDI and uploaded again; the clean desktop texture is never modified. A
// cursor-only update therefore avoids a full-screen staging readback.
class DxgiCursorCompositor {
 public:
  explicit DxgiCursorCompositor(ID3D11Device* device);
  ~DxgiCursorCompositor();

  DxgiCursorCompositor(const DxgiCursorCompositor&) = delete;
  DxgiCursorCompositor& operator=(const DxgiCursorCompositor&) = delete;

  // Draws |cursor| over |clean| into |target|. |refresh_all| copies the whole
  // clean desktop first and is required after a new desktop present; otherwise
  // only the previously drawn cursor rectangle is restored. Returns false when
  // the device or texture is unusable, in which case the caller must fall back
  // to the CPU compositor. |cursor_drawn| reports whether GDI actually drew
  // the pointer; a failed draw leaves the target equal to the clean desktop.
  bool Compose(ID3D11Texture2D* clean, ID3D11Texture2D* target,
               const CURSORINFO& cursor, int display_left, int display_top,
               bool refresh_all, bool* cursor_drawn);

  void Reset();

  // Diagnostics shared by the capture log and the narrow device test. The
  // readback count is exactly the clipped pointer area, never the frame.
  UINT LastReadbackPixels() const { return last_readback_pixels_; }
  RECT LastCursorRect() const { return last_rect_; }

 private:
  bool EnsureStaging(UINT width, UINT height);
  bool EnsureSurface(int width, int height);
  void ResetSurface();

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging_;
  HDC dc_ = nullptr;
  HBITMAP bitmap_ = nullptr;
  HGDIOBJ previous_ = nullptr;
  void* bits_ = nullptr;
  int width_ = 0;
  int height_ = 0;
  RECT last_rect_{};
  UINT last_readback_pixels_ = 0;
  bool failed_ = false;
};

}  // namespace crossdesk

#endif  // CROSSDESK_DXGI_CURSOR_COMPOSITOR_H_

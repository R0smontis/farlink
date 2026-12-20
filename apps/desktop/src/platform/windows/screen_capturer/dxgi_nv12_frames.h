/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-25
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DXGI_NV12_FRAMES_H_
#define _DXGI_NV12_FRAMES_H_

#include <Windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <memory>
#include <mutex>

#include "dxgi_cursor_compositor.h"
#include "minirtc.h"

namespace crossdesk {

struct DxgiNv12Scaler;

class DxgiNv12Frame {
 public:
  ULONG AddRef() { return ++refs_; }
  ULONG Release();
  const MiniRtcNativeVideoFrame* Descriptor() const { return &frame_; }

 private:
  friend class DxgiNv12Frames;
  bool Init(ID3D11Device* device, ID3D11VideoDevice* video,
            ID3D11VideoProcessorEnumerator* enumerator, UINT width,
            UINT height);
  static const MiniRtcNativeVideoFrame* Scale(void* owner, uint32_t width,
                                              uint32_t height);
  static int Readback(void* owner, uint8_t* destination, size_t size);

  struct ScaleInputViewCache {
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
    Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> view;
  };

  std::atomic<ULONG> refs_{1};
  MiniRtcNativeVideoFrame frame_{};
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_, staging_;
  Microsoft::WRL::ComPtr<IDXGIKeyedMutex> key_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorOutputView> output_;
  std::mutex readback_mutex_;
  std::shared_ptr<DxgiNv12Scaler> scaler_;
  std::array<ScaleInputViewCache, 2> scale_input_views_{};
};

class DxgiNv12Frames {
 public:
  explicit DxgiNv12Frames(ID3D11Device* device) : device_(device) {}
  // |desktop_desc| is the description already read from this capture texture.
  Microsoft::WRL::ComPtr<DxgiNv12Frame> Convert(
      ID3D11Texture2D* desktop, const D3D11_TEXTURE2D_DESC& desktop_desc,
      int short_edge = 0);
  // Draws the live pointer into a private device-side copy of the desktop,
  // then converts that copy. The clean desktop returned by CleanDesktop() is
  // never modified, so later cursor-only updates can reuse it. |cursor_drawn|
  // is false when GDI could not draw the pointer; the frame is then clean.
  Microsoft::WRL::ComPtr<DxgiNv12Frame> ConvertWithCursor(
      ID3D11Texture2D* desktop, const D3D11_TEXTURE2D_DESC& desktop_desc,
      const CURSORINFO& cursor, int display_left,
      int display_top, bool* cursor_drawn);
  // Re-emit the last clean desktop without a new present. These are the
  // pointer-only update paths: no desktop readback and no duplicate acquire.
  Microsoft::WRL::ComPtr<DxgiNv12Frame> Recapture();
  Microsoft::WRL::ComPtr<DxgiNv12Frame> RecaptureWithCursor(
      const CURSORINFO& cursor, int display_left, int display_top,
      bool* cursor_drawn);
  ID3D11Texture2D* CleanDesktop() const { return source_.Get(); }

 private:
  friend class DxgiNv12Frame;
  friend struct DxgiNv12Scaler;
  Microsoft::WRL::ComPtr<DxgiNv12Frame> Convert(
      ID3D11Texture2D* texture, UINT width, UINT height,
      DxgiNv12Frame::ScaleInputViewCache* cached_view = nullptr);
  Microsoft::WRL::ComPtr<DxgiNv12Frame> ConvertFrom(
      ID3D11Texture2D* desktop, const D3D11_TEXTURE2D_DESC* desktop_desc,
      const CURSORINFO* cursor, int display_left,
      int display_top, bool* cursor_drawn, int short_edge = 0);
  Microsoft::WRL::ComPtr<DxgiNv12Frame> Blit(
      ID3D11VideoProcessorInputView* view, UINT width, UINT height);
  bool Init(const D3D11_TEXTURE2D_DESC& desc, UINT width, UINT height);
  bool EnsureComposed();
  std::shared_ptr<DxgiNv12Scaler> scaler_;
  UINT source_width_ = 0, source_height_ = 0;
  UINT output_width_ = 0, output_height_ = 0;
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> context_;
  Microsoft::WRL::ComPtr<ID3D11VideoDevice> video_;
  Microsoft::WRL::ComPtr<ID3D11VideoContext> video_context_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessor> processor_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> source_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> input_;
  // Private copy used only when the pointer must be embedded. It is kept
  // between frames so a cursor move can restore the previous rectangle and
  // redraw a small region instead of copying the whole desktop.
  Microsoft::WRL::ComPtr<ID3D11Texture2D> composed_;
  Microsoft::WRL::ComPtr<ID3D11VideoProcessorInputView> composed_input_;
  std::unique_ptr<DxgiCursorCompositor> cursor_compositor_;
  bool composed_valid_ = false;
  // A device/driver that rejects the composed input view keeps using the CPU
  // compositor until the duplication (and this object) is rebuilt.
  bool cursor_overlay_unavailable_ = false;
  std::array<Microsoft::WRL::ComPtr<DxgiNv12Frame>, 3> slots_;
  bool disabled_ = false;
};

}  // namespace crossdesk
#endif

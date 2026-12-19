/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-16
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _WINDOWS_CURSOR_STATE_H_
#define _WINDOWS_CURSOR_STATE_H_

#include <remote_action.h>
#include <cursor_image_codec.h>
#include <windows.h>

#include <chrono>
#include <algorithm>
#include <cmath>
#include <deque>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "windows_cursor_shape.h"
#include "../windows_thread_dpi.h"

namespace crossdesk {

// Used by both ordinary and secure-desktop capture. Confirmed device absence
// permits a controller-side locator even when no cursor handle is available.
// Touch/pen suppression and cursors already in the frame retain precedence.
class WindowsCursorState {
 public:
  void Sample(const CURSORINFO& info, bool embedded, CursorState* state,
              std::string* encoded_image_b64 = nullptr,
              bool custom_images_only = false) {
    if (encoded_image_b64) encoded_image_b64->clear();
    const bool showing = (info.flags & CURSOR_SHOWING) != 0;
    // A frame can still advertise the previous cursor when a game hides it.
    // CURSOR_SHOWING is authoritative even on a software-cursor output.
    state->render_mode = !showing ? CursorRenderMode::hidden
                         : embedded ? CursorRenderMode::embedded
                                    : CursorRenderMode::separate;
    state->visible = state->render_mode == CursorRenderMode::separate;
    const bool arrow = state->visible && info.hCursor == CachedWindowsArrowCursor();
    state->shape = !state->visible ? RemoteCursorShape::none
                   : arrow ? RemoteCursorShape::default_cursor
                           : ShapeFromWindowsCursor(info.hCursor);
    state->image_hash = 0;
    state->image_width = 0;
    state->image_height = 0;
    state->hotspot_x = 0;
    state->hotspot_y = 0;
    state->image_scale = 1.0f;
    state->hidden_reason = CursorHiddenReason::unspecified;
    if (!showing) {
      // Distinguish real foreground game pointer capture from:
      //  1) Web/desktop video players that hide the cursor without confining it
      //     (must evaluate GetClipCursor vs SM_CXVIRTUALSCREEN under Per-Monitor
      //     DPI awareness so 150%/200% 4K scaling never falsely marks unconfined
      //     desktops as clipped!), and
      //  2) Background game windows underneath a normal foreground window that
      //     call SetCursor(NULL) on hover WM_SETCURSOR before the user clicks
      //     into the game window (06-04).
      bool confined = false;
      ScopedWindowsPhysicalCoordinates physical_coords;
      const HWND fg = GetForegroundWindow();
      const HWND fg_root = fg ? GetAncestor(fg, GA_ROOT) : nullptr;
      const HWND hit = WindowFromPoint(info.ptScreenPos);
      const HWND hit_root = hit ? GetAncestor(hit, GA_ROOT) : nullptr;
      const bool cursor_over_foreground =
          fg_root != nullptr && hit_root == fg_root;
      RECT clip{};
      if (cursor_over_foreground && GetClipCursor(&clip)) {
        const int v_w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const int v_h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        const int c_w = clip.right - clip.left;
        const int c_h = clip.bottom - clip.top;
        if (v_w > 0 && v_h > 0 && c_w > 0 && c_h > 0 &&
            (c_w < v_w - 4 || c_h < v_h - 4) &&
            PtInRect(&clip, info.ptScreenPos)) {
          confined = true;
        }
      }
      if (!confined && cursor_over_foreground) {
        RECT fg_rect{};
        if (GetWindowRect(fg_root, &fg_rect)) {
          const int cx = (fg_rect.left + fg_rect.right) / 2;
          const int cy = (fg_rect.top + fg_rect.bottom) / 2;
          const bool near_center =
              std::abs(info.ptScreenPos.x - cx) <= 20 &&
              std::abs(info.ptScreenPos.y - cy) <= 20;
          if (fg_root != center_watch_hwnd_) {
            center_watch_hwnd_ = fg_root;
            center_snap_hits_ = 0;
            saw_away_from_center_ = false;
          }
          if (!near_center) {
            saw_away_from_center_ = true;
          } else if (saw_away_from_center_) {
            saw_away_from_center_ = false;
            if (center_snap_hits_ < 4) ++center_snap_hits_;
          }
          if (center_snap_hits_ >= 2 && near_center) {
            confined = true;
          }
        }
      } else if (!cursor_over_foreground) {
        center_watch_hwnd_ = nullptr;
        center_snap_hits_ = 0;
        saw_away_from_center_ = false;
      }
      state->hidden_reason = (info.flags & CURSOR_SUPPRESSED)
                                 ? CursorHiddenReason::system_suppressed
                             : NoPointingDevice()
                                 ? CursorHiddenReason::no_pointing_device
                             : confined
                                 ? CursorHiddenReason::system_hidden
                                 : CursorHiddenReason::unspecified;
    } else {
      center_watch_hwnd_ = nullptr;
      center_snap_hits_ = 0;
      saw_away_from_center_ = false;
    }
    // Keep the semantic fallback even when sending the host's system artwork.
    // In custom-only mode, distinguish IDC_ARROW from unmapped application art.
    if (state->visible && info.hCursor && encoded_image_b64 &&
        (!custom_images_only || (!arrow && state->shape == RemoteCursorShape::default_cursor))) {
      PopulateCursorBitmap(info.hCursor, state, encoded_image_b64);
    }
  }

 private:
  // A null cursor handle cannot distinguish application hiding from a desktop
  // without a mouse. Use device presence to gate the locator; the controller
  // still requires remote pointer input before displaying it.
  // Query hidden, unsuppressed cursors at most once per second and require two
  // successful absent observations. Query failures, RDP
  // (whose devices may be absent from Raw Input), and present mice all disallow
  // fallback and break the sequence of absent observations.
  bool NoPointingDevice() {
    const auto now = std::chrono::steady_clock::now();
    if (now < next_device_check_) return absence_confirmed_;
    next_device_check_ = now + std::chrono::seconds(1);
    const bool absent = DetectDeviceAbsence();
    absence_confirmed_ = absent && absent_before_;
    absent_before_ = absent;
    return absence_confirmed_;
  }

  static bool DetectDeviceAbsence() {
    if (GetSystemMetrics(SM_MOUSEPRESENT) ||
        GetSystemMetrics(SM_REMOTESESSION)) {
      return false;
    }
    UINT count = 0;
    if (GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) ==
            static_cast<UINT>(-1) ||
        count > 4096)
      return false;
    if (count == 0) return true;
    std::vector<RAWINPUTDEVICELIST> devices(count);
    const UINT read = GetRawInputDeviceList(devices.data(), &count,
                                            sizeof(RAWINPUTDEVICELIST));
    if (read == static_cast<UINT>(-1) || read > devices.size()) return false;
    for (UINT i = 0; i < read; ++i) {
      if (devices[i].dwType == RIM_TYPEMOUSE) return false;
    }
    return true;
  }

  bool absent_before_ = false;
  bool absence_confirmed_ = false;
  std::chrono::steady_clock::time_point next_device_check_{};
  HWND center_watch_hwnd_ = nullptr;
  int center_snap_hits_ = 0;
  bool saw_away_from_center_ = false;
  struct CachedCursorBitmap {
    uint64_t hash = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    int16_t hotspot_x = 0;
    int16_t hotspot_y = 0;
    float scale = 1.0f;
    std::string encoded_b64;
  };
  static constexpr size_t kMaxBitmapCache = 64;
  std::unordered_map<uintptr_t, CachedCursorBitmap> bitmap_cache_;
  std::deque<uintptr_t> bitmap_cache_order_;

  static float QuerySystemDpiScale() {
    using GetDpiForSystemFn = UINT(WINAPI*)();
    static const auto fn = reinterpret_cast<GetDpiForSystemFn>(
        GetProcAddress(GetModuleHandleA("user32.dll"), "GetDpiForSystem"));
    if (!fn) return 1.0f;
    const UINT dpi = fn();
    if (dpi < 48 || dpi > 768) return 1.0f;
    return static_cast<float>(dpi) / 96.0f;
  }

  static bool ExtractHCursorBitmap(HCURSOR cursor, CachedCursorBitmap* out) {
    if (!cursor || !out) return false;
    ICONINFO ii{};
    if (!GetIconInfo(cursor, &ii)) return false;
    struct Guard {
      HBITMAP color;
      HBITMAP mask;
      ~Guard() {
        if (color) DeleteObject(color);
        if (mask) DeleteObject(mask);
      }
    } guard{ii.hbmColor, ii.hbmMask};

    BITMAP bm{};
    HBITMAP ref_bmp = ii.hbmColor ? ii.hbmColor : ii.hbmMask;
    if (!ref_bmp || GetObject(ref_bmp, sizeof(bm), &bm) == 0) return false;
    const int raw_w = bm.bmWidth;
    const int raw_h = ii.hbmColor ? bm.bmHeight : (bm.bmHeight / 2);
    if (raw_w <= 0 || raw_h <= 0 || raw_w > kMaxCursorImageDim ||
        raw_h > kMaxCursorImageDim) {
      return false;
    }

    HDC hdc = GetDC(nullptr);
    if (!hdc) return false;
    struct DcGuard {
      HDC dc;
      ~DcGuard() { ReleaseDC(nullptr, dc); }
    } dc_guard{hdc};

    std::vector<uint8_t> rgba(static_cast<size_t>(raw_w) * raw_h * 4, 0);
    if (ii.hbmColor) {
      BITMAPINFO bi{};
      bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      bi.bmiHeader.biWidth = raw_w;
      bi.bmiHeader.biHeight = -raw_h;  // top-down
      bi.bmiHeader.biPlanes = 1;
      bi.bmiHeader.biBitCount = 32;
      bi.bmiHeader.biCompression = BI_RGB;
      std::vector<uint8_t> bgra(static_cast<size_t>(raw_w) * raw_h * 4, 0);
      if (GetDIBits(hdc, ii.hbmColor, 0, raw_h, bgra.data(), &bi,
                    DIB_RGB_COLORS) == 0) {
        return false;
      }
      bool has_alpha = false;
      for (size_t i = 3; i < bgra.size(); i += 4) {
        if (bgra[i] != 0) {
          has_alpha = true;
          break;
        }
      }
      std::vector<uint8_t> mask_bgra;
      if (!has_alpha && ii.hbmMask) {
        mask_bgra.resize(static_cast<size_t>(raw_w) * raw_h * 4, 0);
        GetDIBits(hdc, ii.hbmMask, 0, raw_h, mask_bgra.data(), &bi,
                  DIB_RGB_COLORS);
      }
      bool has_color_invert = false;
      std::vector<uint8_t> invert_mask;
      if (!has_alpha && !mask_bgra.empty()) {
        invert_mask.assign(static_cast<size_t>(raw_w) * raw_h, 0);
      }
      for (size_t p = 0; p < static_cast<size_t>(raw_w) * raw_h; ++p) {
        const size_t i = p * 4;
        rgba[i + 0] = bgra[i + 2];
        rgba[i + 1] = bgra[i + 1];
        rgba[i + 2] = bgra[i + 0];
        if (has_alpha) {
          rgba[i + 3] = bgra[i + 3];
        } else if (!mask_bgra.empty()) {
          const bool and_bit = mask_bgra[i] != 0;
          const bool xor_nonzero =
              (bgra[i + 0] | bgra[i + 1] | bgra[i + 2]) != 0;
          if (!and_bit) {
            rgba[i + 3] = 255;
          } else if (xor_nonzero) {
            // Windows 11 IDC_IBEAM is a 32-bpp color cursor with alpha==0,
            // AND==1, and white RGB for XOR-invert glyph pixels. Render a
            // crisp dark core with a 1px white halo so it never vanishes.
            rgba[i + 0] = 16;
            rgba[i + 1] = 16;
            rgba[i + 2] = 16;
            rgba[i + 3] = 255;
            invert_mask[p] = 1;
            has_color_invert = true;
          } else {
            rgba[i + 3] = 0;
          }
        } else {
          rgba[i + 3] = 255;
        }
      }
      if (has_color_invert) {
        for (int y = 0; y < raw_h; ++y) {
          for (int x = 0; x < raw_w; ++x) {
            const size_t p =
                static_cast<size_t>(y) * static_cast<size_t>(raw_w) +
                static_cast<size_t>(x);
            if (!invert_mask[p]) continue;
            for (int dy = -1; dy <= 1; ++dy) {
              const int ny = y + dy;
              if (ny < 0 || ny >= raw_h) continue;
              for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                const int nx = x + dx;
                if (nx < 0 || nx >= raw_w) continue;
                const size_t ni =
                    (static_cast<size_t>(ny) * static_cast<size_t>(raw_w) +
                     static_cast<size_t>(nx)) * 4;
                if (rgba[ni + 3] != 0) continue;
                rgba[ni + 0] = 255;
                rgba[ni + 1] = 255;
                rgba[ni + 2] = 255;
                rgba[ni + 3] = 255;
              }
            }
          }
        }
      }
    } else if (ii.hbmMask) {
      BITMAPINFO bi{};
      bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      bi.bmiHeader.biWidth = raw_w;
      bi.bmiHeader.biHeight = -(raw_h * 2);  // top-down AND + XOR
      bi.bmiHeader.biPlanes = 1;
      bi.bmiHeader.biBitCount = 32;
      bi.bmiHeader.biCompression = BI_RGB;
      std::vector<uint8_t> mask_bgra(static_cast<size_t>(raw_w) * raw_h * 2 * 4, 0);
      if (GetDIBits(hdc, ii.hbmMask, 0, raw_h * 2, mask_bgra.data(), &bi,
                    DIB_RGB_COLORS) == 0) {
        return false;
      }
      const size_t plane_bytes = static_cast<size_t>(raw_w) * raw_h * 4;
      const size_t pixel_count = static_cast<size_t>(raw_w) * raw_h;
      for (size_t p = 0; p < pixel_count; ++p) {
        const size_t i = p * 4;
        const bool and_bit = mask_bgra[i] != 0;
        const bool xor_bit = mask_bgra[plane_bytes + i] != 0;
        if (and_bit && !xor_bit) {
          rgba[i + 3] = 0;
        } else if (!and_bit && !xor_bit) {
          rgba[i + 0] = 0; rgba[i + 1] = 0; rgba[i + 2] = 0; rgba[i + 3] = 255;
        } else if (!and_bit && xor_bit) {
          rgba[i + 0] = 255; rgba[i + 1] = 255; rgba[i + 2] = 255; rgba[i + 3] = 255;
        } else {
          // Inverted monochrome cursor (e.g. I-beam): a dark core needs a
          // white halo so it stays visible on both dark and light themes.
          rgba[i + 0] = 16; rgba[i + 1] = 16; rgba[i + 2] = 16; rgba[i + 3] = 255;
        }
      }
      // Paint a one-pixel opaque white halo around the inverted glyph so it
      // remains readable over both dark and light remote desktops.
      for (int y = 0; y < raw_h; ++y) {
        for (int x = 0; x < raw_w; ++x) {
          const size_t p = static_cast<size_t>(y) * static_cast<size_t>(raw_w) +
                           static_cast<size_t>(x);
          const size_t i = p * 4;
          if (mask_bgra[i] == 0 || mask_bgra[plane_bytes + i] == 0) continue;
          for (int dy = -1; dy <= 1; ++dy) {
            const int ny = y + dy;
            if (ny < 0 || ny >= raw_h) continue;
            for (int dx = -1; dx <= 1; ++dx) {
              if (dx == 0 && dy == 0) continue;
              const int nx = x + dx;
              if (nx < 0 || nx >= raw_w) continue;
              const size_t ni =
                  (static_cast<size_t>(ny) * static_cast<size_t>(raw_w) +
                   static_cast<size_t>(nx)) * 4;
              if (rgba[ni + 3] != 0) continue;
              rgba[ni + 0] = 255; rgba[ni + 1] = 255;
              rgba[ni + 2] = 255; rgba[ni + 3] = 255;
            }
          }
        }
      }
    } else {
      return false;
    }

    const float scale = QuerySystemDpiScale();
    const uint16_t w16 = static_cast<uint16_t>(raw_w);
    const uint16_t h16 = static_cast<uint16_t>(raw_h);
    const int16_t hot_x = static_cast<int16_t>((std::min)(ii.xHotspot, static_cast<DWORD>(raw_w)));
    const int16_t hot_y = static_cast<int16_t>((std::min)(ii.yHotspot, static_cast<DWORD>(raw_h)));
    const uint64_t hash = HashCursorImage(w16, h16, hot_x, hot_y, scale,
                                          rgba.data(), rgba.size());
    if (hash == 0) return false;
    std::string encoded = EncodeCursorRgbaRleBase64(rgba.data(),
                                                    static_cast<size_t>(raw_w) * raw_h);
    if (encoded.empty() || encoded.size() > kMaxCursorImageEncodedBytes) return false;

    out->hash = hash;
    out->width = w16;
    out->height = h16;
    out->hotspot_x = hot_x;
    out->hotspot_y = hot_y;
    out->scale = scale;
    out->encoded_b64 = std::move(encoded);
    return true;
  }

  void PopulateCursorBitmap(HCURSOR cursor, CursorState* state,
                            std::string* encoded_image_b64) {
    const uintptr_t key = reinterpret_cast<uintptr_t>(cursor);
    auto it = bitmap_cache_.find(key);
    if (it == bitmap_cache_.end()) {
      CachedCursorBitmap entry{};
      if (!ExtractHCursorBitmap(cursor, &entry)) return;
      while (bitmap_cache_order_.size() >= kMaxBitmapCache) {
        const uintptr_t oldest = bitmap_cache_order_.front();
        bitmap_cache_order_.pop_front();
        bitmap_cache_.erase(oldest);
      }
      bitmap_cache_order_.push_back(key);
      it = bitmap_cache_.emplace(key, std::move(entry)).first;
    }
    state->image_hash = it->second.hash;
    state->image_width = it->second.width;
    state->image_height = it->second.height;
    state->hotspot_x = it->second.hotspot_x;
    state->hotspot_y = it->second.hotspot_y;
    state->image_scale = it->second.scale;
    if (encoded_image_b64) *encoded_image_b64 = it->second.encoded_b64;
  }
};

}  // namespace crossdesk

#endif

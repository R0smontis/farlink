/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "privacy_cover_renderer.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <objbase.h>
#include <wincodec.h>

#include "../../../../privacy/privacy_cover_style.h"
namespace crossdesk {
namespace {

constexpr size_t kInstructionLines = 2;
constexpr size_t kBrandLine = kInstructionLines;

struct PaintResources {
  HDC dc;
  int saved;
  HICON logo = nullptr;
  HBRUSH key_fill = nullptr;
  HPEN key_border = nullptr;
  std::array<HFONT, kInstructionLines + 1> fonts{};
  ~PaintResources() {
    // Deselect every owned GDI object before releasing it.
    if (saved) RestoreDC(dc, saved);
    for (auto font : fonts)
      if (font) DeleteObject(font);
    if (logo) DestroyIcon(logo);
    if (key_fill) DeleteObject(key_fill);
    if (key_border) DeleteObject(key_border);
  }
};

bool Select(HDC dc, HGDIOBJ object) {
  const auto previous = SelectObject(dc, object);
  return previous && previous != HGDI_ERROR;
}

template <typename T>
void ReleaseCom(T* object) {
  if (object) object->Release();
}

struct PrivacyImageCache {
  std::wstring path;
  HBITMAP bitmap = nullptr;
  UINT width = 0;
  UINT height = 0;
  bool attempted = false;
  ~PrivacyImageCache() {
    if (bitmap) DeleteObject(bitmap);
  }
};

PrivacyImageCache& CachedPrivacyImage() {
  static PrivacyImageCache cache;
  return cache;
}

void ClearPrivacyImageCache() {
  auto& cache = CachedPrivacyImage();
  if (cache.bitmap) DeleteObject(cache.bitmap);
  cache.path.clear();
  cache.bitmap = nullptr;
  cache.width = cache.height = 0;
  cache.attempted = false;
}

bool DecodeLocalImage(HDC dc, const wchar_t* path, HBITMAP& bitmap_out,
                      UINT& width_out, UINT& height_out) {
  const HRESULT com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(com_result) && com_result != RPC_E_CHANGED_MODE) return false;
  const bool uninitialize_com = SUCCEEDED(com_result);
  IWICImagingFactory* factory = nullptr;
  IWICBitmapDecoder* decoder = nullptr;
  IWICBitmapFrameDecode* frame = nullptr;
  IWICFormatConverter* converter = nullptr;
  HBITMAP bitmap = nullptr;
  bool decoded = false;
  do {
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
      break;
    if (FAILED(factory->CreateDecoderFromFilename(
            path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppPBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom)))
      break;
    UINT width = 0, height = 0;
    if (FAILED(converter->GetSize(&width, &height)) ||
        !PrivacyCoverImageDimensionsValid(width, height))
      break;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = static_cast<LONG>(width);
    info.bmiHeader.biHeight = -static_cast<LONG>(height);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    const UINT stride = width * 4;
    const UINT buffer_size = width * height * 4;
    if (!bitmap || !pixels ||
        FAILED(converter->CopyPixels(nullptr, stride, buffer_size,
                                     static_cast<BYTE*>(pixels))))
      break;
    bitmap_out = bitmap;
    width_out = width;
    height_out = height;
    bitmap = nullptr;
    decoded = true;
  } while (false);
  if (bitmap) DeleteObject(bitmap);
  ReleaseCom(converter);
  ReleaseCom(frame);
  ReleaseCom(decoder);
  ReleaseCom(factory);
  if (uninitialize_com) CoUninitialize();
  return decoded;
}

bool DrawLocalImage(HDC dc, const RECT& rect, const wchar_t* path) {
  if (!path || !path[0]) {
    ClearPrivacyImageCache();
    return false;
  }
  auto& cache = CachedPrivacyImage();
  if (cache.path != path) {
    ClearPrivacyImageCache();
    cache.path = path;
  }
  if (!cache.attempted) {
    cache.attempted = true;
    if (!DecodeLocalImage(dc, path, cache.bitmap, cache.width, cache.height))
      return false;
  }
  if (!cache.bitmap) return false;
  const int saved = SaveDC(dc);
  if (!saved) return false;
  HDC source = CreateCompatibleDC(dc);
  if (!source) {
    RestoreDC(dc, saved);
    return false;
  }
  const HGDIOBJ previous = SelectObject(source, cache.bitmap);
  if (!previous || previous == HGDI_ERROR) {
    DeleteDC(source);
    RestoreDC(dc, saved);
    return false;
  }
  const double scale = (std::max)(
      static_cast<double>(rect.right - rect.left) / cache.width,
      static_cast<double>(rect.bottom - rect.top) / cache.height);
  const int source_width = (std::max)(
      1, static_cast<int>((rect.right - rect.left) / scale));
  const int source_height = (std::max)(
      1, static_cast<int>((rect.bottom - rect.top) / scale));
  const int source_x = (static_cast<int>(cache.width) - source_width) / 2;
  const int source_y = (static_cast<int>(cache.height) - source_height) / 2;
  SetStretchBltMode(dc, HALFTONE);
  SetBrushOrgEx(dc, 0, 0, nullptr);
  const bool drawn = StretchBlt(dc, rect.left, rect.top, rect.right - rect.left,
                                rect.bottom - rect.top, source, source_x, source_y,
                                source_width, source_height, SRCCOPY) != FALSE;
  SelectObject(source, previous);
  DeleteDC(source);
  RestoreDC(dc, saved);
  return drawn;
}

}  // namespace

bool DrawPrivacyCover(HDC dc, const RECT& rect, UINT dpi, HINSTANCE module,
                      const wchar_t* unlock_hint, PrivacyBandCoverStyle style,
                      const wchar_t* image_path, LONG color_rgb) {
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  if (width <= 0 || height <= 0) return false;
  if (style != PrivacyBandCoverStyle::custom_image) ClearPrivacyImageCache();
  if (style == PrivacyBandCoverStyle::custom_image) {
    if (!FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH))))
      return false;
    // A failed local decode must never reveal the desktop; opaque black is the
    // safe fallback while the broker remains fully covering and input-blocking.
    if (DrawLocalImage(dc, rect, image_path)) return true;
    return FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH))) != FALSE;
  }
  if (style == PrivacyBandCoverStyle::custom_color) {
    const COLORREF color = RGB((color_rgb >> 16) & 0xff, (color_rgb >> 8) & 0xff,
                               color_rgb & 0xff);
    HBRUSH brush = CreateSolidBrush(color);
    if (brush) {
      const bool drawn = FillRect(dc, &rect, brush) != FALSE;
      DeleteObject(brush);
      if (drawn) return true;
    }
    return FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH))) != FALSE;
  }
  if (!FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH))))
    return false;
  if (style == PrivacyBandCoverStyle::black) return true;
  const bool allow_local_unlock = style == PrivacyBandCoverStyle::unlock_hint;
  // Scale with the monitor DPI, shrinking the whole group on small displays.
  // All coordinates remain in the owning window's physical-pixel context.
  const double scale = (std::min)({dpi / 96.0, width / 960.0, height / 280.0});
  const auto px = [scale](int value) {
    return (std::max)(1, static_cast<int>(value * scale + 0.5));
  };
  const int margin = px(32);
  const int text_width = px(420);
  const int line_gap = px(16);
  PaintResources resources{dc, SaveDC(dc)};
  if (!resources.saved || !SetBkMode(dc, TRANSPARENT)) return false;

  struct Line {
    const wchar_t* text;
    int size;
    int weight;
    COLORREF color;
    RECT bounds{};
  };
  std::array<Line, kInstructionLines + 1> lines{{
      {unlock_hint, 17, FW_NORMAL, RGB(166, 174, 186)},
      {L"+", 16, FW_SEMIBOLD, RGB(229, 233, 240)},
      {L" Farlink 远程控制中", 29, FW_SEMIBOLD, RGB(255, 255, 255)},
  }};
  constexpr UINT flags = DT_CENTER | DT_WORDBREAK | DT_NOPREFIX;
  constexpr UINT brand_flags = DT_LEFT | DT_SINGLELINE | DT_NOPREFIX;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (i < kInstructionLines && !allow_local_unlock) continue;
    auto& line = lines[i];
    resources.fonts[i] =
        CreateFontW(-px(line.size), 0, 0, 0, line.weight, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                    ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (!resources.fonts[i] || !Select(dc, resources.fonts[i])) return false;
    line.bounds = {0, 0, text_width, 0};
    if (!DrawTextW(dc, line.text, -1, &line.bounds,
                   (i == 0 ? flags : brand_flags) | DT_CALCRECT) ||
        line.bounds.right > text_width)
      return false;
  }
  // Keep the logo and status text side by side, aligned along their bottom edge.
  const int logo_size = px(60);
  const int brand_gap = px(8);
  const int brand_width = logo_size + brand_gap +
      static_cast<int>(lines[kBrandLine].bounds.right);
  const int brand_height = (std::max)(logo_size,
      static_cast<int>(lines[kBrandLine].bounds.bottom));
  if (logo_size <= 0 ||
      brand_height + 2 * margin > height ||
      brand_width + 2 * margin > width)
    return false;
  resources.logo = static_cast<HICON>(LoadImageW(
      module, L"IDI_CROSSDESK_LOGO", IMAGE_ICON, logo_size, logo_size, 0));
  if (!resources.logo) return false;
  const int brand_left = rect.left + margin;
  // Keep the corner branding fixed when local unlocking is toggled.
  const int brand_bottom = rect.bottom - margin;
  if (!DrawIconEx(dc, brand_left, brand_bottom - logo_size,
                  resources.logo, logo_size,
                  logo_size, 0, nullptr, DI_NORMAL))
    return false;
  const int brand_text_left = brand_left + logo_size + brand_gap;
  const auto& brand = lines[kBrandLine];
  if (!Select(dc, resources.fonts[kBrandLine])) return false;
  RECT brand_bounds{brand_text_left, brand_bottom - brand.bounds.bottom,
                    brand_text_left + brand.bounds.right, brand_bottom};
  SetTextColor(dc, brand.color);
  if (!DrawTextW(dc, brand.text, -1, &brand_bounds, brand_flags)) return false;
  if (!allow_local_unlock) return true;

  constexpr std::array<const wchar_t*, 4> keys{L"Ctrl", L"Alt", L"Shift", L"F12"};
  std::array<int, keys.size()> key_widths{};
  const int key_gap = px(28);
  const int key_height = (std::max)(px(44),
      static_cast<int>(lines[1].bounds.bottom) + 2 * px(10));
  int row_width = key_gap * static_cast<int>(keys.size() - 1);
  if (!Select(dc, resources.fonts[1])) return false;
  for (size_t i = 0; i < keys.size(); ++i) {
    SIZE extent{};
    if (!GetTextExtentPoint32W(dc, keys[i], lstrlenW(keys[i]), &extent)) return false;
    key_widths[i] = (std::max)(px(48), static_cast<int>(extent.cx) + 2 * px(14));
    row_width += key_widths[i];
  }
  const int content_height = static_cast<int>(lines[0].bounds.bottom) + line_gap + key_height;
  // Center the instructions independently of the footer, leaving room on short displays.
  const int top = (std::min)(static_cast<int>(rect.top) + (height - content_height) / 2,
      brand_bottom - brand_height - px(32) - content_height);
  if (top < rect.top + margin || (std::max)(row_width, text_width) + 2 * margin > width)
    return false;
  const int hint_left = rect.left + (width - text_width) / 2;
  RECT hint_bounds{hint_left, top, hint_left + text_width, top + lines[0].bounds.bottom};
  if (!Select(dc, resources.fonts[0])) return false;
  SetTextColor(dc, lines[0].color);
  if (!DrawTextW(dc, unlock_hint, -1, &hint_bounds, flags)) return false;

  resources.key_fill = CreateSolidBrush(RGB(16, 19, 24));
  resources.key_border = CreatePen(PS_SOLID, px(1), RGB(52, 58, 68));
  if (!resources.key_fill || !resources.key_border ||
      !Select(dc, resources.key_fill) || !Select(dc, resources.key_border) ||
      !Select(dc, resources.fonts[1]))
    return false;
  const int key_top = top + static_cast<int>(lines[0].bounds.bottom) + line_gap;
  int left = rect.left + (width - row_width) / 2;
  constexpr UINT key_flags = DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX;
  for (size_t i = 0; i < keys.size(); ++i) {
    RECT bounds{left, key_top, left + key_widths[i], key_top + key_height};
    if (!RoundRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom, px(16), px(16)))
      return false;
    SetTextColor(dc, lines[1].color);
    if (!DrawTextW(dc, keys[i], -1, &bounds, key_flags)) return false;
    left += key_widths[i];
    if (i + 1 < keys.size()) {
      RECT plus_bounds{left, key_top, left + key_gap, key_top + key_height};
      SetTextColor(dc, lines[0].color);
      if (!DrawTextW(dc, L"+", -1, &plus_bounds, key_flags)) return false;
      left += key_gap;
    }
  }
  return true;
}

}  // namespace crossdesk

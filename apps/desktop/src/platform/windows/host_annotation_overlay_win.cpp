/*
 * @Author: Farlink contributors
 * @Date: 2026-12-16
 * Copyright (c) 2026 by Farlink contributors.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Windows host overlay for remote annotation strokes.
 *
 * A dedicated background UI thread owns a click-through, top-most,
 * no-activate layered popup window. Strokes are rasterized on the CPU into a
 * 32-bit premultiplied ARGB DIB section (anti-aliased capsules with round
 * caps, so every vertex joins cleanly) and presented with
 * UpdateLayeredWindow(..., ULW_ALPHA). The public API is callable from any
 * thread: callers enqueue work and wake the UI thread with PostMessageW.
 *
 * The background thread and its hidden window intentionally live for the
 * process lifetime. Shutting a UI thread down from static destruction inside
 * a DLL unload can deadlock on the loader lock, and the OS reclaims the
 * thread and window when the process exits.
 */

#include "platform/host_annotation_overlay.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "rd_log.h"
#include "windows_thread_dpi.h"

namespace crossdesk {
namespace {

constexpr wchar_t kOverlayWindowClass[] = L"Farlink.HostAnnotationOverlay";
constexpr UINT kOverlayRefreshMessage = WM_APP + 0x1A3;
constexpr DWORD kOverlayExStyle = WS_EX_LAYERED | WS_EX_TRANSPARENT |
                                  WS_EX_TOPMOST | WS_EX_TOOLWINDOW |
                                  WS_EX_NOACTIVATE;
constexpr std::size_t kMaxHostAnnotationStrokes = 256;

enum class PendingOpType { kAdd, kUndo, kClear };

struct PendingOp {
  PendingOpType type = PendingOpType::kClear;
  int left = 0;
  int top = 0;
  int width = 0;
  int height = 0;
  HostAnnotationStroke stroke;
};

struct StrokeEntry {
  int left = 0;
  int top = 0;
  int width = 0;
  int height = 0;
  HostAnnotationStroke stroke;
};

struct OverlayState {
  // Serializes lazy creation of the overlay thread.
  std::mutex start_mutex;
  bool thread_started = false;
  HANDLE ready_event = nullptr;
  // Written once by the UI thread before ready_event is signaled; read from
  // any thread after that.
  std::atomic<HWND> hwnd{nullptr};

  // Cross-thread operation queue drained by the UI thread.
  std::mutex pending_mutex;
  std::vector<PendingOp> pending;

  // Everything below is touched only by the UI thread.
  std::vector<StrokeEntry> strokes;
  HDC mem_dc = nullptr;
  HBITMAP bitmap = nullptr;
  HGDIOBJ old_bitmap = nullptr;
  void* bits = nullptr;
  int dib_width = 0;
  int dib_height = 0;
};

OverlayState& State() {
  // Intentionally leaked: see the lifetime note at the top of the file.
  static OverlayState* state = new OverlayState();
  return *state;
}

void ReleaseDib(OverlayState& state) {
  if (state.mem_dc) {
    if (state.old_bitmap) SelectObject(state.mem_dc, state.old_bitmap);
    if (state.bitmap) DeleteObject(state.bitmap);
    DeleteDC(state.mem_dc);
  }
  state.mem_dc = nullptr;
  state.bitmap = nullptr;
  state.old_bitmap = nullptr;
  state.bits = nullptr;
  state.dib_width = 0;
  state.dib_height = 0;
}

bool EnsureDib(OverlayState& state, int width, int height) {
  if (state.mem_dc && state.bitmap && state.bits &&
      state.dib_width == width && state.dib_height == height) {
    return true;
  }
  ReleaseDib(state);
  state.mem_dc = CreateCompatibleDC(nullptr);
  if (!state.mem_dc) return false;
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;  // top-down
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  state.bitmap =
      CreateDIBSection(state.mem_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!state.bitmap || !bits) {
    ReleaseDib(state);
    return false;
  }
  state.bits = bits;
  state.old_bitmap = SelectObject(state.mem_dc, state.bitmap);
  if (!state.old_bitmap || state.old_bitmap == HGDI_ERROR) {
    state.old_bitmap = nullptr;
    ReleaseDib(state);
    return false;
  }
  state.dib_width = width;
  state.dib_height = height;
  return true;
}

double MonitorDpiScale(int left, int top, int width, int height) {
  using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
  static const GetDpiForMonitorFn get_dpi_for_monitor = []() {
    HMODULE module = LoadLibraryW(L"shcore.dll");
    if (!module) return static_cast<GetDpiForMonitorFn>(nullptr);
    return reinterpret_cast<GetDpiForMonitorFn>(
        GetProcAddress(module, "GetDpiForMonitor"));
  }();
  if (!get_dpi_for_monitor) return 1.0;
  const RECT rect{left, top, left + width, top + height};
  const HMONITOR monitor = MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST);
  if (!monitor) return 1.0;
  UINT dpi_x = 96;
  UINT dpi_y = 96;
  // MDT_EFFECTIVE_DPI = 0.
  if (FAILED(get_dpi_for_monitor(monitor, 0, &dpi_x, &dpi_y)) || dpi_x == 0) {
    return 1.0;
  }
  return std::clamp(static_cast<double>(dpi_x) / 96.0, 0.5, 8.0);
}

uint32_t PremultipliedChannel(double value) {
  if (value <= 0.0) return 0u;
  if (value >= 255.0) return 255u;
  return static_cast<uint32_t>(value + 0.5);
}

// Source-over compositing onto a premultiplied BGRA pixel. |src_*| and
// |src_alpha| are already premultiplied by coverage.
void BlendPixel(uint32_t* pixels, int width, int height, int x, int y,
                double src_red, double src_green, double src_blue,
                double src_alpha) {
  if (x < 0 || y < 0 || x >= width || y >= height) return;
  uint32_t& destination = pixels[static_cast<std::size_t>(y) * width + x];
  const double inverse = 1.0 - src_alpha;
  const double dst_red = static_cast<double>((destination >> 16) & 0xFFu);
  const double dst_green = static_cast<double>((destination >> 8) & 0xFFu);
  const double dst_blue = static_cast<double>(destination & 0xFFu);
  const double dst_alpha = static_cast<double>((destination >> 24) & 0xFFu);
  const uint32_t out_alpha =
      PremultipliedChannel(src_alpha * 255.0 + dst_alpha * inverse);
  const uint32_t out_red =
      PremultipliedChannel(src_red + dst_red * inverse);
  const uint32_t out_green =
      PremultipliedChannel(src_green + dst_green * inverse);
  const uint32_t out_blue =
      PremultipliedChannel(src_blue + dst_blue * inverse);
  destination = (out_alpha << 24) | (out_red << 16) | (out_green << 8) |
                out_blue;
}

double DistanceToSegment(double px, double py, double ax, double ay, double bx,
                         double by) {
  const double dx = bx - ax;
  const double dy = by - ay;
  const double length_squared = dx * dx + dy * dy;
  double t = 0.0;
  if (length_squared > 1e-12) {
    t = ((px - ax) * dx + (py - ay) * dy) / length_squared;
    t = std::clamp(t, 0.0, 1.0);
  }
  const double qx = ax + t * dx;
  const double qy = ay + t * dy;
  const double ex = px - qx;
  const double ey = py - qy;
  return std::sqrt(ex * ex + ey * ey);
}

// Draws one anti-aliased capsule (line segment plus round caps). A
// zero-length segment produces a round dot, so single-point strokes match.
void DrawCapsule(OverlayState& state, double ax, double ay, double bx, double by,
                 double radius, double alpha, double red, double green,
                 double blue) {
  if (!state.bits || alpha <= 0.0) return;
  const int width = state.dib_width;
  const int height = state.dib_height;
  if (width <= 0 || height <= 0) return;
  const double reach = radius + 0.5;
  const double left_d = std::min(ax, bx) - reach;
  const double right_d = std::max(ax, bx) + reach;
  const double top_d = std::min(ay, by) - reach;
  const double bottom_d = std::max(ay, by) + reach;
  if (right_d <= 0.0 || bottom_d <= 0.0 ||
      left_d >= static_cast<double>(width) ||
      top_d >= static_cast<double>(height)) {
    return;
  }
  const double clipped_left = std::max(left_d, 0.0);
  const double clipped_top = std::max(top_d, 0.0);
  const double clipped_right =
      std::min(right_d, static_cast<double>(width));
  const double clipped_bottom =
      std::min(bottom_d, static_cast<double>(height));
  if (clipped_right <= clipped_left || clipped_bottom <= clipped_top) return;
  const int min_x = static_cast<int>(std::floor(clipped_left));
  const int max_x = std::min(width - 1, static_cast<int>(std::ceil(clipped_right)));
  const int min_y = static_cast<int>(std::floor(clipped_top));
  const int max_y = std::min(height - 1, static_cast<int>(std::ceil(clipped_bottom)));
  if (min_x > max_x || min_y > max_y) return;
  uint32_t* pixels = static_cast<uint32_t*>(state.bits);
  for (int y = min_y; y <= max_y; ++y) {
    const double py = static_cast<double>(y) + 0.5;
    for (int x = min_x; x <= max_x; ++x) {
      const double px = static_cast<double>(x) + 0.5;
      const double distance = DistanceToSegment(px, py, ax, ay, bx, by);
      double coverage = reach - distance;
      if (coverage <= 0.0) continue;
      if (coverage > 1.0) coverage = 1.0;
      BlendPixel(pixels, width, height, x, y, red * coverage,
                 green * coverage, blue * coverage, alpha * coverage);
    }
  }
}

void DrawStroke(OverlayState& state, const StrokeEntry& entry, int target_left,
                int target_top, double dpi_scale) {
  const auto& points = entry.stroke.points;
  if (points.empty()) return;
  const uint32_t argb = entry.stroke.color_argb;
  const double alpha =
      static_cast<double>((argb >> 24) & 0xFFu) / 255.0;
  if (alpha <= 0.0) return;
  const double red = static_cast<double>((argb >> 16) & 0xFFu) * alpha;
  const double green = static_cast<double>((argb >> 8) & 0xFFu) * alpha;
  const double blue = static_cast<double>(argb & 0xFFu) * alpha;
  double stroke_width = static_cast<double>(entry.stroke.width);
  if (!(stroke_width > 0.0)) stroke_width = 1.0;
  stroke_width = std::clamp(stroke_width * dpi_scale, 0.5, 512.0);
  const double radius = stroke_width * 0.5;
  const double offset_x = static_cast<double>(entry.left - target_left);
  const double offset_y = static_cast<double>(entry.top - target_top);
  const double span_x = static_cast<double>(entry.width);
  const double span_y = static_cast<double>(entry.height);

  bool has_previous = false;
  double previous_x = 0.0;
  double previous_y = 0.0;
  for (const auto& point : points) {
    if (!std::isfinite(point.x) || !std::isfinite(point.y)) continue;
    const double x =
        offset_x + std::clamp(point.x, 0.0, 1.0) * span_x;
    const double y =
        offset_y + std::clamp(point.y, 0.0, 1.0) * span_y;
    if (!std::isfinite(x) || !std::isfinite(y)) continue;
    if (has_previous) {
      DrawCapsule(state, previous_x, previous_y, x, y, radius, alpha, red,
                  green, blue);
    } else if (points.size() == 1) {
      DrawCapsule(state, x, y, x, y, radius, alpha, red, green, blue);
    }
    previous_x = x;
    previous_y = y;
    has_previous = true;
  }
}

void RenderOverlay(OverlayState& state) {
  const HWND hwnd = state.hwnd.load(std::memory_order_acquire);
  if (!hwnd) return;
  if (state.strokes.empty()) {
    ShowWindow(hwnd, SW_HIDE);
    ReleaseDib(state);
    return;
  }
  const StrokeEntry& target = state.strokes.back();
  if (target.width <= 0 || target.height <= 0) {
    ShowWindow(hwnd, SW_HIDE);
    ReleaseDib(state);
    return;
  }
  if (!EnsureDib(state, target.width, target.height)) return;
  std::memset(state.bits, 0,
              static_cast<std::size_t>(target.width) *
                  static_cast<std::size_t>(target.height) * 4u);
  const double dpi_scale =
      MonitorDpiScale(target.left, target.top, target.width, target.height);
  for (const auto& entry : state.strokes) {
    DrawStroke(state, entry, target.left, target.top, dpi_scale);
  }
  POINT destination{target.left, target.top};
  POINT source{0, 0};
  SIZE size{target.width, target.height};
  BLENDFUNCTION blend{};
  blend.BlendOp = AC_SRC_OVER;
  blend.BlendFlags = 0;
  blend.SourceConstantAlpha = 255;
  blend.AlphaFormat = AC_SRC_ALPHA;
  if (!UpdateLayeredWindow(hwnd, nullptr, &destination, &size, state.mem_dc,
                           &source, 0, &blend, ULW_ALPHA)) {
    LOG_WARN("Host annotation overlay: UpdateLayeredWindow failed, error={}",
             GetLastError());
    return;
  }
  if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
}

void RefreshOverlay(OverlayState& state) {
  std::vector<PendingOp> ops;
  {
    std::lock_guard lock(state.pending_mutex);
    ops.swap(state.pending);
  }
  for (auto& op : ops) {
    switch (op.type) {
      case PendingOpType::kAdd: {
        if (state.strokes.size() >= kMaxHostAnnotationStrokes) {
          state.strokes.erase(state.strokes.begin());
        }
        StrokeEntry entry;
        entry.left = op.left;
        entry.top = op.top;
        entry.width = op.width;
        entry.height = op.height;
        entry.stroke = std::move(op.stroke);
        state.strokes.push_back(std::move(entry));
        break;
      }
      case PendingOpType::kUndo:
        if (!state.strokes.empty()) state.strokes.pop_back();
        break;
      case PendingOpType::kClear:
        state.strokes.clear();
        break;
    }
  }
  RenderOverlay(state);
}

LRESULT CALLBACK OverlayWindowProc(HWND hwnd, UINT message, WPARAM wparam,
                                   LPARAM lparam) {
  (void)wparam;
  OverlayState* state = nullptr;
  if (message == WM_NCCREATE) {
    const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
    state = static_cast<OverlayState*>(create->lpCreateParams);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                      reinterpret_cast<LONG_PTR>(state));
  } else {
    state = reinterpret_cast<OverlayState*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  }
  switch (message) {
    case WM_NCHITTEST:
      return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_SETCURSOR:
      return TRUE;
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      PAINTSTRUCT paint{};
      BeginPaint(hwnd, &paint);
      EndPaint(hwnd, &paint);
      return 0;
    }
    case kOverlayRefreshMessage:
      if (state) RefreshOverlay(*state);
      return 0;
    case WM_DESTROY:
      if (state) ReleaseDib(*state);
      PostQuitMessage(0);
      return 0;
    default:
      return DefWindowProcW(hwnd, message, wparam, lparam);
  }
}

void OverlayThreadMain(OverlayState* state) {
  ScopedWindowsPhysicalCoordinates physical_coordinates;
  (void)physical_coordinates;
  WNDCLASSEXW window_class{sizeof(WNDCLASSEXW)};
  window_class.lpfnWndProc = OverlayWindowProc;
  window_class.hInstance = GetModuleHandleW(nullptr);
  window_class.lpszClassName = kOverlayWindowClass;
  const ATOM atom = RegisterClassExW(&window_class);
  HWND hwnd = nullptr;
  if (atom || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
    hwnd = CreateWindowExW(kOverlayExStyle, kOverlayWindowClass,
                           L"Farlink Annotation Overlay", WS_POPUP, 0, 0, 1, 1,
                           nullptr, nullptr, window_class.hInstance, state);
  }
  if (!hwnd) {
    LOG_WARN("Host annotation overlay: window creation failed, error={}",
             GetLastError());
    state->hwnd.store(nullptr, std::memory_order_release);
    SetEvent(state->ready_event);
    return;
  }
  state->hwnd.store(hwnd, std::memory_order_release);
  SetEvent(state->ready_event);
  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
}

void EnsureOverlayThread(OverlayState& state) {
  std::lock_guard lock(state.start_mutex);
  if (state.thread_started) return;
  state.ready_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!state.ready_event) return;
  OverlayState* state_ptr = &state;
  try {
    std::thread([state_ptr]() { OverlayThreadMain(state_ptr); }).detach();
  } catch (...) {
    return;
  }
  WaitForSingleObject(state.ready_event, INFINITE);
  state.thread_started = true;
}

void EnqueueOp(PendingOp op, bool start_thread) {
  OverlayState& state = State();
  if (start_thread) EnsureOverlayThread(state);
  HWND hwnd = nullptr;
  {
    std::lock_guard lock(state.start_mutex);
    if (state.thread_started) {
      hwnd = state.hwnd.load(std::memory_order_acquire);
    }
  }
  if (!hwnd) return;
  {
    std::lock_guard lock(state.pending_mutex);
    state.pending.push_back(std::move(op));
  }
  PostMessageW(hwnd, kOverlayRefreshMessage, 0, 0);
}

}  // namespace

void HostAnnotationAddStroke(int display_left, int display_top,
                             int display_width, int display_height,
                             const HostAnnotationStroke& stroke) {
  if (display_width <= 0 || display_height <= 0 || stroke.points.empty()) {
    return;
  }
  PendingOp op;
  op.type = PendingOpType::kAdd;
  op.left = display_left;
  op.top = display_top;
  op.width = display_width;
  op.height = display_height;
  op.stroke = stroke;
  EnqueueOp(std::move(op), true);
}

void HostAnnotationUndo() {
  PendingOp op;
  op.type = PendingOpType::kUndo;
  EnqueueOp(std::move(op), false);
}

void HostAnnotationClear() {
  PendingOp op;
  op.type = PendingOpType::kClear;
  EnqueueOp(std::move(op), false);
}

}  // namespace crossdesk

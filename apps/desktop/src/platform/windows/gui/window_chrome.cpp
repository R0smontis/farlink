#include "window_chrome.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>

#include <cmath>
#include <memory>
#include <utility>

namespace crossdesk {
namespace {

constexpr UINT_PTR kStreamChromeSubclassId = 2;
constexpr float kTitlebarLogicalHeight = 32.0f;
constexpr float kCaptionClusterLogicalWidth = 138.0f;

struct StreamChromeState {
  std::function<bool()> titlebar_active;
  float right_controls_logical_width = 328.0f;

  bool IsCustomFrameActive(HWND window) const {
    if (!titlebar_active || !titlebar_active()) return false;
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    return (style & WS_CAPTION) == WS_CAPTION &&
           (style & WS_THICKFRAME) == WS_THICKFRAME;
  }
};

void ApplyDwmFrameShadow(HWND window) {
  // A 1 px top glass margin keeps the native DWM drop shadow and Windows 11
  // rounded corners after WM_NCCALCSIZE removes the native top caption bar.
  const MARGINS margins{0, 0, 1, 0};
  DwmExtendFrameIntoClientArea(window, &margins);
}

LRESULT CALLBACK StreamChromeSubclassProc(HWND window, UINT message,
                                          WPARAM wparam, LPARAM lparam,
                                          UINT_PTR subclass_id,
                                          DWORD_PTR reference_data) {
  auto* state = reinterpret_cast<StreamChromeState*>(reference_data);
  if (message == WM_NCCALCSIZE && wparam == TRUE && state &&
      state->IsCustomFrameActive(window)) {
    auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
    const LONG original_top = params->rgrc[0].top;
    const LRESULT result = DefSubclassProc(window, message, wparam, lparam);
    if (result != 0) return result;
    if (IsZoomed(window)) {
      const UINT dpi = GetDpiForWindow(window);
      const int frame_y = GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) +
                          GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
      params->rgrc[0].top = original_top + frame_y;
    } else {
      // Keep Windows' exact left/right/bottom resize borders and drop only the
      // native top caption bar so Slint paints a single 32 px Windows titlebar.
      params->rgrc[0].top = original_top;
    }
    return 0;
  }

  if (message == WM_NCHITTEST && state && state->IsCustomFrameActive(window)) {
    const LRESULT base = DefSubclassProc(window, message, wparam, lparam);
    if (base != HTCLIENT) return base;
    POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    if (!ScreenToClient(window, &pt)) return base;
    RECT client{};
    if (!GetClientRect(window, &client)) return base;
    const UINT dpi = GetDpiForWindow(window);
    const float scale = dpi > 0 ? static_cast<float>(dpi) / 96.0f : 1.0f;
    const int titlebar_h =
        static_cast<int>(std::lround(kTitlebarLogicalHeight * scale));
    if (pt.y < 0 || pt.y >= titlebar_h) return HTCLIENT;

    if (!IsZoomed(window)) {
      const int caption_w =
          static_cast<int>(std::lround(kCaptionClusterLogicalWidth * scale));
      const int top_border = static_cast<int>(
          std::lround((pt.x >= client.right - caption_w ? 2.0f : 5.0f) * scale));
      const int corner_w = static_cast<int>(std::lround(8.0f * scale));
      if (pt.y < top_border) {
        if (pt.x < corner_w) return HTTOPLEFT;
        if (pt.x >= client.right - corner_w) return HTTOPRIGHT;
        return HTTOP;
      }
    }

    const int controls_w = static_cast<int>(
        std::lround(state->right_controls_logical_width * scale));
    if (pt.x < client.right - controls_w) {
      return HTCAPTION;
    }
    return HTCLIENT;
  }

  if (message == WM_DWMCOMPOSITIONCHANGED) {
    ApplyDwmFrameShadow(window);
  }

  if (message == WM_NCDESTROY) {
    const LRESULT result = DefSubclassProc(window, message, wparam, lparam);
    RemoveWindowSubclass(window, StreamChromeSubclassProc, subclass_id);
    delete state;
    return result;
  }

  return DefSubclassProc(window, message, wparam, lparam);
}

}  // namespace

bool ConfigureWindowsStreamChrome(HWND window,
                                  std::function<bool()> titlebar_active,
                                  float right_controls_logical_width) {
  if (!window) {
    return false;
  }
  DWORD_PTR existing = 0;
  if (GetWindowSubclass(window, StreamChromeSubclassProc,
                        kStreamChromeSubclassId, &existing)) {
    if (auto* state = reinterpret_cast<StreamChromeState*>(existing)) {
      state->titlebar_active = std::move(titlebar_active);
      state->right_controls_logical_width = right_controls_logical_width;
    }
    return true;
  }

  auto state = std::make_unique<StreamChromeState>();
  state->titlebar_active = std::move(titlebar_active);
  state->right_controls_logical_width = right_controls_logical_width;
  if (!SetWindowSubclass(window, StreamChromeSubclassProc,
                         kStreamChromeSubclassId,
                         reinterpret_cast<DWORD_PTR>(state.get()))) {
    return false;
  }
  const auto* installed = state.release();

  RECT before_client{};
  RECT before_window{};
  const bool have_rects = GetClientRect(window, &before_client) &&
                          GetWindowRect(window, &before_window);

  ApplyDwmFrameShadow(window);
  SetWindowPos(window, nullptr, 0, 0, 0, 0,
               SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                   SWP_NOACTIVATE);

  // Removing the native top caption bar expands the client area by the removed
  // caption height. Shrink the outer frame by that exact delta on first attach
  // so the client area keeps its requested 16:9 + 32 px dimensions.
  RECT after_client{};
  if (have_rects && installed->IsCustomFrameActive(window) &&
      !IsZoomed(window) && GetClientRect(window, &after_client)) {
    const int delta_h = after_client.bottom - before_client.bottom;
    if (delta_h > 0) {
      const int outer_w = before_window.right - before_window.left;
      const int outer_h = (before_window.bottom - before_window.top) - delta_h;
      if (outer_h > 0) {
        SetWindowPos(window, nullptr, 0, 0, outer_w, outer_h,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
      }
    }
  }
  return true;
}

}  // namespace crossdesk

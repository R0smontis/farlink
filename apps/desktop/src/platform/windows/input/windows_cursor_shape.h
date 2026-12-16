#ifndef CROSSDESK_WINDOWS_CURSOR_SHAPE_H_
#define CROSSDESK_WINDOWS_CURSOR_SHAPE_H_

#include <windows.h>

#include <remote_cursor_shape.h>

namespace crossdesk {

struct WindowsSystemCursorHandles {
  WindowsSystemCursorHandles()
      : arrow(LoadCursorW(nullptr, IDC_ARROW)),
        ibeam(LoadCursorW(nullptr, IDC_IBEAM)),
        hand(LoadCursorW(nullptr, IDC_HAND)),
        wait(LoadCursorW(nullptr, IDC_WAIT)),
        appstarting(LoadCursorW(nullptr, IDC_APPSTARTING)),
        cross(LoadCursorW(nullptr, IDC_CROSS)),
        sizewe(LoadCursorW(nullptr, IDC_SIZEWE)),
        sizens(LoadCursorW(nullptr, IDC_SIZENS)),
        sizenwse(LoadCursorW(nullptr, IDC_SIZENWSE)),
        sizenesw(LoadCursorW(nullptr, IDC_SIZENESW)),
        sizeall(LoadCursorW(nullptr, IDC_SIZEALL)),
        no(LoadCursorW(nullptr, IDC_NO)),
        help(LoadCursorW(nullptr, IDC_HELP)),
        uparrow(LoadCursorW(nullptr, IDC_UPARROW)) {}

  HCURSOR arrow;
  HCURSOR ibeam;
  HCURSOR hand;
  HCURSOR wait;
  HCURSOR appstarting;
  HCURSOR cross;
  HCURSOR sizewe;
  HCURSOR sizens;
  HCURSOR sizenwse;
  HCURSOR sizenesw;
  HCURSOR sizeall;
  HCURSOR no;
  HCURSOR help;
  HCURSOR uparrow;
};

inline const WindowsSystemCursorHandles& CachedWindowsSystemCursorHandles() {
  static const WindowsSystemCursorHandles handles;
  return handles;
}

inline HCURSOR CachedWindowsArrowCursor() {
  return CachedWindowsSystemCursorHandles().arrow;
}

inline RemoteCursorShape ShapeFromWindowsCursor(HCURSOR cursor) {
  if (!cursor) return RemoteCursorShape::default_cursor;
  const auto& handles = CachedWindowsSystemCursorHandles();
  if (cursor == handles.help) return RemoteCursorShape::help;
  if (cursor == handles.hand) return RemoteCursorShape::pointer;
  if (cursor == handles.appstarting) return RemoteCursorShape::progress;
  if (cursor == handles.wait) return RemoteCursorShape::wait;
  if (cursor == handles.cross) return RemoteCursorShape::crosshair;
  if (cursor == handles.ibeam) return RemoteCursorShape::text;
  if (cursor == handles.no) return RemoteCursorShape::not_allowed;
  if (cursor == handles.sizeall) return RemoteCursorShape::move;
  if (cursor == handles.sizewe) return RemoteCursorShape::ew_resize;
  if (cursor == handles.sizens) return RemoteCursorShape::ns_resize;
  if (cursor == handles.sizenesw) return RemoteCursorShape::nesw_resize;
  if (cursor == handles.sizenwse) return RemoteCursorShape::nwse_resize;
  if (cursor == handles.uparrow) return RemoteCursorShape::n_resize;
  if (cursor == handles.arrow) return RemoteCursorShape::default_cursor;
  return RemoteCursorShape::default_cursor;
}

}  // namespace crossdesk

#endif  // CROSSDESK_WINDOWS_CURSOR_SHAPE_H_

/*
 * Copyright (c) 2026 Farlink Contributors.
 */

#ifndef CROSSDESK_PLATFORM_MACOS_GUI_MACOS_CURSOR_SYNC_H_
#define CROSSDESK_PLATFORM_MACOS_GUI_MACOS_CURSOR_SYNC_H_

#include <cstddef>
#include <cstdint>
#include <memory>

#include <remote_cursor_shape.h>

namespace crossdesk {

// Returns the pointer position in logical view coordinates (top-left origin)
// only when |appkit_view|'s window is visible, non-miniaturized, and the
// topmost window directly beneath the system cursor.
bool MacNativePointerPosition(void* appkit_view, float* out_x, float* out_y);

// Synchronizes the remote host's cursor appearance onto macOS's native pointer
// (NSCursor) while hovering the remote video surface in active control mode.
// Supports both all 29 semantic RemoteCursorShape values (including macOS 15+
// diagonal resize cursors) and custom RGBA8 cursor bitmaps with HiDPI scale
// and hotspot alignment cached in a bounded 64-entry LRU table.
// Automatically restores NSCursor.arrowCursor over menus, titlebar, modals,
// watch-only mode, outside the video rect, or when the window resigns key.
class MacCursorSync {
 public:
  MacCursorSync();
  ~MacCursorSync();

  MacCursorSync(const MacCursorSync&) = delete;
  MacCursorSync& operator=(const MacCursorSync&) = delete;

  void Attach(void* appkit_view);
  void Detach();

  // Updates the video surface rectangle in logical top-left view coordinates
  // used to gate re-assertion inside the local mouse-move event monitor.
  void SetVideoSurfaceRect(float x, float y, float width, float height);

  // Applies or clears the remote cursor override.
  // When |active| is false, immediately restores the system arrow cursor.
  // When |image_hash| != 0, looks up or decodes |rgba| (straight RGBA8) into
  // a HiDPI-aware NSCursor; falls back to |shape| if no bitmap is available.
  void UpdateCursor(bool active, RemoteCursorShape shape, uint64_t image_hash,
                    uint16_t width, uint16_t height, int16_t hotspot_x,
                    int16_t hotspot_y, float scale, const uint8_t* rgba,
                    std::size_t rgba_size);

  // Forces immediate restoration to NSCursor.arrowCursor (e.g. menu open,
  // watch mode entry, focus loss, window close).
  void RestoreDefault();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace crossdesk

#endif  // CROSSDESK_PLATFORM_MACOS_GUI_MACOS_CURSOR_SYNC_H_

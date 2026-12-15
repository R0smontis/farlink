#ifndef CROSSDESK_DXGI_CURSOR_STATE_H_
#define CROSSDESK_DXGI_CURSOR_STATE_H_

#include <cstdint>
#include <mutex>

namespace crossdesk {

// DXGI's Visible flag describes the separate hardware pointer, not the
// system cursor. When it is false, a visible system cursor can already be
// included in the desktop texture (for example, during window dragging).
// Share that distinction with the GUI thread without changing cursor input
// coordinates or the wire protocol.
class DxgiCursorState {
 public:
  void BeginOutput(void* monitor, bool software_cursor) {
    std::lock_guard<std::mutex> lock(mutex_);
    // Only use the legacy usbmmidd hint to avoid drawing a second host cursor.
    // It is never evidence that a controller should hide its local cursor.
    software_cursor_monitor_ = software_cursor ? monitor : nullptr;
    ClearPointerStateLocked();
  }

  void Update(int64_t last_mouse_update_time, bool separate_pointer_visible,
              void* monitor) {
    // PointerPosition is undefined on desktop-only updates. Retain the last
    // pointer state until DXGI actually reports another pointer update.
    if (last_mouse_update_time == 0) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (HiddenLocked()) return;
    if (separate_pointer_visible || !monitor) {
      if (separate_pointer_visible) software_cursor_monitor_ = nullptr;
      ClearPointerStateLocked();
      return;
    }
    // Clicks and drag transitions can briefly hide the pointer plane without
    // drawing a cursor into the desktop. Count only real updates on this output.
    if (pending_monitor_ != monitor) {
      ClearPointerStateLocked();
      pending_monitor_ = monitor;
    }
    if (!embedded_monitor_ && ++hidden_updates_ >= 3) embedded_monitor_ = monitor;
  }

  void Reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    ClearPointerStateLocked();
    software_cursor_monitor_ = nullptr;
  }

  void SetPrivacyCursorHidden(bool hidden) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (privacy_cursor_hidden_ == hidden) return;
    const bool previous = HiddenLocked();
    privacy_cursor_hidden_ = hidden;
    RefreshHiddenState(previous);
  }

  void SetExternalCursorHidden(bool hidden) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (external_cursor_hidden_ == hidden) return;
    const bool previous = HiddenLocked();
    external_cursor_hidden_ = hidden;
    RefreshHiddenState(previous);
  }

  bool LocalPrivacyCursorHidden() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return privacy_cursor_hidden_;
  }

  bool ExternalCursorHidden() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return external_cursor_hidden_;
  }

  void SetExternalControllerAvailable(bool available) {
    std::lock_guard<std::mutex> lock(mutex_);
    external_controller_available_ = available;
  }
  bool ExternalControllerAvailable() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return external_controller_available_;
  }

  uint64_t CursorVisibilityRevision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return visibility_revision_;
  }

 private:
  bool HiddenLocked() const { return privacy_cursor_hidden_ || external_cursor_hidden_; }
  void ClearPointerStateLocked() {
    embedded_monitor_ = nullptr;
    pending_monitor_ = nullptr;
    hidden_updates_ = 0;
  }
  void RefreshHiddenState(bool previous) {
    if (previous == HiddenLocked()) return;
    ++visibility_revision_;
    ClearPointerStateLocked();
  }

 public:
  bool PrivacyCursorHidden() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return HiddenLocked();
  }

  bool ShouldDrawCursor(bool system_cursor_visible, void* cursor_monitor,
                        bool requested_embedded = false) const {
    std::lock_guard<std::mutex> lock(mutex_);
    // MagShowSystemCursor(FALSE) hides the local pointer plane without changing
    // CURSOR_SHOWING. DXGI Visible=false then means hidden, not embedded in the
    // captured frame. Keep sending the application's cursor to the controller.
    // CURSOR_SHOWING still takes precedence when the application hides it.
    if (HiddenLocked()) return system_cursor_visible;
    // A hidden cursor or a pointer on another monitor also makes DXGI report
    // Visible=false. Only suppress a visible cursor on the captured monitor.
    return system_cursor_visible &&
           (!cursor_monitor || (embedded_monitor_ != cursor_monitor &&
            (!requested_embedded || software_cursor_monitor_ != cursor_monitor)));
  }

 private:
  mutable std::mutex mutex_;
  void* embedded_monitor_ = nullptr;
  void* pending_monitor_ = nullptr;
  unsigned hidden_updates_ = 0;
  void* software_cursor_monitor_ = nullptr;
  bool privacy_cursor_hidden_ = false;
  bool external_cursor_hidden_ = false;
  bool external_controller_available_ = false;
  uint64_t visibility_revision_ = 0;
};

inline DxgiCursorState& SharedDxgiCursorState() {
  static DxgiCursorState state;
  return state;
}

}  // namespace crossdesk

#endif  // CROSSDESK_DXGI_CURSOR_STATE_H_

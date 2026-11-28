/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */

#ifndef _CURSOR_MODE_HOST_H_
#define _CURSOR_MODE_HOST_H_

#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <remote_action.h>

namespace crossdesk {

// True when this build implements the runtime capture-cursor switch needed by
// the host side of cursor-mode negotiation (Windows and macOS today).
bool HostCursorModeCaptureSupported();

// Truthful, bounded probe of the host's frontmost application. True only when
// a normal application window covers an entire active display. Callers
// throttle this; it is never a per-frame query.
bool HostForegroundAppIsFullscreen();

// Resolves the cursor policy of one shared capture for every connected
// controller. The capture is a single pipeline, so the effective policy is
// the union of all requests: if any controller (or a web viewer that requires
// a burnt-in cursor) needs embedded frames, every viewer receives embedded
// frames and is told so, which prevents a second locally drawn cursor.
//
// Thread-safe: requests arrive on transport callbacks; the UI tick sets the
// environment flags, reads transitions and acknowledges successful sends.
class CursorModeHost {
 public:
  struct State {
    CursorMode requested = CursorMode::smart;
    bool embedded = false;

    bool operator==(const State& other) const {
      return requested == other.requested && embedded == other.embedded;
    }
    bool operator!=(const State& other) const { return !(*this == other); }
  };

  struct Transition {
    std::string remote_id;
    CursorMode requested = CursorMode::smart;
    bool embedded = false;
  };

  // Records a controller's requested mode. Invalid modes and oversized maps
  // are rejected. Returns true when the request is new or changed; a repeated
  // request still forces a fresh acknowledgement so a reconnect or a lost
  // state message cannot leave the controller waiting forever.
  bool SetControllerRequest(const std::string& remote_id, CursorMode mode);
  void RemoveController(const std::string& remote_id);
  bool HasController(const std::string& remote_id) const;
  bool HasSmartRequest() const;
  void Clear();

  // Web viewers cannot negotiate: their video must carry the cursor. This is
  // an environment input, not a per-controller request.
  void SetWebCaptureForced(bool forced);
  bool web_capture_forced() const;

  // At least one connected desktop controller has not negotiated cursor
  // modes. Such a controller draws the cursor itself based on the pre-mode
  // protocol, so a new controller must not silently flip its shared video to
  // embedded capture. A web viewer still wins: it cannot draw at all.
  void SetUnnegotiatedControllersPresent(bool present);
  bool unnegotiated_controllers_present() const;

  // Frontmost full-screen signal used only to resolve smart mode. Ordinary
  // desktop applications stay in controller (locally drawn) mode.
  void SetSmartFullscreen(bool fullscreen);
  bool smart_fullscreen() const;

  CursorMode Resolve(CursorMode mode) const;
  // Requested policy for the shared capture pipeline. The tick feeds this to
  // the backend; acknowledgements never report it directly.
  bool DesiredEmbedded() const;
  // Actual applied capture state. The tick publishes the backend's completed
  // state here; acknowledgements and their transitions use only this value,
  // so an asynchronous ScreenCaptureKit update or a backend that force-embeds
  // the cursor (GDI software-cursor composition) is never misreported.
  void SetCaptureEmbedded(bool embedded);
  bool capture_embedded() const;

  // Every requested controller whose last acknowledged state differs from the
  // actual applied capture state (capture_embedded_). A controller that has
  // never been acknowledged is included after its first request.
  std::vector<Transition> PendingTransitions() const;

  // Stores the acknowledged state only if it still matches current policy.
  // Returns true when the acknowledgement is current.
  bool Acknowledge(const std::string& remote_id, CursorMode requested,
                   bool embedded);

 private:
  bool AnyControllerWantsEmbeddedLocked() const;

  mutable std::mutex mutex_;
  std::map<std::string, CursorMode> requests_;
  std::map<std::string, State> acknowledged_;
  bool web_capture_forced_ = false;
  bool unnegotiated_controllers_present_ = false;
  bool smart_fullscreen_ = false;
  bool capture_embedded_ = false;
};

}  // namespace crossdesk

#endif

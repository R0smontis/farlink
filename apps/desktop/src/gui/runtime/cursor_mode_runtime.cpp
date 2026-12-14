/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "runtime/gui_runtime.h"

#include <algorithm>
#include <chrono>
#include <shared_mutex>
#include <string>

#include <remote_action.h>

#include "rd_log.h"
#include "runtime/cursor_mode_host.h"

namespace crossdesk {
namespace {

// Smart mode samples the host foreground at most once per second. Ordinary
// desktop applications resolve to controller-side cursor drawing; only a
// frontmost full-screen application resolves to host-side embedded capture.
constexpr auto kSmartCursorProbeInterval = std::chrono::seconds(1);
// A failed reliable send is retried on the next tick, bounded so a stalled
// transport cannot make the host spin on the same acknowledgement.
constexpr auto kCursorModeAckRetryInterval = std::chrono::milliseconds(500);

bool IsWebControllerId(const std::string& remote_id) {
  return remote_id.find("web") != std::string::npos;
}

}  // namespace

void GuiRuntime::RequestHostCursorMode(const std::string& remote_id,
                                       CursorMode mode) {
  if (!HostCursorModeCaptureSupported() || remote_id.empty()) return;
  if (!IsAuthorizedController(remote_id)) return;
  const int raw = static_cast<int>(mode);
  if (raw < static_cast<int>(CursorMode::smart) ||
      raw > static_cast<int>(CursorMode::host))
    return;
  const bool changed = cursor_modes_.SetControllerRequest(remote_id, mode);
  // Even an unchanged repeated request cleared the acknowledged state inside
  // SetControllerRequest, so the tick below re-sends the current policy.
  if (!changed) return;
  // A new smart request must not inherit a probe result from an idle period.
  // Only the flag crosses threads; the probe timestamp stays UI-owned.
  cursor_mode_smart_probe_pending_.store(true, std::memory_order_relaxed);
  LOG_INFO("Host cursor mode requested: controller={} mode={}", remote_id, raw);
}

void GuiRuntime::HandleCursorModes() {
  bool web_capture_forced = false;
  bool unnegotiated_controller_present = false;
  {
    std::shared_lock lock(connection_status_mutex_);
    for (const auto& [remote_id, status] : connection_status_) {
      if (status != MiniRtcConnectionStatus::MiniRtcConnectionConnected) continue;
      // Mirrored IDs use the service's capture pipeline. They cannot negotiate
      // this frontend's LAN capture and must not pin it to separate mode.
      if (managed_host_frontend_ && remote_id.rfind("lan/", 0) != 0) continue;
      if (IsWebControllerId(remote_id)) {
        web_capture_forced = true;
        continue;
      }
      // A connected desktop controller that has not requested a mode still
      // uses its pre-mode local cursor drawing. Do not silently change its
      // shared video by embedding the cursor for a newer peer.
      if (!cursor_modes_.HasController(remote_id))
        unnegotiated_controller_present = true;
    }
  }
  // A web viewer consumes the encoded frames and cannot draw its own cursor;
  // its presence therefore forces embedded capture for every viewer of this
  // shared pipeline. Desktop controllers are told the effective value so
  // they never draw a second cursor.
  cursor_modes_.SetWebCaptureForced(web_capture_forced);
  cursor_modes_.SetUnnegotiatedControllersPresent(unnegotiated_controller_present);

  const bool supported = HostCursorModeCaptureSupported();
  const bool force_probe =
      cursor_mode_smart_probe_pending_.exchange(false, std::memory_order_relaxed);
  if (supported && cursor_modes_.HasSmartRequest()) {
    const auto now = std::chrono::steady_clock::now();
    if (force_probe ||
        next_smart_cursor_probe_ == std::chrono::steady_clock::time_point{} ||
        now >= next_smart_cursor_probe_) {
      next_smart_cursor_probe_ = now + kSmartCursorProbeInterval;
      cursor_modes_.SetSmartFullscreen(HostForegroundAppIsFullscreen());
    }
  } else {
    next_smart_cursor_probe_ = {};
  }

  devices_.SetCaptureCursorRequested(cursor_modes_.DesiredEmbedded());
  // Acknowledge only what the capture backend actually completed. This lags
  // the request while ScreenCaptureKit reconfigures or a backend applies the
  // change on its own thread, and it includes hardware-forced embedding.
  cursor_modes_.SetCaptureEmbedded(devices_.CaptureCursorEmbedded());

  if (!supported) return;
  const auto now = std::chrono::steady_clock::now();
  if (now < next_cursor_mode_ack_retry_) return;
  const auto transitions = cursor_modes_.PendingTransitions();
  if (transitions.empty()) return;
  for (const auto& transition : transitions) {
    RemoteAction action{};
    action.type = ControlType::cursor_mode_state;
    action.cursor_mode = transition.requested;
    action.cursor_embedded = transition.embedded;
    const auto message = action.to_json();
    if (message.empty()) continue;
    if (SendControllerData(transition.remote_id, message.data(),
                           message.size(),
                           control_data_label_.c_str()) != 0) {
      next_cursor_mode_ack_retry_ = now + kCursorModeAckRetryInterval;
      break;
    }
    if (cursor_modes_.Acknowledge(transition.remote_id,
                                  transition.requested,
                                  transition.embedded)) {
      // Reconciliation: the next cursor state for this controller must carry
      // a position even if recent input would normally suppress the echo.
      {
        std::lock_guard lock(cursor_position_refresh_mutex_);
        cursor_position_refresh_.insert(transition.remote_id);
      }
      LOG_INFO("Host cursor mode: controller={} requested={} embedded={}",
               transition.remote_id, static_cast<int>(transition.requested),
               transition.embedded);
    }
  }
}

bool GuiRuntime::TakeCursorPositionRefresh(const std::string& remote_id) {
  std::lock_guard lock(cursor_position_refresh_mutex_);
  return cursor_position_refresh_.erase(remote_id) != 0;
}

}  // namespace crossdesk

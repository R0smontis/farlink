/*
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "runtime/cursor_mode_host.h"

#include <algorithm>

namespace crossdesk {
namespace {

constexpr std::size_t kMaxCursorModeControllers = 64;

bool ValidCursorMode(CursorMode mode) {
  const int value = static_cast<int>(mode);
  return value >= static_cast<int>(CursorMode::smart) &&
         value <= static_cast<int>(CursorMode::host);
}

}  // namespace

bool CursorModeHost::SetControllerRequest(const std::string& remote_id,
                                          CursorMode mode) {
  if (remote_id.empty() || !ValidCursorMode(mode)) return false;
  std::lock_guard lock(mutex_);
  const auto found = requests_.find(remote_id);
  if (found == requests_.end() && requests_.size() >= kMaxCursorModeControllers)
    return false;
  const bool changed = found == requests_.end() || found->second != mode;
  requests_[remote_id] = mode;
  // Always force a new acknowledgement: the controller may have reconnected
  // and lost the previous state, or the previous send may have been lost.
  acknowledged_.erase(remote_id);
  return changed;
}

void CursorModeHost::RemoveController(const std::string& remote_id) {
  std::lock_guard lock(mutex_);
  requests_.erase(remote_id);
  acknowledged_.erase(remote_id);
}

bool CursorModeHost::HasController(const std::string& remote_id) const {
  std::lock_guard lock(mutex_);
  return requests_.find(remote_id) != requests_.end();
}

bool CursorModeHost::HasSmartRequest() const {
  std::lock_guard lock(mutex_);
  return std::any_of(requests_.begin(), requests_.end(), [](const auto& entry) {
    return entry.second == CursorMode::smart;
  });
}

void CursorModeHost::Clear() {
  std::lock_guard lock(mutex_);
  requests_.clear();
  acknowledged_.clear();
  web_capture_forced_ = false;
  unnegotiated_controllers_present_ = false;
  smart_fullscreen_ = false;
  capture_embedded_ = false;
}

void CursorModeHost::SetWebCaptureForced(bool forced) {
  std::lock_guard lock(mutex_);
  web_capture_forced_ = forced;
}

bool CursorModeHost::web_capture_forced() const {
  std::lock_guard lock(mutex_);
  return web_capture_forced_;
}

void CursorModeHost::SetUnnegotiatedControllersPresent(bool present) {
  std::lock_guard lock(mutex_);
  unnegotiated_controllers_present_ = present;
}

bool CursorModeHost::unnegotiated_controllers_present() const {
  std::lock_guard lock(mutex_);
  return unnegotiated_controllers_present_;
}

void CursorModeHost::SetSmartFullscreen(bool fullscreen) {
  std::lock_guard lock(mutex_);
  smart_fullscreen_ = fullscreen;
}

bool CursorModeHost::smart_fullscreen() const {
  std::lock_guard lock(mutex_);
  return smart_fullscreen_;
}

CursorMode CursorModeHost::Resolve(CursorMode mode) const {
  std::lock_guard lock(mutex_);
  if (mode != CursorMode::smart) return mode;
  return smart_fullscreen_ ? CursorMode::host : CursorMode::controller;
}

bool CursorModeHost::AnyControllerWantsEmbeddedLocked() const {
  return std::any_of(requests_.begin(), requests_.end(), [this](const auto& entry) {
    const CursorMode resolved =
        entry.second == CursorMode::smart
            ? (smart_fullscreen_ ? CursorMode::host : CursorMode::controller)
            : entry.second;
    return resolved == CursorMode::host;
  });
}

bool CursorModeHost::DesiredEmbedded() const {
  std::lock_guard lock(mutex_);
  // Web viewers must receive embedded frames. Without one, an unnegotiated
  // desktop controller pins the shared capture to separate frames so its
  // existing local cursor drawing keeps working unchanged.
  return web_capture_forced_ ||
         (!unnegotiated_controllers_present_ &&
          AnyControllerWantsEmbeddedLocked());
}

void CursorModeHost::SetCaptureEmbedded(bool embedded) {
  std::lock_guard lock(mutex_);
  capture_embedded_ = embedded;
}

bool CursorModeHost::capture_embedded() const {
  std::lock_guard lock(mutex_);
  return capture_embedded_;
}

std::vector<CursorModeHost::Transition>
CursorModeHost::PendingTransitions() const {
  std::lock_guard lock(mutex_);
  std::vector<Transition> transitions;
  transitions.reserve(requests_.size());
  for (const auto& [remote_id, request] : requests_) {
    // The echo keeps the requested enum; the embedded bit always describes
    // what the capture backend actually completed, including forced states.
    const State current{request, capture_embedded_};
    const auto acknowledged = acknowledged_.find(remote_id);
    if (acknowledged == acknowledged_.end() || acknowledged->second != current)
      transitions.push_back({remote_id, current.requested, current.embedded});
  }
  return transitions;
}

bool CursorModeHost::Acknowledge(const std::string& remote_id,
                                 CursorMode requested, bool embedded) {
  if (!ValidCursorMode(requested)) return false;
  std::lock_guard lock(mutex_);
  const auto found = requests_.find(remote_id);
  if (found == requests_.end()) return false;
  const State current{found->second, capture_embedded_};
  if (current.requested != requested || current.embedded != embedded)
    return false;
  acknowledged_[remote_id] = current;
  return true;
}

}  // namespace crossdesk

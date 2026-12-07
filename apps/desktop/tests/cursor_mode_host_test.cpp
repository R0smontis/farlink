/*
 * Deterministic tests for the host-side shared-capture cursor policy:
 * smart/host/controller resolution, forced web capture, unnegotiated
 * controllers, multi-controller unions, transition reporting, actual applied
 * capture state and stale acknowledgement rejection.
 *
 * Copyright (c) 2026 Farlink contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include <iostream>
#include <string>
#include <vector>

#include "runtime/cursor_mode_host.h"

namespace {

bool Expect(bool condition, const char* message) {
  if (condition) return true;
  std::cerr << "FAIL: " << message << '\n';
  return false;
}

bool Contains(const std::vector<crossdesk::CursorModeHost::Transition>& states,
              const std::string& remote_id, crossdesk::CursorMode requested,
              bool embedded) {
  for (const auto& state : states) {
    if (state.remote_id == remote_id && state.requested == requested &&
        state.embedded == embedded)
      return true;
  }
  return false;
}

// Simulates the capture backend completing the requested policy.
void ApplyActual(crossdesk::CursorModeHost& policy, bool embedded) {
  policy.SetCaptureEmbedded(embedded);
}

}  // namespace

int main() {
  using crossdesk::CursorMode;
  using crossdesk::CursorModeHost;

  bool ok = true;

  {
    CursorModeHost policy;
    ok &= Expect(!policy.DesiredEmbedded() && !policy.capture_embedded(),
                 "empty policy must not request or report embedding");
    ok &= Expect(policy.Resolve(CursorMode::controller) == CursorMode::controller &&
                     policy.Resolve(CursorMode::host) == CursorMode::host &&
                     policy.Resolve(CursorMode::smart) == CursorMode::controller,
                 "explicit modes must not be rewritten");
  }

  {
    // Ordinary desktop: smart resolves to controller-side drawing. Fullscreen
    // flips only the smart requester to host-side embedded capture.
    CursorModeHost policy;
    ok &= Expect(policy.SetControllerRequest("A", CursorMode::smart),
                 "smart request rejected");
    ok &= Expect(policy.HasSmartRequest(), "smart request not reported");
    ok &= Expect(!policy.DesiredEmbedded(),
                 "smart desktop must not request embedded capture");
    ApplyActual(policy, false);
    auto pending = policy.PendingTransitions();
    ok &= Expect(pending.size() == 1 &&
                     Contains(pending, "A", CursorMode::smart, false),
                 "initial smart state not pending");
    ok &= Expect(policy.Acknowledge("A", CursorMode::smart, false),
                 "smart desktop acknowledgement rejected");
    ok &= Expect(policy.PendingTransitions().empty(),
                 "acknowledged state still pending");

    policy.SetSmartFullscreen(true);
    ok &= Expect(policy.DesiredEmbedded(),
                 "fullscreen smart policy must request embedding");
    // Until the backend completes, the acknowledgement must keep reporting
    // the actual (old) state rather than the requested one.
    pending = policy.PendingTransitions();
    ok &= Expect(pending.empty(),
                 "unapplied request must not be acknowledged early");
    ApplyActual(policy, true);
    pending = policy.PendingTransitions();
    ok &= Expect(pending.size() == 1 &&
                     Contains(pending, "A", CursorMode::smart, true),
                 "completed fullscreen transition not reported with echo");

    // A stale acknowledgement (old embedded bit) must not clear the pending
    // transition or be stored as the current state.
    ok &= Expect(!policy.Acknowledge("A", CursorMode::smart, false),
                 "stale acknowledgement accepted");
    ok &= Expect(policy.PendingTransitions().size() == 1,
                 "stale acknowledgement cleared the transition");
    ok &= Expect(policy.Acknowledge("A", CursorMode::smart, true),
                 "current acknowledgement rejected");
    ok &= Expect(policy.PendingTransitions().empty(),
                 "current acknowledgement not stored");
  }

  {
    // Explicit controller mode never flips with fullscreen; explicit host mode
    // requests embedded capture.
    CursorModeHost policy;
    policy.SetSmartFullscreen(true);
    ok &= Expect(policy.SetControllerRequest("B", CursorMode::controller),
                 "controller request rejected");
    ok &= Expect(!policy.DesiredEmbedded(),
                 "controller mode must not embed even when fullscreen");
    ok &= Expect(policy.SetControllerRequest("C", CursorMode::host),
                 "host request rejected");
    ok &= Expect(policy.DesiredEmbedded(),
                 "host mode must request embedded capture");
  }

  {
    // A web viewer forces embedded capture for the shared pipeline, and every
    // negotiated controller sees the effective bit.
    CursorModeHost policy;
    policy.SetControllerRequest("A", CursorMode::controller);
    ApplyActual(policy, false);
    ok &= Expect(policy.Acknowledge("A", CursorMode::controller, false),
                 "initial separate acknowledgement rejected");
    policy.SetControllerRequest("B", CursorMode::controller);
    policy.Acknowledge("B", CursorMode::controller, false);
    ok &= Expect(!policy.DesiredEmbedded(), "no viewer requires embedding");

    policy.SetWebCaptureForced(true);
    ok &= Expect(policy.DesiredEmbedded(),
                 "web viewer must request embedded capture");
    ApplyActual(policy, true);
    const auto pending = policy.PendingTransitions();
    ok &= Expect(pending.size() == 2 &&
                     Contains(pending, "A", CursorMode::controller, true) &&
                     Contains(pending, "B", CursorMode::controller, true),
                 "forced embedding was not reported to every controller");
  }

  {
    // A controller that never negotiated a mode keeps its pre-mode local
    // cursor drawing; a newer host-mode request must not silently flip the
    // shared video. A web viewer remains mandatory embedding.
    CursorModeHost policy;
    policy.SetControllerRequest("new", CursorMode::host);
    policy.SetUnnegotiatedControllersPresent(true);
    ok &= Expect(!policy.DesiredEmbedded(),
                 "unnegotiated controller must pin the capture separate");
    policy.SetWebCaptureForced(true);
    ok &= Expect(policy.DesiredEmbedded(),
                 "web viewer must override the unnegotiated pin");
  }

  {
    // Hardware-forced embedding: the desired policy says separate but the
    // backend always composes the cursor. Acknowledgements report the actual
    // state so a controller never draws a second cursor.
    CursorModeHost policy;
    policy.SetControllerRequest("local", CursorMode::controller);
    ok &= Expect(!policy.DesiredEmbedded(),
                 "controller mode must request separate capture");
    ApplyActual(policy, true);
    const auto pending = policy.PendingTransitions();
    ok &= Expect(pending.size() == 1 &&
                     Contains(pending, "local", CursorMode::controller, true),
                 "hardware-forced embedding not acknowledged truthfully");
  }

  {
    // Disconnecting the only host-mode controller releases the shared capture
    // and reports the change to the remaining controller.
    CursorModeHost policy;
    policy.SetControllerRequest("host-mode", CursorMode::host);
    policy.SetControllerRequest("local", CursorMode::controller);
    ok &= Expect(policy.DesiredEmbedded(),
                 "host-mode controller must request embedding");
    ApplyActual(policy, true);
    auto pending = policy.PendingTransitions();
    ok &= Expect(pending.size() == 2 &&
                     Contains(pending, "host-mode", CursorMode::host, true) &&
                     Contains(pending, "local", CursorMode::controller, true),
                 "initial union not reported");
    ok &= Expect(policy.Acknowledge("host-mode", CursorMode::host, true) &&
                     policy.Acknowledge("local", CursorMode::controller, true),
                 "initial union acknowledgements rejected");

    policy.RemoveController("host-mode");
    ApplyActual(policy, false);
    pending = policy.PendingTransitions();
    ok &= Expect(!policy.DesiredEmbedded(),
                 "removing the host-mode controller must release embedding");
    ok &= Expect(pending.size() == 1 &&
                     Contains(pending, "local", CursorMode::controller, false),
                 "released embedding not reported to the remaining controller");
    ok &= Expect(!policy.HasController("host-mode"),
                 "removed controller retained");
  }

  {
    // A repeated request is a retransmission: it must produce a fresh
    // acknowledgement even though the resolved policy is unchanged.
    CursorModeHost policy;
    policy.SetControllerRequest("A", CursorMode::host);
    ApplyActual(policy, true);
    ok &= Expect(policy.Acknowledge("A", CursorMode::host, true),
                 "host acknowledgement rejected");
    ok &= Expect(policy.PendingTransitions().empty(),
                 "acknowledged state pending");
    ok &= Expect(!policy.SetControllerRequest("A", CursorMode::host),
                 "unchanged request must not report a policy change");
    const auto pending = policy.PendingTransitions();
    ok &= Expect(pending.size() == 1 &&
                     Contains(pending, "A", CursorMode::host, true),
                 "repeated request did not force a new acknowledgement");
  }

  {
    // A delayed acknowledgement from the previous mode must not satisfy a
    // replacement request, even when the capture bit also changed.
    CursorModeHost policy;
    policy.SetControllerRequest("A", CursorMode::host);
    ApplyActual(policy, true);
    ok &= Expect(policy.Acknowledge("A", CursorMode::host, true),
                 "initial host acknowledgement rejected");
    policy.SetControllerRequest("A", CursorMode::controller);
    ApplyActual(policy, false);
    ok &= Expect(!policy.Acknowledge("A", CursorMode::host, true),
                 "delayed acknowledgement from old mode accepted");
    ok &= Expect(Contains(policy.PendingTransitions(), "A",
                          CursorMode::controller, false),
                 "old-mode acknowledgement cleared replacement transition");
    ok &= Expect(policy.Acknowledge("A", CursorMode::controller, false),
                 "replacement controller acknowledgement rejected");
  }

  {
    // Invalid identifiers and mode values are rejected without touching the
    // effective policy.
    CursorModeHost policy;
    ok &= Expect(!policy.SetControllerRequest("", CursorMode::host),
                 "empty controller id accepted");
    ok &= Expect(policy.SetControllerRequest("A", CursorMode::host),
                 "host mode rejected");
    ok &= Expect(!policy.SetControllerRequest(
                     "A", static_cast<CursorMode>(3)),
                 "out-of-range mode accepted");
    ok &= Expect(!policy.SetControllerRequest(
                     "A", static_cast<CursorMode>(-1)),
                 "negative mode accepted");
    ok &= Expect(policy.HasController("A"),
                 "valid request lost after invalid ones");
  }

  {
    CursorModeHost policy;
    policy.SetControllerRequest("A", CursorMode::host);
    policy.SetWebCaptureForced(true);
    policy.SetUnnegotiatedControllersPresent(true);
    policy.SetCaptureEmbedded(true);
    policy.Clear();
    ok &= Expect(!policy.DesiredEmbedded() && !policy.HasController("A") &&
                     !policy.web_capture_forced() &&
                     !policy.unnegotiated_controllers_present() &&
                     !policy.capture_embedded(),
                 "Clear left policy state behind");
  }

  if (!ok) return 1;
  std::cout << "cursor_mode_host_test OK\n";
  return 0;
}

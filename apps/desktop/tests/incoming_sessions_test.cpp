#include "runtime/incoming_confirmation.h"
#include "runtime/incoming_sessions.h"

#include <cstdlib>
#include <string>

namespace {

int TestIncomingConfirmation() {
  using Clock = crossdesk::IncomingConfirmation::Clock;
  using Status = crossdesk::IncomingConfirmation::Status;
  const auto t0 = Clock::time_point{};
  uint64_t next = 10;

  crossdesk::IncomingConfirmation none;
  if (none.IsRequired() || !none.IsAdmitted() ||
      none.Advance(true, true, t0, next) != Status::not_required) {
    return EXIT_FAILURE;
  }

  crossdesk::IncomingConfirmation pending;
  pending.Require();
  if (!pending.IsRequired() || pending.IsAdmitted()) return EXIT_FAILURE;
  if (pending.Advance(true, true, t0, next) != Status::waiting ||
      pending.ticket() != 11 || !pending.Awaiting(t0) ||
      pending.RemainingSeconds(t0) != 30) {
    return EXIT_FAILURE;
  }
  if (pending.Decide(999, true, t0)) return EXIT_FAILURE;
  if (!pending.Decide(11, true, t0 + std::chrono::seconds(5)) || !pending.IsAdmitted()) {
    return EXIT_FAILURE;
  }
  // Already-allowed sessions remain admitted even past timeout or UI/policy toggles.
  if (pending.Advance(false, false, t0 + std::chrono::seconds(60), next) != Status::allowed ||
      pending.RemainingSeconds(t0 + std::chrono::seconds(6)) != 0) {
    return EXIT_FAILURE;
  }

  crossdesk::IncomingConfirmation denied;
  denied.Require();
  if (denied.Advance(true, true, t0, next) != Status::waiting ||
      !denied.Decide(12, false, t0 + std::chrono::seconds(1)) ||
      denied.IsAdmitted() ||
      denied.Advance(true, true, t0 + std::chrono::seconds(2), next) != Status::denied ||
      std::string(crossdesk::IncomingConfirmation::Rejection(Status::denied)) !=
          "local_confirmation_denied") {
    return EXIT_FAILURE;
  }

  crossdesk::IncomingConfirmation expired;
  expired.Require();
  if (expired.Advance(true, true, t0, next) != Status::waiting ||
      expired.Advance(true, true, t0 + crossdesk::IncomingConfirmation::kTimeout, next) !=
          Status::expired ||
      expired.Decide(13, true, t0 + crossdesk::IncomingConfirmation::kTimeout) ||
      std::string(crossdesk::IncomingConfirmation::Rejection(Status::expired)) !=
          "local_confirmation_timeout") {
    return EXIT_FAILURE;
  }

  crossdesk::IncomingConfirmation unavailable;
  unavailable.Require();
  if (unavailable.Advance(true, false, t0, next) != Status::unavailable ||
      std::string(crossdesk::IncomingConfirmation::Rejection(Status::unavailable)) !=
          "local_confirmation_unavailable") {
    return EXIT_FAILURE;
  }

  crossdesk::IncomingConfirmation policy_changed;
  policy_changed.Require();
  if (policy_changed.Advance(false, true, t0, next) != Status::policy_changed ||
      std::string(crossdesk::IncomingConfirmation::Rejection(Status::policy_changed)) !=
          "local_confirmation_policy_changed") {
    return EXIT_FAILURE;
  }

  return EXIT_SUCCESS;
}

}  // namespace

int main() {
  if (TestIncomingConfirmation() != EXIT_SUCCESS) return EXIT_FAILURE;

  {
    crossdesk::IncomingSessions s;
    const auto mac = s.Connected("lan/mac", 1);
    const auto phone = s.Connected("phone", 2);
    s.SetMedia("lan/mac", true, false);
    s.SetMedia("phone", true, false);
    using Delivery = crossdesk::IncomingSessions::VideoDelivery;
    if (s.PrepareVideoFrame("lan/mac", 0) != Delivery::keyframe ||
        s.PrepareVideoFrame("phone", 0) != Delivery::keyframe) return EXIT_FAILURE;
    int primary = 1, virtual_panel = 2, other = 3;
    if (!s.SelectDisplay("phone", phone, 1, &virtual_panel) ||
        s.Display("lan/mac") != 0 || s.Display("phone") != 1) return EXIT_FAILURE;
    if (s.PrepareVideoFrame("phone", 0) != Delivery::skip ||
        s.PrepareVideoFrame("lan/mac", 0) != Delivery::normal ||
        s.PrepareVideoFrame("phone", 1) != Delivery::keyframe ||
        !s.SelectDisplay("phone", phone, 1, &virtual_panel) ||
        s.PrepareVideoFrame("phone", 1) != Delivery::normal) return EXIT_FAILURE;
    for (int frame = 0; frame < 1200; ++frame) {
      if (!s.AcceptsDisplay("lan/mac", 0) || s.AcceptsDisplay("lan/mac", 1) ||
          s.AcceptsDisplay("phone", 0) || !s.AcceptsDisplay("phone", 1))
        return EXIT_FAILURE;
    }
    if (!s.SelectDisplay("lan/mac", mac, 2, &other) ||
        s.Display("phone") != 1) return EXIT_FAILURE;
    if (!s.SelectDisplay("phone", phone, 0, &primary) ||
        s.Display("lan/mac") != 2) return EXIT_FAILURE;
    if (!s.SelectDisplay("phone", phone, 2, &other) ||
        !s.AcceptsDisplay("lan/mac", 2) || !s.AcceptsDisplay("phone", 2))
      return EXIT_FAILURE;
    if (s.PrepareVideoFrame("lan/mac", 2) != Delivery::keyframe ||
        s.PrepareVideoFrame("phone", 2) != Delivery::keyframe ||
        s.PrepareVideoFrame("lan/mac", 2) != Delivery::normal) return EXIT_FAILURE;
    const std::vector<std::string> viewers{"lan/mac", "phone"};
    const auto shared = s.VideoRoutes(viewers);
    if (shared.size() != 1 || shared.at(2) != viewers) return EXIT_FAILURE;
    if (!s.SelectDisplay("phone", phone, 1, &virtual_panel)) return EXIT_FAILURE;
    const auto parallel = s.VideoRoutes(viewers);
    if (parallel.size() != 2 || parallel.at(1) != std::vector<std::string>{"phone"} ||
        parallel.at(2) != std::vector<std::string>{"lan/mac"}) return EXIT_FAILURE;
    s.SetMedia("phone", false, true);
    if (s.PrepareVideoFrame("phone", 1) != Delivery::skip) return EXIT_FAILURE;
    const auto solo = s.VideoRoutes(viewers);
    if (solo.size() != 1 || solo.at(2) != parallel.at(2)) return EXIT_FAILURE;
    s.SetMedia("phone", true, false);
    struct Output { void* handle; int width = 1920, height = 1080; uint64_t session_binding = 0; };
    std::vector<Output> displays{{&primary}, {&virtual_panel}, {&other}};
    s.ReconcileDisplays(displays);
    if (s.Display("phone") != 1 || s.Display("lan/mac") != 2) return EXIT_FAILURE;
    if (s.PrepareVideoFrame("phone", 1) != Delivery::keyframe) return EXIT_FAILURE;
    displays[1].handle = nullptr;
    s.ReconcileDisplays(displays);
    if (s.Display("phone") || s.Display("lan/mac") != 2) return EXIT_FAILURE;
    if (s.PrepareVideoFrame("phone", 1) != Delivery::skip ||
        s.PrepareVideoFrame("phone", 0) != Delivery::keyframe ||
        s.PrepareVideoFrame("lan/mac", 2) != Delivery::normal) return EXIT_FAILURE;
    // Adding a second wireless display momentarily leaves only DISPLAY1.
    // Even a recycled OS handle must not reattach the old admission.
    if (!s.SelectDisplay("phone", phone, 1, &virtual_panel, 17)) return EXIT_FAILURE;
    displays[1] = {&virtual_panel, 3200, 2136, 17};
    s.ReconcileDisplays(displays);
    if (s.PrepareVideoFrame("phone", 1) != Delivery::keyframe) return EXIT_FAILURE;
    auto previous = displays;
    displays[1].width = 2560;
    if (!s.ReconcileDisplays(displays, &previous).empty() ||
        s.PrepareVideoFrame("phone", 1) != Delivery::keyframe ||
        s.PrepareVideoFrame("lan/mac", 2) != Delivery::normal) return EXIT_FAILURE;
    displays[1].width = 0;
    if (s.ReconcileDisplays(displays) != std::vector<std::string>{"phone"} ||
        !s.ReconcileDisplays(displays).empty() || !s.WantsVideo("phone") ||
        s.Display("phone") >= 0 || s.AcceptsDisplay("phone", -1) || s.AcceptsDisplay("phone", 0) ||
        s.PrepareVideoFrame("phone", 0) != Delivery::skip ||
        s.PrepareVideoFrame("phone", 1) != Delivery::skip ||
        s.VideoRoutes(viewers) != solo) return EXIT_FAILURE;
    displays[1] = {&virtual_panel, 3200, 2136, 18};
    s.ReconcileDisplays(displays);
    if (s.Display("phone") >= 0 || s.VideoRoutes(viewers) != solo) return EXIT_FAILURE;
    int replacement_handle = 0;
    displays[1] = {&replacement_handle, 3200, 2136, 17};
    s.ReconcileDisplays(displays);
    if (s.Display("phone") != 1 || s.VideoRoutes(viewers) != parallel ||
        s.PrepareVideoFrame("phone", 0) != Delivery::skip ||
        s.PrepareVideoFrame("phone", 1) != Delivery::keyframe ||
        s.PrepareVideoFrame("phone", 1) != Delivery::normal ||
        s.PrepareVideoFrame("lan/mac", 2) != Delivery::normal) return EXIT_FAILURE;
    s.ReconcileDisplays(std::vector<Output>{{&primary}});
    if (s.Display("phone") >= 0 || !s.SelectDisplay("phone", phone, 0, &primary))
      return EXIT_FAILURE;
    s.ReconcileDisplays(displays);
    if (s.Display("phone") != 0) return EXIT_FAILURE;
    s.Remove("lan/mac");
    if (s.PrepareVideoFrame("lan/mac", 2) != Delivery::skip ||
        s.Display("lan/mac") >= 0) return EXIT_FAILURE;
    const auto after_disconnect = s.VideoRoutes(viewers);
    if (after_disconnect.size() != 1 || after_disconnect.at(0) != parallel.at(1))
      return EXIT_FAILURE;
    s.Connected("lan/mac", 3);
    if (s.SelectDisplay("lan/mac", mac, 2, &other) || s.Display("lan/mac")) return EXIT_FAILURE;
  }

  {
    using Sessions = crossdesk::IncomingSessions;
    Sessions s;
    s.SetAllowMultiControl(false);
    for (auto id : {"files", "observer", "lan/owner", "next", "other"}) s.Connected(id, 1);
    s.SetWatchOnly("observer", true);
    s.SetMedia("observer", true, false);
    s.SetMedia("lan/owner", true, true);
    const auto ticket = s.rows().at("next").ticket;
    s.SetMedia("next", true, true);
    s.SetMedia("other", true, false);
    if (s.WatchOnly("lan/owner") || !s.WatchOnly("next") ||
        s.SetWatchOnly("next", false) || s.ClipboardGrant("next") ||
        s.AcceptGamepad("next", ticket, 0, 1) || s.rows().at("observer").pending_control ||
        !s.rows().at("files").data_only()) return EXIT_FAILURE;
    s.Remove("lan/owner");
    s.ReconcileControl(Sessions::Clock::now());
    if (s.WatchOnly("next") || !s.WatchOnly("other") || !s.ClipboardGrant("next") ||
        !s.AcceptGamepad("next", ticket, 0, 1)) return EXIT_FAILURE;
    s.SetAllowMultiControl(true);
    s.ReconcileControl(Sessions::Clock::now());
    if (s.WatchOnly("other") || !s.WatchOnly("observer")) return EXIT_FAILURE;
    s.SetAllowMultiControl(false);
    s.SetWatchOnly("observer", false);
    if (!s.WatchOnly("observer") || s.WatchOnly("next") || s.WatchOnly("other"))
      return EXIT_FAILURE;
    const auto timed_out = s.ReconcileControl(Sessions::Clock::now() + std::chrono::seconds(16));
    if (timed_out.size() != 1 || timed_out.front().first != "observer" ||
        !s.Find("observer", timed_out.front().second)) return EXIT_FAILURE;
    s.Remove("next");
    s.Remove("other");
    if (!s.ReconcileControl(Sessions::Clock::now()).empty() || !s.WatchOnly("observer"))
      return EXIT_FAILURE;
  }

  crossdesk::IncomingSessions sessions;
  const auto admission = sessions.Connected("a", 12);
  sessions.Connected("b", 27);
  if (sessions.WantsVideo("a") || sessions.WantsAudio("a") || sessions.ClipboardGrant("a") ||
      sessions.FileTransferTicket("a") != admission || sessions.SetMedia("a", false, false))
    return EXIT_FAILURE;
  sessions.SetMedia("a", true, true);
  sessions.SetMedia("b", true, false);
  if (!sessions.WantsAudio("a") || sessions.WantsAudio("b") || !sessions.WantsVideo("b"))
    return EXIT_FAILURE;
  const auto before_pause = sessions.ClipboardGrant("a");
  sessions.SetMedia("a", false, false);
  if (!sessions.rows().at("a").data_only() || sessions.ClipboardGrant("a") ||
      sessions.FileTransferTicket("a") != admission || sessions.Connected("a", 12) ||
      sessions.WantsVideo("a") || !sessions.WantsVideo("b")) return EXIT_FAILURE;
  sessions.SetMedia("a", true, true);
  if (sessions.ClipboardGrant("a") == before_pause) return EXIT_FAILURE;
  const auto first = sessions.rows().at("a");
  if (!admission || admission != first.ticket) return EXIT_FAILURE;
  const auto first_grant = sessions.ClipboardGrant("a");
  const auto other_grant = sessions.ClipboardGrant("b");
  if (!first_grant || !other_grant || first_grant == other_grant ||
      sessions.ClipboardGrant("missing") || sessions.SetWatchOnly("missing", true)) return EXIT_FAILURE;
  if (!sessions.SetWatchOnly("a", true) || !sessions.WatchOnly("a") ||
      sessions.ClipboardGrant("a") || sessions.ClipboardGrant("b") != other_grant)
    return EXIT_FAILURE;
  sessions.Connected("a", 12);
  if (sessions.ClipboardGrant("a") || !sessions.SetWatchOnly("a", false) ||
      !sessions.ClipboardGrant("a") || sessions.ClipboardGrant("a") == first_grant)
    return EXIT_FAILURE;
  if (!sessions.SetClipboard("a", first.ticket, false)) return EXIT_FAILURE;
  sessions.SetWatchOnly("a", true);
  sessions.SetWatchOnly("a", false);
  sessions.Connected("a", 12);
  if (sessions.ClipboardGrant("a") || sessions.ClipboardGrant("b") != other_grant)
    return EXIT_FAILURE;
  if (!sessions.SetClipboard("a", first.ticket, true)) return EXIT_FAILURE;
  const auto grant = sessions.ClipboardGrant("a");
  if (!grant || grant == first_grant) return EXIT_FAILURE;
  if (sessions.Connected("a", 12) != 0) return EXIT_FAILURE;
  const auto* unchanged = sessions.Find("a", first.ticket);
  if (!unchanged || unchanged->connected != first.connected || unchanged->started != first.started ||
      unchanged->clipboard_grant != grant) return EXIT_FAILURE;

  const auto second = sessions.rows().at("b").ticket;
  if (sessions.FileTransferTicket("a") != first.ticket ||
      sessions.FileTransferTicket("b") != second) return EXIT_FAILURE;
  sessions.RevokeFileTransfers();
  const auto drop_cutoff = sessions.LastIssuedTicket();
  sessions.Connected("a", 12);
  if (sessions.LastIssuedTicket() != drop_cutoff) return EXIT_FAILURE;
  if (sessions.FileTransferTicket("a") || sessions.FileTransferTicket("b") ||
      !sessions.ClipboardGrant("a")) return EXIT_FAILURE;

  if (sessions.RetireReplaced("a", 12) || !sessions.RetireReplaced("a", 13) ||
      sessions.FileTransferTicket("a") || sessions.Find("a", first.ticket)) return EXIT_FAILURE;
  if (!sessions.Connected("a", 13)) return EXIT_FAILURE;
  if (sessions.ClipboardGrant("a") || sessions.WantsVideo("a")) return EXIT_FAILURE;
  sessions.SetMedia("a", true, true);
  if (sessions.SetClipboard("a", first.ticket, false) || !sessions.ClipboardGrant("a") ||
      sessions.ClipboardGrant("a") == grant) return EXIT_FAILURE;
  if (sessions.Find("a", first.ticket) || !sessions.Find("b", second)) return EXIT_FAILURE;
  const auto replacement = sessions.rows().at("a").ticket;
  if (replacement <= drop_cutoff || sessions.Find("b", replacement)) return EXIT_FAILURE;
  if (sessions.FileTransferTicket("a") != replacement || sessions.FileTransferTicket("b"))
    return EXIT_FAILURE;
  if (!sessions.RetireReplaced("a", 16) || sessions.FileTransferTicket("a")) return EXIT_FAILURE;
  sessions.Connected("a", 16);
  if (sessions.Find("a", replacement) || sessions.Find("a", 0)) return EXIT_FAILURE;
  return sessions.Find("b", second) && sessions.rows().size() == 2 ? EXIT_SUCCESS : EXIT_FAILURE;
}

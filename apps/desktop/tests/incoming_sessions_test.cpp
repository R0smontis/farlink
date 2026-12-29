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

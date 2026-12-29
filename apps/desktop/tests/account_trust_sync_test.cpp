#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "display_invite.h"
#include "control_activity.h"
#include "gui/runtime/account_session_store.h"
#include "gui/runtime/account_sync_client.h"
#include "gui/runtime/account_sync_types.h"
#include "gui/runtime/device_presence_cache.h"
#include "gui/runtime/trusted_devices.h"

namespace {

int failures = 0;

void Expect(bool condition, std::string_view message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

std::filesystem::path MakeTempDir(std::string_view suffix) {
#ifdef _WIN32
  const auto pid = _getpid();
#else
  const auto pid = getpid();
#endif
  const auto base = std::filesystem::temp_directory_path() /
                    ("farlink_account_test_" + std::to_string(pid) + "_" + std::string(suffix));
  std::error_code ec;
  std::filesystem::remove_all(base, ec);
  std::filesystem::create_directories(base, ec);
  return base;
}

}  // namespace

int main() {
  using namespace crossdesk;

  // 1. TrustedDevices Source::Manual vs Source::Account isolation & reload.
  const auto dir_a = MakeTempDir("host_a");
  const auto dir_b = MakeTempDir("peer_b");
  const auto dir_c = MakeTempDir("peer_c");
  const auto trusted_a = dir_a / "trusted";
  const auto trusted_b = dir_b / "trusted";
  const auto trusted_c = dir_c / "trusted";

  TrustedDevices peer_b(trusted_b, dir_b / "cache");
  TrustedDevices peer_c(trusted_c, dir_c / "cache");

  {
    TrustedDevices host(trusted_a, dir_a / "cache");

    // A takeover is signed for the exact waiting admission and the old
    // tickets. Dropping that field must never turn it into a plain disconnect.
    const std::string old(64, '1'), pending(64, '2');
    const nlohmann::json request = {{"from", "100000003"}, {"to", "100000001"},
        {"to_key", peer_b.PublicKey()}, {"nonce", TrustedDevices::Nonce()},
        {"takeover", pending}, {"handles", nlohmann::json::array({old})}};
    const auto encoded = control_activity::Disconnect(request, "100000003", host);
    Expect(!encoded.empty(), "valid takeover is signed");
    if (!encoded.empty()) {
      auto signed_request = nlohmann::json::parse(encoded);
      const auto sig = signed_request.at("signature").get<std::string>();
      const auto bytes = control_activity::Transcript(signed_request);
      const auto expected = nlohmann::json::array({"farlink.control-takeover.v1",
          "100000003", "100000001", host.PublicKey(), peer_b.PublicKey(),
          request.at("nonce"), std::to_string(signed_request.at("time").get<int64_t>()),
          pending, old});
      Expect(bytes == expected.dump() && TrustedDevices::VerifySignature(host.PublicKey(), bytes, sig),
             "the client and host use the server transcript");
      signed_request.erase("takeover");
      Expect(!TrustedDevices::VerifySignature(host.PublicKey(),
             control_activity::Transcript(signed_request), sig), "cannot strip the waiting ticket");
      signed_request["takeover"] = old;
      Expect(control_activity::Transcript(signed_request).empty(), "cannot target the new viewer");
    }
    Expect(control_activity::Disconnect(request, "100000002", host).empty(), "wrong sender");
    // Addressed and legacy server deliveries carry the same signed intent.
    using namespace crossdesk::mobile_controller;
    constexpr int64_t now = 1796000000;
    nlohmann::json invitation = {{"type", "display_invite"}, {"from", "100000003"},
        {"to", "100000001"}, {"from_key", host.PublicKey()}, {"to_key", peer_b.PublicKey()},
        {"nonce", TrustedDevices::Nonce()}, {"time", now}};
    invitation["signature"] = host.Sign(DisplayInviteTranscript(invitation));
    Expect(VerifiedDisplayInvite(invitation, peer_b.PublicKey(), now).has_value(), "fresh invitation");
    Expect(!VerifiedDisplayInvite(invitation, peer_c.PublicKey(), now), "wrong recipient");
    Expect(!VerifiedDisplayInvite(invitation, peer_b.PublicKey(), now + 31), "expired invitation");
    Expect(!VerifiedDisplayInvite(invitation, peer_b.PublicKey(), now - 6), "future invitation");
    nlohmann::json push = {{"type", "account_device_updated"}, {"device", {
        {"device_id", "100000003"}, {"public_key", host.PublicKey()}, {"auto_trust_enabled", true},
        {"device_info_json", nlohmann::json{{"display_invite", invitation}}.dump()}}}};
    Expect(VerifiedDisplayInvite(push, peer_b.PublicKey(), now).has_value(), "legacy account event");
    push["device"]["public_key"] = peer_c.PublicKey();
    Expect(!VerifiedDisplayInvite(push, peer_b.PublicKey(), now), "wrong update owner");
    invitation["to"] = "100000002";
    Expect(!VerifiedDisplayInvite(invitation, peer_b.PublicKey(), now), "signed target changed");
    invitation["from_key"] = nullptr;
    Expect(!VerifiedDisplayInvite(invitation, peer_b.PublicKey(), now), "malformed invitation");
    Expect(ParseServerCapabilities({{"capabilities", {"display_invite_v1"}}}).display_invite_v1,
           "addressed delivery advertised");

    // Manual pair peer B.
    TrustedDevices::Device manual_b{peer_b.PublicKey(), "Manual-B", "100000001",
                                    TrustedDevices::Source::Manual};
    host.Add(manual_b);
    Expect(host.Contains(peer_b.PublicKey(), true),
           "manual peer must be trusted when account trust is enabled");
    Expect(host.Contains(peer_b.PublicKey(), false),
           "manual peer must remain trusted when account trust is disabled");

    // Account reconcile adds peer C and attempts to overwrite peer B as account.
    TrustedDevices::Device acct_b{peer_b.PublicKey(), "Account-B", "100000001",
                                  TrustedDevices::Source::Account};
    TrustedDevices::Device acct_c{peer_c.PublicKey(), "Account-C", "100000002",
                                  TrustedDevices::Source::Account};
    Expect(host.ReconcileAccountDevices({acct_b, acct_c}),
           "reconcile should add new account peer C");

    Expect(host.Contains(peer_c.PublicKey(), true),
           "account peer C must be trusted when allow_account_trust=true");
    Expect(!host.Contains(peer_c.PublicKey(), false),
           "account peer C must be rejected when allow_account_trust=false");

    // Verify peer B stayed Source::Manual and was not demoted to Account.
    bool saw_b_manual = false;
    bool saw_c_account = false;
    for (const auto& d : host.List()) {
      if (d.public_key == peer_b.PublicKey()) {
        saw_b_manual = (d.source == TrustedDevices::Source::Manual &&
                        d.name == "Manual-B");
      }
      if (d.public_key == peer_c.PublicKey()) {
        saw_c_account = (d.source == TrustedDevices::Source::Account &&
                         d.name == "Account-C");
      }
    }
    Expect(saw_b_manual, "reconcile must never demote or overwrite manual peer");
    Expect(saw_c_account, "reconcile must persist account peer source");

    // Reload from disk and verify source field persisted properly.
    TrustedDevices reloaded(trusted_a, dir_a / "cache", true);
    Expect(reloaded.Contains(peer_b.PublicKey(), false),
           "reloaded manual peer must stay trusted with allow_account_trust=false");
    Expect(reloaded.Contains(peer_c.PublicKey(), true),
           "reloaded account peer must stay trusted with allow_account_trust=true");
    Expect(!reloaded.Contains(peer_c.PublicKey(), false),
           "reloaded account peer must be rejected with allow_account_trust=false");

    Expect(host.ReconcileAccountDevices({}), "sign-out must withdraw account grants");
    Expect(!host.Contains(peer_c.PublicKey(), true),
           "sign-out must remove peer C's account trust");
    Expect(host.Contains(peer_b.PublicKey(), false),
           "manual peer B must survive sign-out");

    // Fresh transport proof and local policy are independent requirements.
    const auto nonce = TrustedDevices::Nonce();
    auto proof = peer_c.Prove(nonce, "100000002", "Account-C");
    const auto verified = TrustedDevices::Verify(proof, nonce);
    Expect(verified.has_value(), "the verified account controller fixture must pass its challenge");
    const auto account_source = verified ? reloaded.SourceOf(verified->public_key) : std::nullopt;
    auto bad_proof = proof;
    bad_proof["public_key"] = peer_b.PublicKey();
    const auto unverified = TrustedDevices::Verify(bad_proof, nonce);
    ControllerAdmission rejected;
    Expect(!rejected.Allows(true, true,
               unverified ? reloaded.SourceOf(unverified->public_key) : std::nullopt),
           "display names and unverified claimed keys cannot grant inbound control");

    ControllerAdmission account;
    Expect(!account.Allows(true, false, account_source) && account.Allows(true, true, account_source),
           "a proved account key needs a locally enabled account grant");
    Expect(!account.Allows(false, false, account_source) &&
               !account.Allows(false, true, host.SourceOf(peer_c.PublicKey())),
           "closing the account grant or withdrawing its key ends account-dependent admission");

    AccountDeviceFeed feed;
    feed.SetSubscribed(true);
    const auto previous_connection = feed.Revision();
    feed.ReplaceList(previous_connection, true);
    Expect(account.Allows(true, feed.Verified(), account_source),
           "authenticated membership on the active feed admits the proved account key");
    feed.SetSubscribed(false);
    Expect(!account.Allows(false, feed.Verified(), account_source),
           "losing revocation updates immediately withdraws account-dependent admission");
    const auto offline_request = feed.Revision();
    feed.SetSubscribed(true);
    feed.ReplaceList(offline_request, true);
    Expect(!account.Allows(true, feed.Verified(), account_source),
           "an HTTPS list requested offline cannot authorize after reconnect");
    const auto before_revoke = feed.Revision();
    feed.NoteChange();
    feed.ReplaceList(before_revoke, true);
    Expect(!account.Allows(true, feed.Verified(), account_source),
           "a device list started before a revocation cannot restore access");
    feed.ReplaceList(feed.Revision(), true);
    Expect(account.Allows(true, feed.Verified(), account_source),
           "fresh authenticated membership can authorize on the reconnected feed");

    ControllerAdmission independent;
    Expect(independent.Allows(false, true, account_source) &&
               independent.Allows(false, false, std::nullopt),
           "an optional identity proof does not change independent password admission");
    Expect(account.Allows(true, false, host.SourceOf(peer_b.PublicKey())),
           "an explicitly pinned proof can independently authorize after account trust is withdrawn");

    const auto legacy = [&](const auto& key) {
      return nlohmann::json{{"key", key}, {"name", "Mirrored"}, {"device", "100000002"}};
    };
    const auto manual_mirror = reloaded.ReadHostTrustEntry(legacy(peer_b.PublicKey()));
    const auto account_mirror = reloaded.ReadHostTrustEntry(legacy(peer_c.PublicKey()));
    Expect(manual_mirror && manual_mirror->source == TrustedDevices::Source::Manual &&
               account_mirror && account_mirror->source == TrustedDevices::Source::Account,
           "legacy Windows IPC must preserve known provenance instead of promoting account keys");
    auto unknown = legacy(std::string(64, 'a'));
    Expect(!reloaded.ReadHostTrustEntry(unknown), "ambiguous legacy rows cannot add manual trust");
    unknown["source"] = "manual";
    Expect(reloaded.ReadHostTrustEntry(unknown).has_value(),
           "verified machine IPC can report an explicit manual pairing added at the host");

    reloaded.Remove(peer_c.PublicKey());
    TrustedDevices after_removal(trusted_a, dir_a / "cache", true);
    after_removal.ReconcileAccountDevices({acct_b, acct_c});
    Expect(!after_removal.Contains(peer_c.PublicKey(), true) &&
               after_removal.Contains(peer_b.PublicKey(), false),
           "local removal survives a new authenticated account list and preserves manual peers");
    after_removal.Add({peer_c.PublicKey(), "Approved-C", "100000002"});
    Expect(after_removal.Contains(peer_c.PublicKey(), false),
           "explicit manual approval can re-add a locally removed account device");
  }

  // 2. Ed25519 bind transcript signing & verification roundtrip.
  {
    const std::string transcript = BuildAccountBindTranscript(
        "Alice", "999888777", peer_b.PublicKey(), 1765200000);
    Expect(transcript == "[\"farlink.account-bind.v1\",\"alice\",\"999888777\",\"" +
                             LowerAscii(peer_b.PublicKey()) + "\",\"1765200000\"]",
           "canonical bind transcript must match Go server format");
    const std::string sig = peer_b.Sign(transcript);
    Expect(!sig.empty(), "Ed25519 sign must succeed");
    Expect(TrustedDevices::VerifySignature(peer_b.PublicKey(), transcript, sig),
           "signed bind transcript must verify with peer public key");
  }

  // 3. Server capability negotiation & WSS account event parsing.
  {
    const nlohmann::json login_ok = {
        {"type", "login"},
        {"status", "success"},
        {"presence_version", 2},
        {"account_api", true},
        {"capabilities", {"presence_v2", "account_sync_v1", "auto_mesh_v1"}},
    };
    const auto caps = ParseServerCapabilities(login_ok);
    Expect(caps.presence_v2 && caps.account_sync_v1 && caps.auto_mesh_v1 &&
               caps.account_api && caps.presence_version == 2,
           "all farlink-server v2 capabilities must parse");

    const nlohmann::json legacy_ok = {{"type", "login"}, {"status", "success"}};
    const auto legacy_caps = ParseServerCapabilities(legacy_ok);
    Expect(!legacy_caps.presence_v2 && !legacy_caps.account_api &&
               legacy_caps.presence_version == 1,
           "legacy crossdesk-server login must default to v1 capabilities");

    const nlohmann::json joined_msg = {
        {"type", "account_device_joined"},
        {"joined_at", 1765200123},
        {"device",
         {{"device_id", "200000001"},
          {"public_key", peer_c.PublicKey()},
          {"host_name", "MacStudio"},
          {"platform", "macos"},
          {"auto_trust_enabled", true},
          {"online", true}}},
    };
    const auto ev = ParseAccountServerEvent(joined_msg);
    Expect(ev.has_value() && ev->kind == AccountServerEvent::Kind::DeviceJoined &&
               ev->device.host_name == "MacStudio" &&
               ev->device.public_key == LowerAscii(peer_c.PublicKey()),
           "account_device_joined event must parse");

    const auto update = ParseAccountServerEvent({
        {"type", "account_device_updated"},
        {"device", {{"device_id", "200000001"}, {"alias", "Studio"},
                    {"host_name", "LOCALHOST.localdomain"},
                    {"wake_mac", "a0:ad:9f:17:64:85"}}}});
    Expect(update && update->kind == AccountServerEvent::Kind::DeviceUpdated &&
               update->device.host_name.empty() && update->device.DisplayName() == "Studio" &&
               update->device.wake_mac == "a0:ad:9f:17:64:85",
           "device updates retain the wake target and hide placeholder hostnames");

    const nlohmann::json revoked_msg = {
        {"type", "account_device_revoked"},
        {"device_id", "200000001"},
        {"public_key", peer_c.PublicKey()},
        {"reason", "revoked"},
    };
    const auto rev = ParseAccountServerEvent(revoked_msg);
    Expect(rev.has_value() && rev->kind == AccountServerEvent::Kind::DeviceRevoked &&
               rev->reason == "revoked",
           "account_device_revoked event must parse");

    AccountSession roster;
    roster.bound_device_id = "200000001";
    roster.devices.push_back(ev->device);
    Expect(HasAccountBinding(roster, peer_c.PublicKey()) &&
               !HasAccountBinding(roster, peer_b.PublicKey()),
           "a server-reported matching device ID does not bind a different local key");
    auto changed = *ev;
    changed.kind = AccountServerEvent::Kind::DeviceUpdated;
    changed.device.public_key = changed.public_key = peer_b.PublicKey();
    Expect(WithdrawAccountGrant(roster.devices, changed) &&
               !HasAccountBinding(roster, peer_c.PublicKey()) &&
               !HasAccountBinding(roster, peer_b.PublicKey()),
           "a changed-key push withdraws the old grant and cannot grant the new key");
    Expect(!WithdrawAccountGrant(roster.devices, *ev),
           "a server push alone cannot recreate a local account grant");
    auto without_key = *rev;
    without_key.public_key.clear();
    Expect(WithdrawAccountGrant(roster.devices, without_key) && roster.devices.empty(),
           "revocation by account device ID also invalidates the previously proved key");
  }

  // 4. AccountSessionStore persistence roundtrip & clear.
  {
    const auto dir_s = MakeTempDir("session_store");
    AccountSessionStore store(dir_s);
    Expect(!store.Load().has_value(), "empty store returns nullopt");

    AccountSession s;
    s.username = "alice";
    s.role = "admin";
    s.totp_enabled = true;
    s.server_host = "121.36.93.140";
    s.server_port = 9099;
    s.access_token = "tok_access_123";
    s.refresh_token = "tok_refresh_456";
    s.bound_device_id = "100000001";
    s.control_policy = {false, 19};
    AccountDevice dev;
    dev.device_id = "100000002";
    dev.public_key = peer_c.PublicKey();
    dev.alias = "Lab PC";
    dev.wake_mac = "a0:ad:9f:17:64:85";
    s.router_state = {true, 2};
    dev.groups = {"grp_1"};
    s.devices.push_back(dev);
    AccountGroup grp;
    grp.id = "grp_1";
    grp.name = "Office";
    grp.sort_order = 1;
    s.groups.push_back(grp);

    Expect(store.Save(s), "AccountSessionStore::Save must succeed");
    const auto loaded = store.Load();
    Expect(loaded && loaded->control_policy.revision == 19 &&
           !loaded->control_policy.allow_multi_control, "retain exclusive mode across offline restarts");
    Expect(AccountControlPolicy::Parse(nullptr).revision == -1 &&
           AccountControlPolicy::Parse({{"allow_multi_control", 1}, {"revision", 2}}).revision == -1,
           "legacy and invalid policy data do not enable the switch");
    Expect(loaded.has_value() && loaded->username == "alice" &&
               loaded->devices.size() == 1 && loaded->devices[0].alias == "Lab PC" &&
               loaded->devices[0].wake_mac == dev.wake_mac && !loaded->router_state.router_online &&
               loaded->groups.size() == 1 && loaded->groups[0].name == "Office",
           "AccountSessionStore::Load must roundtrip session, devices, and groups");

    // 4b. Regression for 02-02: >64 KiB quick_launch_json icons must persist
    // across restarts, and >2 MiB icon bloat must degrade gracefully without
    // dropping account login tokens.
    s.devices[0].quick_launch_json =
        nlohmann::json::array({{{"id", "1"},
                                {"title", "App1"},
                                {"command", "/Applications/App1.app"},
                                {"icon_b64", std::string(180 * 1024, 'A')}}})
            .dump();
    Expect(store.Save(s), "AccountSessionStore::Save must accept >64 KiB quick_launch_json");
    const auto loaded_large = store.Load();
    Expect(loaded_large.has_value() && loaded_large->username == "alice" &&
               loaded_large->devices.size() == 1 &&
               loaded_large->devices[0].quick_launch_json.size() > 180 * 1024,
           "AccountSessionStore::Load must roundtrip >64 KiB quick_launch_json");

    s.devices[0].quick_launch_json =
        nlohmann::json::array({{{"id", "1"},
                                {"title", "HugeApp"},
                                {"command", "/Applications/HugeApp.app"},
                                {"icon_b64", std::string(2200 * 1024, 'B')}}})
            .dump();
    Expect(store.Save(s), "AccountSessionStore::Save must strip oversize icons when >2 MiB");
    const auto loaded_trimmed = store.Load();
    Expect(loaded_trimmed.has_value() && loaded_trimmed->username == "alice" &&
               loaded_trimmed->devices.size() == 1 &&
               loaded_trimmed->devices[0].quick_launch_json.find("HugeApp") != std::string::npos &&
               loaded_trimmed->devices[0].quick_launch_json.find("icon_b64") == std::string::npos,
           "AccountSessionStore::Load must preserve login & commands when oversize icons are stripped");

    Expect(store.Clear(), "AccountSessionStore::Clear must succeed");
    Expect(!store.Load().has_value(), "cleared store returns nullopt");
    std::error_code ec;
    std::filesystem::remove_all(dir_s, ec);
  }

  // 5. DevicePresenceCache v2 metadata.
  {
    DevicePresenceCache cache;
    const auto now = DevicePresenceCache::Clock::now();
    cache.SetSignalConnected(true);
    const auto snap = cache.BeginSnapshot();
    Expect(cache.SetSnapshotOnline(snap, "300000001", true, now, 1765200100,
                                   "windows", "1.8.0"),
           "SetSnapshotOnline with v2 metadata must succeed");
    Expect(cache.EndSnapshot(snap), "EndSnapshot must succeed");
    const auto meta = cache.GetMetadata("300000001", now);
    Expect(meta.has_value() && meta->online && meta->last_seen == 1765200100 &&
               meta->platform == "windows" && meta->version == "1.8.0",
           "GetMetadata must return v2 snapshot metadata");
    Expect(cache.SetDeltaOnline("300000001", false, now, 1765200200),
           "SetDeltaOnline must preserve platform/version when omitted");
    const auto meta2 = cache.GetMetadata("300000001", now);
    Expect(meta2.has_value() && !meta2->online && meta2->last_seen == 1765200200 &&
               meta2->platform == "windows" && meta2->version == "1.8.0",
           "SetDeltaOnline must update online/last_seen without wiping platform");
  }

  // 6. Go server wire compatibility: integer group id, JSON nulls, username trimming.
  {
    const std::string trimmed = BuildAccountBindTranscript(
        "  Alice  ", " 999888777 ", peer_b.PublicKey(), 1765200000);
    Expect(trimmed == "[\"farlink.account-bind.v1\",\"alice\",\"999888777\",\"" +
                          LowerAscii(peer_b.PublicKey()) + "\",\"1765200000\"]",
           "BuildAccountBindTranscript must trim whitespace before lowercasing");

    const nlohmann::json go_group = {
        {"id", 42},
        {"name", "Lab"},
        {"sort_order", 2},
        {"created_at", 1765200000},
        {"updated_at", nullptr},
    };
    const auto parsed_group = AccountGroupFromJson(go_group);
    Expect(parsed_group.id == "42" && parsed_group.name == "Lab" &&
               parsed_group.sort_order == 2 && parsed_group.updated_at == 0,
           "AccountGroupFromJson must accept integer id and null timestamps");

    const nlohmann::json null_device = {
        {"device_id", "123456789"},
        {"public_key", peer_c.PublicKey()},
        {"alias", nullptr},
        {"host_name", nullptr},
        {"platform", "macos"},
        {"groups", nullptr},
        {"auto_trust_enabled", nullptr},
    };
    const auto parsed_dev = AccountDeviceFromJson(null_device);
    Expect(parsed_dev.device_id == "123456789" && parsed_dev.alias.empty() &&
               !parsed_dev.auto_trust_enabled,
           "an omitted or null account opt-in cannot grant trust");
  }

  // Only changed, locally observed metadata is published back to the account.
  {
    auto device = AccountDeviceFromJson({{"host_name", "Lab-PC"},
                                         {"wake_mac", "a0:ad:9f:17:64:85"}});
    auto patch = AccountDevicePatch::LocalChanges(device, " LocalHost ", "A0:AD:9F:17:64:85");
    Expect(!patch.host_name && !patch.wake_mac,
           "placeholder names and a case-only MAC difference must not trigger a sync loop");
    patch = AccountDevicePatch::LocalChanges(device, "New-Name", "");
    Expect(patch.host_name == "New-Name" && !patch.wake_mac && !patch.alias,
           "a host rename with no usable LAN interface preserves the saved MAC and alias");
    device.wake_mac_inferred = true;
    patch = AccountDevicePatch::LocalChanges(device, "Lab-PC", "A0:AD:9F:17:64:85");
    Expect(!patch.host_name && patch.wake_mac == "A0:AD:9F:17:64:85",
           "persist the host's MAC even when an ephemeral LAN match agrees");
    auto status = ParseAccountRouterStatus({{"router_online", true}, {"online_router_count", 2}});
    Expect(status && status->router_online && status->online_router_count == 2,
           "the sync response carries the number of usable routers");
    status = ParseAccountRouterStatus({{"routers", {{{"online", true}}, {{"online", false}}}}});
    Expect(status && status->router_online && status->online_router_count == 1,
           "older router lists count only connected routers");
    status = ParseAccountRouterStatus({{"routers", nlohmann::json::array()}});
    Expect(status && !status->router_online && status->online_router_count == 0,
           "an empty router list must clear stale online state");
  }

  std::error_code ec;
  std::filesystem::remove_all(dir_a, ec);
  std::filesystem::remove_all(dir_b, ec);
  std::filesystem::remove_all(dir_c, ec);

  if (failures == 0) {
    std::cout << "account_trust_sync_test: all checks passed\n";
    return 0;
  }
  return 1;
}

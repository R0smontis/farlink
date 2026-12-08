#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>

#include "gui/runtime/account_session_store.h"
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
  const auto base = std::filesystem::temp_directory_path() /
                    ("farlink_account_test_" + std::string(suffix));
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

  TrustedDevices peer_b(dir_b, dir_b / "cache");
  TrustedDevices peer_c(dir_c, dir_c / "cache");

  {
    TrustedDevices host(dir_a, dir_a / "cache");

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

    // RemoveAccountDevice must never remove Manual peer.
    Expect(!host.RemoveAccountDevice(peer_b.PublicKey()),
           "RemoveAccountDevice must ignore manual peers");
    Expect(host.Contains(peer_b.PublicKey(), false),
           "manual peer must survive RemoveAccountDevice");

    // Reload from disk and verify source field persisted properly.
    TrustedDevices reloaded(dir_a, dir_a / "cache", true);
    Expect(reloaded.Contains(peer_b.PublicKey(), false),
           "reloaded manual peer must stay trusted with allow_account_trust=false");
    Expect(reloaded.Contains(peer_c.PublicKey(), true),
           "reloaded account peer must stay trusted with allow_account_trust=true");
    Expect(!reloaded.Contains(peer_c.PublicKey(), false),
           "reloaded account peer must be rejected with allow_account_trust=false");

    // ClearAccountDevices must remove C while keeping B intact.
    Expect(host.ClearAccountDevices(), "ClearAccountDevices should remove peer C");
    Expect(!host.Contains(peer_c.PublicKey(), true),
           "account peer C must be gone after ClearAccountDevices");
    Expect(host.Contains(peer_b.PublicKey(), false),
           "manual peer B must survive ClearAccountDevices");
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
    AccountDevice dev;
    dev.device_id = "100000002";
    dev.public_key = peer_c.PublicKey();
    dev.alias = "Lab PC";
    dev.groups = {"grp_1"};
    s.devices.push_back(dev);
    AccountGroup grp;
    grp.id = "grp_1";
    grp.name = "Office";
    grp.sort_order = 1;
    s.groups.push_back(grp);

    Expect(store.Save(s), "AccountSessionStore::Save must succeed");
    const auto loaded = store.Load();
    Expect(loaded.has_value() && loaded->username == "alice" &&
               loaded->devices.size() == 1 && loaded->devices[0].alias == "Lab PC" &&
               loaded->groups.size() == 1 && loaded->groups[0].name == "Office",
           "AccountSessionStore::Load must roundtrip session, devices, and groups");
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
               parsed_dev.auto_trust_enabled,
           "AccountDeviceFromJson must tolerate JSON null fields without throwing");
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

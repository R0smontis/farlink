// Offline end-to-end checks for the paired-contact exchange. Three real
// Ed25519 device identities are created through TrustedDevices, responses are
// signed and verified through the production protocol, applied through the
// same helper the GUI uses, and materialized through Thumbnail's separate
// credential-free quick-entry record.
//
//   xmake build paired_contacts_test && xmake run paired_contacts_test
#include <fstream>
#include <chrono>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <vector>

#include "runtime/device_login.h"
#include "common/private_file.h"
#include "network/lan/paired_contacts.h"
#include "nlohmann/json.hpp"
#include "runtime/trusted_devices.h"
#include "thumbnail.h"

namespace {

using crossdesk::Thumbnail;
using crossdesk::TrustedDevices;
using crossdesk::lan::ApplyPairedContactBundle;
using crossdesk::lan::BuildSignedPairedContactOptOut;
using crossdesk::lan::BuildSignedPairedContacts;
using crossdesk::lan::DiscoveredPeer;
using crossdesk::lan::PairedContact;
using crossdesk::lan::PairedContactBundle;
using crossdesk::lan::PairedContactExchangeAllowed;
using crossdesk::lan::PairedContactHandshake;
using crossdesk::lan::PairedContactHandshakeResult;
using crossdesk::lan::PairedContactOptOut;
using crossdesk::lan::ParseSignedPairedContactOptOut;
using crossdesk::lan::ReachablePairedContacts;

int failures = 0;

uint64_t UnixNow() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());
}

void Expect(bool condition, const char* message) {
  if (condition) return;
  std::cerr << "FAIL: " << message << '\n';
  ++failures;
}

struct TempRoot {
  std::filesystem::path path;
  TempRoot() {
    path = std::filesystem::temp_directory_path() /
           ("farlink_paired_contacts_test_" +
            std::to_string(std::chrono::steady_clock::now()
                               .time_since_epoch()
                               .count()));
    crossdesk::private_file::EnsureDirectory(path);
  }
  ~TempRoot() {
    std::error_code error;
    std::filesystem::remove_all(path, error);
  }
};

std::unique_ptr<TrustedDevices> MakeDevice(const std::filesystem::path& root,
                                           const char* name) {
  const auto directory = root / name;
  return std::make_unique<TrustedDevices>(directory,
                                          root / (std::string(name) + "-cache"),
                                          false);
}

using Verifier = crossdesk::lan::ContactVerifier;
Verifier ForTrust(const TrustedDevices& trust) {
  return [&trust](std::string_view public_key, std::string_view transcript,
                  std::string_view signature) {
    const std::string key(public_key);
    return trust.Contains(key) &&
           TrustedDevices::VerifySignature(key, transcript,
                                           std::string(signature));
  };
}

PairedContact ContactOf(const TrustedDevices& device, const std::string& lan_id,
                        const std::string& name) {
  return {lan_id, device.PublicKey(), name, {}, 0};
}

std::string WireFor(const TrustedDevices& sender, const std::string& lan_id,
                    const std::string& name,
                    const std::vector<PairedContact>& contacts,
                    std::string nonce = std::string(32, 'a')) {
  PairedContactBundle bundle;
  bundle.sender_public_key = sender.PublicKey();
  bundle.sender_lan_id = lan_id;
  bundle.sender_name = name;
  bundle.issued_at = UnixNow();
  bundle.nonce = std::move(nonce);
  bundle.contacts = contacts;
  std::string error;
  auto wire = BuildSignedPairedContacts(
      bundle, [&sender](std::string_view text) { return sender.Sign(text); },
      &error);
  Expect(!wire.empty(), error.empty() ? "bundle signed" : error.c_str());
  return wire;
}

const Thumbnail::RecentConnection* FindRecent(
    const std::vector<std::pair<std::string, Thumbnail::RecentConnection>>& rows,
    const std::string& remote_id) {
  for (const auto& [_, row] : rows)
    if (row.remote_id == remote_id) return &row;
  return nullptr;
}

void ThreePeerExchange() {
  TempRoot root;
  const std::string a_lan(32, 'a'), b_lan(32, 'b'), c_lan(32, 'c');
  auto a = MakeDevice(root.path, "a");
  auto b = MakeDevice(root.path, "b");
  auto c = MakeDevice(root.path, "c");
  auto outsider = MakeDevice(root.path, "outsider");

  // A already knows B. A pairs C only after the B connection is established.
  a->Add({b->PublicKey(), "B", b_lan});
  b->Add({a->PublicKey(), "A", a_lan});
  c->Add({a->PublicKey(), "A", a_lan});

  const auto ab = ContactOf(*b, b_lan, "B");
  const auto ba = ContactOf(*a, a_lan, "A");

  // Real per-connection handshake. The controller initiates the challenge;
  // the host only releases its contact list after the controller's identity
  // proof is bound to that challenge.
  PairedContactHandshake host_handshake, controller_handshake;
  Expect(host_handshake.SetRemoteSupports(true), "host records peer opt-in");
  Expect(controller_handshake.SetRemoteSupports(true),
         "controller records peer opt-in");
  const auto controller_challenge =
      controller_handshake.StartChallenge(std::string(32, '1'));
  Expect(controller_challenge.has_value(), "controller initiates challenge");
  if (!controller_challenge) return;
  Expect(host_handshake.ReceiveChallenge(*controller_challenge) ==
             PairedContactHandshakeResult::accepted,
         "host accepts the fresh controller challenge");
  Expect(!controller_handshake.ResponseDue(false),
         "controller withholds contacts before host proof");
  Expect(host_handshake.ResponseDue(true),
         "host responds only after its device-trust proof");
  const auto initial_wire =
      WireFor(*a, a_lan, "A", {ab}, *controller_challenge);
  std::string error;
  const auto initial_for_b =
      crossdesk::lan::ParseSignedPairedContacts(initial_wire, ForTrust(*b),
                                                &error);
  Expect(initial_for_b.has_value(), "B verifies A's challenge response");
  if (!initial_for_b) return;
  Expect(controller_handshake.IsExpectedResponse(*controller_challenge),
         "response nonce matches this connection's challenge");
  Expect(!controller_handshake.IsExpectedResponse(std::string(32, '9')),
         "wrong-session nonce is rejected before any contact release");
  Expect(!controller_handshake.ResponseDue(false),
         "contacts stay withheld until the response is verified");
  controller_handshake.MarkResponseAccepted();
  controller_handshake.MarkPeerVerified(a->PublicKey());
  Expect(!controller_handshake.IsExpectedResponse(*controller_challenge),
         "a replayed response cannot be accepted twice");

  const auto host_challenge = host_handshake.StartChallenge(std::string(32, '2'));
  Expect(host_challenge.has_value(), "host initiates its challenge");
  if (!host_challenge) return;
  Expect(controller_handshake.ReceiveChallenge(*host_challenge) ==
             PairedContactHandshakeResult::accepted,
         "controller accepts the host challenge");
  Expect(controller_handshake.ResponseDue(true),
         "controller may reply after verifying the host and receiving a challenge");
  const auto controller_wire =
      WireFor(*b, b_lan, "B", {ba}, *host_challenge);
  const auto controller_for_a =
      crossdesk::lan::ParseSignedPairedContacts(controller_wire, ForTrust(*a),
                                                &error);
  Expect(controller_for_a.has_value(), "A verifies B's response");
  if (controller_for_a) {
    Expect(host_handshake.IsExpectedResponse(*host_challenge),
           "host matches the controller response to its challenge");
    host_handshake.MarkResponseAccepted();
    host_handshake.MarkPeerVerified(b->PublicKey());
  }

  // A now pairs C. A's next fresh round must carry the widened list to the
  // already-connected B; stale rounds cannot silently apply it.
  a->Add({c->PublicKey(), "C", c_lan});
  const auto ac = ContactOf(*c, c_lan, "C");
  host_handshake.ExpireChallenge();
  const auto host_refresh = host_handshake.StartChallenge(std::string(32, '3'));
  Expect(host_refresh.has_value(), "host starts a refresh round");
  if (!host_refresh) return;
  Expect(controller_handshake.ReceiveChallenge(*host_refresh) ==
             PairedContactHandshakeResult::accepted,
         "controller accepts the refresh challenge");
  Expect(controller_handshake.response_accepted(),
         "controller's previous challenge is complete");
  controller_handshake.ExpireChallenge();
  const auto controller_refresh =
      controller_handshake.StartChallenge(std::string(32, '4'));
  Expect(controller_refresh.has_value(),
         "controller returns a fresh reciprocal challenge");
  if (!controller_refresh) return;
  Expect(host_handshake.ReceiveChallenge(*controller_refresh) ==
             PairedContactHandshakeResult::accepted,
         "host accepts the reciprocal challenge");
  Expect(host_handshake.ResponseDue(true),
         "host can answer the reciprocal challenge");
  const auto refresh_wire =
      WireFor(*a, a_lan, "A", {ab, ac}, *controller_refresh);
  const auto refresh_for_b =
      crossdesk::lan::ParseSignedPairedContacts(refresh_wire, ForTrust(*b),
                                                &error);
  Expect(refresh_for_b.has_value(), "B verifies the widened response");
  if (!refresh_for_b) return;
  Expect(!controller_handshake.IsExpectedResponse(*host_refresh),
         "stale challenge nonce cannot authorize the widened list");
  Expect(controller_handshake.IsExpectedResponse(*controller_refresh),
         "current reciprocal nonce authorizes the widened list");

  crossdesk::lan::PairedContactsStore b_store(root.path / "b-contacts.json");
  crossdesk::lan::PairedContactsStore c_store(root.path / "c-contacts.json");
  const auto initial_applied =
      ApplyPairedContactBundle(b_store, *initial_for_b, b->PublicKey(), b_lan,
                               100);
  Expect(initial_applied.stored == 0 && b_store.Contacts().empty(),
         "B is filtered from its initial response");
  const auto widened_applied =
      ApplyPairedContactBundle(b_store, *refresh_for_b, b->PublicKey(), b_lan,
                               101);
  Expect(widened_applied.stored == 1, "A's widened list stores C at B");
  Expect(b_store.Contacts().size() == 1 &&
             b_store.Contacts()[0].lan_id == c_lan &&
             b_store.Contacts()[0].introduced_by == a->PublicKey(),
         "B's stored contact is C introduced by A");

  // C receives the same widened list over its own verified response.
  const auto c_wire = WireFor(*a, a_lan, "A", {ab, ac}, std::string(32, '5'));
  const auto c_parsed =
      crossdesk::lan::ParseSignedPairedContacts(c_wire, ForTrust(*c), &error);
  Expect(c_parsed.has_value(), "C verifies A's response");
  if (!c_parsed) return;
  const auto c_applied =
      ApplyPairedContactBundle(c_store, *c_parsed, c->PublicKey(), c_lan, 102);
  Expect(c_applied.stored == 1 && c_store.Contacts().size() == 1 &&
             c_store.Contacts()[0].lan_id == b_lan,
         "C stores B introduced by A");

  const auto now = std::chrono::steady_clock::now();
  const std::vector<DiscoveredPeer> b_sees_c = {
      {c_lan.substr(0, 16), "C", "192.168.1.44", 52888, now}};
  const std::vector<DiscoveredPeer> c_sees_b = {
      {b_lan.substr(0, 16), "B", "192.168.1.45", 52889, now}};
  const auto reachable_b =
      ReachablePairedContacts(b_store.Contacts(), b_sees_c, b_lan);
  const auto reachable_c =
      ReachablePairedContacts(c_store.Contacts(), c_sees_b, c_lan);
  Expect(reachable_b.size() == 1 && reachable_b[0].address == "192.168.1.44" &&
             reachable_b[0].port == 52888 &&
             reachable_b[0].contact.lan_id == c_lan,
         "B matches C only from its own fresh beacon");
  Expect(reachable_c.size() == 1 && reachable_c[0].address == "192.168.1.45" &&
             reachable_c[0].contact.lan_id == b_lan,
         "C matches B only from its own fresh beacon");

  Thumbnail b_thumb((root.path / "b-thumbs").string());
  Thumbnail c_thumb((root.path / "c-thumbs").string());
  const auto c_auto_id = Thumbnail::PairedContactRecordId(c->PublicKey());
  const auto b_auto_id = Thumbnail::PairedContactRecordId(b->PublicKey());
  Expect(!c_auto_id.empty() && c_auto_id != Thumbnail::LanRecordId(c_lan),
         "introduced record id is distinct from a manual device record");
  const Thumbnail::LanTarget b_target{
      reachable_b[0].address, reachable_b[0].contact.lan_id,
      reachable_b[0].port};
  const Thumbnail::LanTarget c_target{
      reachable_c[0].address, reachable_c[0].contact.lan_id,
      reachable_c[0].port};
  Expect(b_thumb.SavePairedContact(c->PublicKey(), a->PublicKey(), "C",
                                   b_target) == 1,
         "B writes a credential-free entry for C");
  Expect(c_thumb.SavePairedContact(b->PublicKey(), a->PublicKey(), "B",
                                   c_target) == 1,
         "C writes a credential-free entry for B");

  std::vector<std::pair<std::string, Thumbnail::RecentConnection>> recent_b;
  b_thumb.LoadThumbnail(recent_b);
  const auto* c_entry = FindRecent(recent_b, c_auto_id);
  Expect(c_entry && c_entry->auto_paired && c_entry->password.empty() &&
             !c_entry->remember_password &&
             c_entry->lan.address == "192.168.1.44" &&
             c_entry->lan.device_id == c_lan,
         "B's introduced entry is credential-free and uses the local beacon");
  std::vector<std::pair<std::string, Thumbnail::RecentConnection>> recent_c;
  c_thumb.LoadThumbnail(recent_c);
  const auto* counterpart = FindRecent(recent_c, b_auto_id);
  Expect(counterpart && counterpart->auto_paired &&
             counterpart->password.empty() &&
             counterpart->lan.device_id == b_lan,
         "C's introduced entry for B is credential-free");

  // Re-applying the same signed round is idempotent.
  const auto repeat = ApplyPairedContactBundle(
      b_store, *refresh_for_b, b->PublicKey(), b_lan, 103);
  Expect(repeat.stored == 0, "duplicate response stores nothing");
  Expect(b_store.Contacts().size() == 1,
         "duplicate response does not add entries");
  Expect(b_thumb.SavePairedContact(c->PublicKey(), a->PublicKey(), "C",
                                   b_target) == 1,
         "duplicate materialization keeps one record");
  b_thumb.LoadThumbnail(recent_b);
  int c_auto_count = 0;
  for (const auto& [_, row] : recent_b)
    if (row.remote_id == c_auto_id) ++c_auto_count;
  Expect(c_auto_count == 1, "duplicate quick entries are deduplicated");

  // Tampering and untrusted senders never reach the store.
  auto tampered = nlohmann::json::parse(refresh_wire);
  tampered["contacts"][0]["name"] = "Mallory";
  Expect(!crossdesk::lan::ParseSignedPairedContacts(
              tampered.dump(), ForTrust(*b), &error)
              .has_value(),
         "tampered response is rejected");
  const Verifier no_trust = ForTrust(*outsider);
  Expect(!crossdesk::lan::ParseSignedPairedContacts(refresh_wire, no_trust,
                                                    &error)
              .has_value(),
         "signature valid but sender not paired is rejected");

  // A narrowed authoritative list retracts C from B.
  const auto narrowed =
      WireFor(*a, a_lan, "A", {ab}, std::string(32, '6'));
  const auto narrowed_b =
      crossdesk::lan::ParseSignedPairedContacts(narrowed, ForTrust(*b), &error);
  Expect(narrowed_b.has_value(), "narrowed response verifies");
  if (narrowed_b) {
    const auto retract = ApplyPairedContactBundle(
        b_store, *narrowed_b, b->PublicKey(), b_lan, 104);
    Expect(retract.retracted.size() == 1 &&
               retract.retracted[0].lan_id == c_lan,
           "A's narrowed list retracts C");
    Expect(b_store.Contacts().empty(),
           "retracted contact is removed from the store");
  }
}

void OptOutAndRemoval() {
  TempRoot root;
  const std::string a_lan(32, 'a'), b_lan(32, 'b'), c_lan(32, 'c');
  auto a = MakeDevice(root.path, "a");
  auto b = MakeDevice(root.path, "b");
  auto c = MakeDevice(root.path, "c");
  auto outsider = MakeDevice(root.path, "outsider");
  b->Add({a->PublicKey(), "A", a_lan});
  Expect(!PairedContactExchangeAllowed(false, true, true),
         "disabled sender does not exchange");
  Expect(!PairedContactExchangeAllowed(true, false, true),
         "disabled receiver does not exchange");
  Expect(!PairedContactExchangeAllowed(true, true, false),
         "unpaired sender does not exchange");
  Expect(PairedContactExchangeAllowed(true, true, true),
         "both opt-ins plus trust allow exchange");

  // Re-enabling must start a fresh round; old proofs and responses do not
  // resume contact disclosure by themselves.
  PairedContactHandshake handshake;
  handshake.SetRemoteSupports(true);
  const auto challenge_for_peer =
      handshake.StartChallenge(std::string(32, '1'));
  Expect(challenge_for_peer.has_value(), "challenge created");
  Expect(handshake.ReceiveChallenge(std::string(32, '9')) ==
             PairedContactHandshakeResult::accepted,
         "peer challenge recorded");
  handshake.MarkResponseAccepted();
  handshake.MarkPeerVerified(a->PublicKey());
  Expect(handshake.ResponseDue(true), "verified peer may receive a response");
  handshake.OnLocalOptOut();
  Expect(!handshake.peer_verified(), "local opt-out clears the proof");
  Expect(!handshake.ResponseDue(true),
         "re-enable cannot resume without a fresh challenge/response");
  Expect(handshake.ReceiveChallenge(std::string(32, '3')) ==
             PairedContactHandshakeResult::accepted,
         "new peer challenge accepted");
  Expect(!handshake.ResponseDue(true),
         "stale connection proof alone cannot release contacts after opt-out");
  handshake.MarkPeerVerified(a->PublicKey());
  Expect(handshake.ResponseDue(true),
         "a fresh paired proof allows disclosure again");
  handshake.ExpireChallenge();
  Expect(handshake.StartChallenge(std::string(32, '2')).has_value(),
         "new round uses a new nonce");
  Expect(!handshake.IsExpectedResponse(*challenge_for_peer),
         "old response nonce is rejected after opt-out/re-enable");

  crossdesk::lan::PairedContactsStore store(root.path / "contacts.json");
  PairedContact contact = ContactOf(*c, c_lan, "C");
  contact.introduced_by = a->PublicKey();
  Expect(store.Upsert(contact, 1), "contact stored");
  Expect(store.Dismiss(c_lan), "explicit removal records a tombstone");
  Expect(store.Contacts().empty(), "removal deletes the contact");
  Expect(!store.Upsert(contact, 2), "tombstoned contact cannot be re-added");
  Expect(store.ClearContacts() == 0, "opt-out clearing has nothing to remove");
  Expect(store.IsDismissed(c_lan), "opt-out clearing preserves tombstones");
  Expect(!store.Upsert(contact, 3),
         "reintroduction after opt-out stays suppressed");
  {
    crossdesk::lan::PairedContactsStore reloaded(root.path / "contacts.json");
    Expect(reloaded.IsDismissed(c_lan), "tombstone is durable");
  }

  // Signed withdrawal: verifies only against a paired identity and rejects a
  // tampered payload. It carries no contacts.
  PairedContactOptOut opt_out{a->PublicKey(), UnixNow(), std::string(32, '7')};
  std::string error;
  const auto opt_out_wire = BuildSignedPairedContactOptOut(
      opt_out, [&a](std::string_view text) { return a->Sign(text); }, &error);
  Expect(!opt_out_wire.empty(), "opt-out signed");
  Expect(ParseSignedPairedContactOptOut(opt_out_wire, ForTrust(*b), &error)
             .has_value(),
         "paired peer verifies the opt-out");
  Expect(!ParseSignedPairedContactOptOut(opt_out_wire, ForTrust(*outsider),
                                         &error)
              .has_value(),
         "unpaired peer rejects the opt-out");
  auto tampered = nlohmann::json::parse(opt_out_wire);
  tampered["nonce"] = std::string(32, '8');
  Expect(!ParseSignedPairedContactOptOut(tampered.dump(), ForTrust(*b), &error)
              .has_value(),
         "tampered opt-out is rejected");

  (void)a_lan;
  (void)b_lan;
  (void)c;
}

void ManualRecordWins() {
  TempRoot root;
  const std::string a_lan(32, 'a'), b_lan(32, 'b'), c_lan(32, 'c');
  auto a = MakeDevice(root.path, "a");
  auto b = MakeDevice(root.path, "b");
  auto c = MakeDevice(root.path, "c");
  Thumbnail thumb((root.path / "thumbs").string());
  const std::string legacy_id = "123456789";
  const auto legacy_path = root.path / "thumbs" / (legacy_id + ".json");
  {
    std::ofstream legacy(legacy_path, std::ios::binary);
    legacy << nlohmann::json{
        {"version", 2}, {"kind", "cloud_id"},
        {"remote_id", legacy_id}, {"host_name", "Legacy"},
        {"password", ""}, {"platform", "unknown"}}.dump();
  }
#ifndef _WIN32
  std::error_code legacy_permissions_error;
  std::filesystem::permissions(
      legacy_path,
      std::filesystem::perms::owner_read | std::filesystem::perms::owner_write |
          std::filesystem::perms::group_read | std::filesystem::perms::others_read,
      std::filesystem::perm_options::replace, legacy_permissions_error);
  Expect(!legacy_permissions_error, "legacy record starts with shared file mode");
#endif
#ifndef _WIN32
  const auto external_path = root.path / "legacy-target.json";
  const auto link_path = root.path / "thumbs" / "987654321.json";
  {
    std::ofstream external(external_path, std::ios::binary);
    external << "outside private thumbnail directory";
  }
  std::error_code external_permissions_error;
  std::filesystem::permissions(
      external_path,
      std::filesystem::perms::owner_read | std::filesystem::perms::owner_write |
          std::filesystem::perms::group_read | std::filesystem::perms::others_read,
      std::filesystem::perm_options::replace, external_permissions_error);
  std::filesystem::create_symlink(external_path, link_path);
  bool rejected_link = false;
  try {
    (void)crossdesk::private_file::ReadLegacyAndRestrict(link_path);
  } catch (const std::exception&) {
    rejected_link = true;
  }
  struct stat external_status {};
  Expect(!external_permissions_error && rejected_link &&
             lstat(external_path.c_str(), &external_status) == 0 &&
             (external_status.st_mode & 0077) == 0044,
         "legacy migration rejects symlinks without changing the target");
#else
  const auto legacy_contents =
      crossdesk::private_file::ReadLegacyAndRestrict(legacy_path);
  Expect(legacy_contents.find(legacy_id) != std::string::npos,
         "Windows legacy migration reads and secures a current-user file");
#endif
  const auto legacy_modified_at = std::filesystem::last_write_time(legacy_path);
  const auto manual_id = Thumbnail::LanRecordId(c_lan);
  const Thumbnail::LanTarget manual{"10.0.0.2", c_lan, 52888, std::string(64, 'e')};
  Expect(thumb.SaveToThumbnail(nullptr, 0, 0, manual_id, "C manual", "PW1234",
                               crossdesk::HostPlatform::Unknown, &manual) == 0,
         "manual record written");
  const Thumbnail::LanTarget introduced{"10.0.0.9", c_lan, 52889};
  Expect(thumb.SavePairedContact(c->PublicKey(), a->PublicKey(), "C",
                                 introduced) == 0,
         "suggestion does not overwrite a manual record");
  std::vector<std::pair<std::string, Thumbnail::RecentConnection>> recent;
  thumb.LoadThumbnail(recent);
  const auto* manual_entry = FindRecent(recent, manual_id);
  Expect(manual_entry && !manual_entry->auto_paired &&
             manual_entry->password == "PW1234" &&
             manual_entry->lan.address == "10.0.0.2" &&
             manual_entry->lan.certificate_sha256 == manual.certificate_sha256,
         "manual record preserves its password and authenticated certificate");
  const auto* legacy_entry = FindRecent(recent, legacy_id);
  Expect(legacy_entry && legacy_entry->remote_host_name == "Legacy" &&
             !legacy_entry->remember_password,
         "legacy recent records remain available after private-store migration");
#ifndef _WIN32
  Expect(std::filesystem::last_write_time(legacy_path) == legacy_modified_at,
         "legacy permission migration preserves recency timestamp");
  struct stat legacy_status {};
  Expect(lstat(legacy_path.c_str(), &legacy_status) == 0 &&
             (legacy_status.st_mode & 0077) == 0,
         "migrated legacy record is restricted to its owner");
#endif
  const auto manual_path = root.path / "thumbs" / (manual_id + ".json");
  {
    std::ifstream encrypted(manual_path, std::ios::binary);
    const nlohmann::json record = nlohmann::json::parse(encrypted);
    const auto stored = record.value("password", std::string{});
    Expect(stored.rfind("v3:", 0) == 0 && stored.find("PW1234") == std::string::npos,
           "remembered password uses authenticated ciphertext");
    auto tampered = record;
    auto& value = tampered["password"].get_ref<std::string&>();
    value.back() = value.back() == '0' ? '1' : '0';
    crossdesk::private_file::Write(manual_path, tampered.dump());
    std::vector<std::pair<std::string, Thumbnail::RecentConnection>> isolated;
    thumb.LoadThumbnail(isolated);
    const auto* tampered_entry = FindRecent(isolated, manual_id);
    Expect(!tampered_entry || tampered_entry->password.empty(),
           "tampering cannot recover the remembered credential");
    crossdesk::private_file::Write(manual_path, record.dump());
  }
  const auto manual_modified = std::filesystem::last_write_time(manual_path);
  Expect(thumb.ForgetPassword(manual_id) == 0,
         "a rejected saved password can be forgotten");
  thumb.LoadThumbnail(recent);
  const auto* cleared_entry = FindRecent(recent, manual_id);
  Expect(cleared_entry && cleared_entry->password.empty() &&
             !cleared_entry->remember_password &&
             cleared_entry->lan.address == manual.address &&
             cleared_entry->lan.certificate_sha256 == manual.certificate_sha256,
         "forgetting a credential preserves the pinned device record");
  Expect(std::filesystem::last_write_time(manual_path) == manual_modified,
         "forgetting a credential does not reorder recent devices");
  Expect(!FindRecent(recent, Thumbnail::PairedContactRecordId(c->PublicKey())),
         "no duplicate introduced record is created");

  // Without a manual record, B's suggestion is written separately.
  const Thumbnail::LanTarget b_target{"192.168.1.50", b_lan, 52890};
  Expect(thumb.SavePairedContact(b->PublicKey(), a->PublicKey(), "B",
                                 b_target) == 1,
         "unmatched suggestion is written");
  thumb.LoadThumbnail(recent);
  const auto* b_entry =
      FindRecent(recent, Thumbnail::PairedContactRecordId(b->PublicKey()));
  Expect(b_entry && b_entry->auto_paired && b_entry->password.empty() &&
             b_entry->lan.address == "192.168.1.50" &&
             b_entry->lan.certificate_sha256.empty(),
         "suggestion does not acquire credentials or a certificate from discovery");
  Expect(Thumbnail::PairedContactRecordId(b->PublicKey()) !=
             Thumbnail::LanRecordId(b_lan),
         "suggested and manual ids stay separate");
  Expect(thumb.DeletePairedContactRecord(b->PublicKey()) == 1,
         "suggested record can be removed on opt-out");
  thumb.LoadThumbnail(recent);
  Expect(!FindRecent(recent, Thumbnail::PairedContactRecordId(b->PublicKey())),
         "suggested record removal is effective");
  Expect(FindRecent(recent, manual_id) != nullptr,
         "manual record survives suggested entry removal");

  (void)a_lan;
}
void DeviceLoginKeepsPasswordOutOfInitialRequest() {
  TempRoot root;
  auto identity = MakeDevice(root.path, "login");
  crossdesk::DeviceLogin login;
  nlohmann::json request = {
      {"type", "login"},
      {"user_id", "123456789@PW1234"},
      {"session_resume_version", 1},
      {"ice_config_version", 1},
      {"reconnect_token", "stale"}};
  char response[4096]{};
  const int prepared = login.Exchange(
      MiniRtcSignalExchangeStage::PrepareLogin, request, identity.get(),
      response, sizeof(response));
  Expect(prepared > 0, "device login request prepared");
  const auto initial = nlohmann::json::parse(response, response + prepared);
  Expect(initial.value("type", "") == "login" &&
             initial.value("session_resume_version", 0) == 1 &&
             initial.value("ice_config_version", 0) == 1 &&
             initial.value("user_id", "") == "123456789" &&
             !initial.contains("reconnect_token") &&
             initial.dump().find("PW1234") == std::string::npos,
         "device password stays out of the initial signaling request while preserving login metadata");

  nlohmann::json challenge = {
      {"type", "login_challenge"},
      {"device_key_version", 1},
      {"user_id", "123456789"},
      {"password_required", true},
      {"nonce", std::string(64, 'a')}};
  const int answered = login.Exchange(
      MiniRtcSignalExchangeStage::IncomingMessage, challenge, identity.get(),
      response, sizeof(response));
  Expect(answered > 0 && login.UsedPassword(),
         "legacy identity password is sent only after the challenge");
  const auto reply = nlohmann::json::parse(response, response + answered);
  Expect(reply.value("type", "") == "login" &&
             reply.value("session_resume_version", 0) == 1 &&
             reply.value("ice_config_version", 0) == 1 &&
             reply.value("user_id", "") == "123456789@PW1234" &&
             reply.contains("device_key") &&
             !reply.contains("reconnect_token"),
         "challenge response authenticates the requested device identity");
  const auto completed = nlohmann::json{{"type", "login"},
                                        {"status", "success"},
                                        {"device_key_version", 1},
                                        {"user_id", "123456789"}};
  Expect(login.Exchange(MiniRtcSignalExchangeStage::IncomingMessage,
                        completed, identity.get(), response,
                        sizeof(response)) == 0 &&
             !login.Pending(),
         "successful device login clears its challenge state");
}

}  // namespace

int main() try {
  ThreePeerExchange();
  ManualRecordWins();
  DeviceLoginKeepsPasswordOutOfInitialRequest();
  if (failures) {
    std::cerr << failures << " failure(s)\n";
    return 1;
  }
  std::cout << "paired_contacts_test: ok\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << "paired_contacts_test: " << error.what() << '\n';
  return 1;
}

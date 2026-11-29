/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-29
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _PAIRED_CONTACTS_H_
#define _PAIRED_CONTACTS_H_

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "lan_discovery.h"

namespace crossdesk::lan {

// Contact exchange lets a device that is already paired with two peers tell
// each of them about the other. The record is only a suggestion: it is not a
// trust grant, it carries no credential, and the introduced endpoint is always
// taken from this device's own passive discovery, never from the introducer.
//
// Wire contract (all fields validated, all strings bounded):
//   type              "paired_contacts_v1"
//   version           1
//   sender_public_key 64 lowercase hex (Ed25519, same key as device trust)
//   sender_lan_id     32 lowercase hex (LAN Identity::id())
//   sender_name       <= 128 UTF-8 bytes, no control characters
//   issued_at         Unix seconds
//   nonce             echo of the receiver's fresh challenge (32 lowercase hex)
//   contacts          up to 128 entries {lan_id, public_key, name}
//   signature         128 lowercase hex over the canonical transcript
inline constexpr char kPairedContactsMessageType[] = "paired_contacts_v1";
inline constexpr char kPairedContactsChallengeType[] = "paired_contacts_challenge";
inline constexpr char kPairedContactsOptOutType[] = "paired_contacts_opt_out";
inline constexpr char kPairedContactsCapabilityField[] = "paired_contacts_version";
inline constexpr uint8_t kPairedContactsVersion = 1;
inline constexpr size_t kPairedContactsMaxWireBytes = 64 * 1024;
inline constexpr size_t kPairedContactsMaxCount = 128;
inline constexpr size_t kPairedContactsMaxDismissed = 128;
inline constexpr int kPairedContactsStoreVersion = 1;

struct PairedContact {
  std::string lan_id;        // 32 lowercase hex, the introduced LAN identity
  std::string public_key;    // 64 lowercase hex, the introduced signing key
  std::string name;          // peer-supplied label, validated
  std::string introduced_by; // 64 lowercase hex, the vouching device
  uint64_t updated_at = 0;   // Unix seconds

  bool operator==(const PairedContact& other) const {
    return lan_id == other.lan_id && public_key == other.public_key &&
           name == other.name && introduced_by == other.introduced_by &&
           updated_at == other.updated_at;
  }
};

struct PairedContactBundle {
  std::string sender_public_key;
  std::string sender_lan_id;
  std::string sender_name;
  uint64_t issued_at = 0;
  // Echo of the receiver's fresh per-session challenge. A response is only
  // valid for the exact connection and handshake that produced it.
  std::string nonce;
  std::vector<PairedContact> contacts;  // introduced_by is filled by receiver
};

struct PairedContactOptOut {
  std::string sender_public_key;
  uint64_t issued_at = 0;
  std::string nonce;
};

enum class PairedContactHandshakeResult {
  accepted,
  duplicate,
  malformed,
};

using ContactSigner = std::function<std::string(std::string_view)>;
using ContactVerifier =
    std::function<bool(std::string_view public_key, std::string_view transcript,
                       std::string_view signature)>;

// Canonical domain-separated transcript. Contacts are sorted by lan_id and
// public_key, so reordering the JSON array cannot change what was signed.
std::string PairedContactTranscript(const PairedContactBundle& bundle);

// Validates the bundle, signs the canonical transcript, and returns the wire
// JSON. Returns an empty string and sets *error on any invalid field.
std::string BuildSignedPairedContacts(const PairedContactBundle& bundle,
                                      const ContactSigner& signer,
                                      std::string* error = nullptr);

// Parses and validates a bounded wire document, then verifies the signature
// through the supplied callback (the callback also decides whether the sender
// key is a locally paired identity). Returns nullopt on any failure.
std::optional<PairedContactBundle> ParseSignedPairedContacts(
    std::string_view wire, const ContactVerifier& verifier,
    std::string* error = nullptr);

std::string PairedContactOptOutTranscript(const PairedContactOptOut& opt_out);
std::string BuildSignedPairedContactOptOut(const PairedContactOptOut& opt_out,
                                           const ContactSigner& signer,
                                           std::string* error = nullptr);
std::optional<PairedContactOptOut> ParseSignedPairedContactOptOut(
    std::string_view wire, const ContactVerifier& verifier,
    std::string* error = nullptr);

// Per-connection handshake. Callers own timing/rate limits; this object only
// enforces the nonce state machine:
//   * a fresh challenge must precede every response we accept;
//   * a response is only due after the peer's identity was verified on this
//     connection (or by the caller's existing per-session trust proof);
//   * an accepted response cannot be replayed for the same challenge.
class PairedContactHandshake {
 public:
  bool SetRemoteSupports(bool supported);
  bool remote_supports() const { return remote_supports_; }

  // Returns the nonce to send, or nullopt when a challenge is already
  // outstanding. Starting a challenge invalidates the previous verification.
  std::optional<std::string> StartChallenge(std::string nonce);
  void ExpireChallenge();
  bool challenge_outstanding() const { return !challenge_to_peer_.empty(); }
  const std::string& challenge_nonce() const { return challenge_to_peer_; }

  // Accepts a peer challenge and marks the peer as currently opted in.
  PairedContactHandshakeResult ReceiveChallenge(std::string_view nonce);
  const std::string& peer_challenge_nonce() const { return peer_challenge_; }
  // peer_identity_verified is the caller's per-connection proof (host-side
  // device-trust verification) or peer_verified() after a valid response.
  // allow_session_proof permits a host's per-connection device-trust proof to
  // survive a local opt-out; controllers never pass it, so they cannot resume
  // from an old host key without a fresh signed response.
  bool ResponseDue(bool peer_identity_verified,
                   bool allow_session_proof = false) const;
  void MarkResponseSent();

  bool IsExpectedResponse(std::string_view nonce) const;
  void MarkResponseAccepted();
  bool response_accepted() const { return response_accepted_; }
  void MarkPeerVerified(std::string public_key);
  bool peer_verified() const { return peer_verified_; }
  const std::string& verified_peer_key() const { return verified_peer_key_; }

  void OnRemoteOptOut();
  // Withdrawal of our own opt-in. Keeps remote_supports so a later local
  // re-enable can challenge the same connection without a reconnect.
  void OnLocalOptOut();

 private:
  bool remote_supports_ = false;
  bool peer_verified_ = false;
  bool fresh_proof_required_ = false;
  bool response_sent_ = false;
  bool response_accepted_ = false;
  std::string challenge_to_peer_;
  std::string peer_challenge_;
  std::string verified_peer_key_;
};

// Persistent cache of vouched-for contacts. This is deliberately separate from
// TrustedDevices: it never grants admission, never stores passwords and is
// honored only after the introducer is still in the trusted list.
class PairedContactsStore {
 public:
  explicit PairedContactsStore(std::filesystem::path path);

  // Throws on corruption, unsafe permissions or a missing directory. Never
  // rewrites the file in that case.
  void Reload();
  std::vector<PairedContact> Contacts() const;
  bool IsDismissed(std::string_view lan_id) const;

  // Returns false when ignored: dismissed, full, or a conflicting identity
  // already owns the same lan_id/public_key.
  bool Upsert(const PairedContact& contact, uint64_t now);
  struct AppliedContacts {
    size_t stored = 0;
    std::vector<PairedContact> retracted;
  };
  // One transactional reconciliation of everything an introducer vouches for:
  // removes previously introduced contacts absent from `contacts`, upserts the
  // rest, filters self/duplicates/dismissed entries and saves once.
  AppliedContacts ApplyIntroduced(std::string_view introducer,
                                  const std::vector<PairedContact>& contacts,
                                  std::string_view own_public_key,
                                  std::string_view own_lan_id, uint64_t now);
  // Explicit user removal. The tombstone survives contact-list clearing so a
  // later reintroduction cannot silently undo the user's choice.
  bool Dismiss(std::string_view lan_id);
  // Remove every contact vouched for by this device (trust removal/revocation).
  size_t RemoveIntroducedBy(std::string_view public_key);
  // Opt-out clears derived contacts but keeps explicit-removal tombstones.
  size_t ClearContacts();
  uint64_t revision() const;

 private:
  void Save(const std::vector<PairedContact>& contacts,
            const std::vector<std::string>& dismissed) const;

  std::filesystem::path path_;
  mutable std::mutex mutex_;
  std::vector<PairedContact> contacts_;
  std::vector<std::string> dismissed_;
  uint64_t revision_ = 0;
};

struct ReachablePairedContact {
  PairedContact contact;
  std::string address;  // source address of a fresh local discovery beacon
  unsigned port = 0;    // listener port advertised by that beacon
};

// Pure two-way opt-in policy predicate. The runtime additionally requires a
// fresh per-session challenge/response before accepting or releasing contents.
bool PairedContactExchangeAllowed(bool local_opt_in, bool remote_opt_in,
                                  bool sender_trusted);

struct PairedContactApplyResult {
  size_t stored = 0;
  // Contacts this introducer vouched for previously that its new authoritative
  // list no longer contains.
  std::vector<PairedContact> retracted;
};

// Applies one verified bundle: filters self, upserts vouched contacts and
// retracts contacts from the same introducer that are absent from the list.
PairedContactApplyResult ApplyPairedContactBundle(
    PairedContactsStore& store, const PairedContactBundle& bundle,
    std::string_view own_public_key, std::string_view own_lan_id,
    uint64_t now);

// Matches contacts to fresh local beacons by the demonstrated 16-hex prefix of
// their 32-hex LAN id. Only the local datagram source and advertised port are
// returned; an introducer-supplied address is never usable as a route.
std::vector<ReachablePairedContact> ReachablePairedContacts(
    const std::vector<PairedContact>& contacts,
    const std::vector<DiscoveredPeer>& peers, std::string_view own_lan_id);

bool ValidPairedContactLabel(std::string_view value);
bool IsLowerHex(std::string_view value, size_t bytes);

}  // namespace crossdesk::lan

#endif

/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-29
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "paired_contacts.h"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

#include "nlohmann/json.hpp"
#include "private_file.h"

namespace crossdesk::lan {
namespace {

using Json = nlohmann::json;

bool Fail(std::string* error, const char* text) {
  if (error) *error = text;
  return false;
}

bool ValidContactFields(const PairedContact& contact) {
  return IsLowerHex(contact.lan_id, 16) &&
         IsLowerHex(contact.public_key, 32) &&
         ValidPairedContactLabel(contact.name) &&
         IsLowerHex(contact.introduced_by, 32);
}

bool ValidBundle(const PairedContactBundle& bundle, std::string* error) {
  if (!IsLowerHex(bundle.sender_public_key, 32))
    return Fail(error, "invalid sender public key");
  if (!IsLowerHex(bundle.sender_lan_id, 16))
    return Fail(error, "invalid sender LAN id");
  if (!ValidPairedContactLabel(bundle.sender_name))
    return Fail(error, "invalid sender name");
  if (!bundle.issued_at) return Fail(error, "missing issue time");
  if (!IsLowerHex(bundle.nonce, 16)) return Fail(error, "invalid nonce");
  if (bundle.contacts.size() > kPairedContactsMaxCount)
    return Fail(error, "too many contacts");
  std::set<std::string> lan_ids, keys;
  for (const auto& contact : bundle.contacts) {
    if (!IsLowerHex(contact.lan_id, 16) ||
        !IsLowerHex(contact.public_key, 32) ||
        !ValidPairedContactLabel(contact.name))
      return Fail(error, "invalid contact");
    if (contact.lan_id == bundle.sender_lan_id ||
        contact.public_key == bundle.sender_public_key)
      return Fail(error, "contact repeats sender identity");
    if (!lan_ids.insert(contact.lan_id).second ||
        !keys.insert(contact.public_key).second)
      return Fail(error, "duplicate contact");
  }
  return true;
}

std::vector<PairedContact> SortedContacts(
    const std::vector<PairedContact>& contacts) {
  auto sorted = contacts;
  std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
    if (a.lan_id != b.lan_id) return a.lan_id < b.lan_id;
    return a.public_key < b.public_key;
  });
  return sorted;
}

Json ContactArray(const std::vector<PairedContact>& sorted) {
  Json contacts = Json::array();
  for (const auto& contact : sorted) {
    contacts.push_back({{"lan_id", contact.lan_id},
                        {"public_key", contact.public_key},
                        {"name", contact.name}});
  }
  return contacts;
}

}  // namespace

bool IsLowerHex(std::string_view value, size_t bytes) {
  if (value.size() != bytes * 2) return false;
  return std::all_of(value.begin(), value.end(), [](unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}

bool ValidPairedContactLabel(std::string_view value) {
  if (value.size() > 128) return false;
  return std::all_of(value.begin(), value.end(), [](unsigned char c) {
    return c >= 0x20 && c != 0x7f;
  });
}

std::string PairedContactTranscript(const PairedContactBundle& bundle) {
  return Json::array({"crossdesk.paired-contacts.v1", bundle.sender_public_key,
                      bundle.sender_lan_id, bundle.sender_name,
                      bundle.issued_at, bundle.nonce,
                      ContactArray(SortedContacts(bundle.contacts))})
      .dump();
}

std::string BuildSignedPairedContacts(const PairedContactBundle& bundle,
                                      const ContactSigner& signer,
                                      std::string* error) {
  if (!signer) {
    Fail(error, "no signer");
    return {};
  }
  PairedContactBundle canonical = bundle;
  canonical.contacts = SortedContacts(bundle.contacts);
  if (!ValidBundle(canonical, error)) return {};
  try {
    const auto signature = signer(PairedContactTranscript(canonical));
    if (!IsLowerHex(signature, 64)) {
      Fail(error, "invalid signature encoding");
      return {};
    }
    Json wire = {{"type", kPairedContactsMessageType},
                 {"version", kPairedContactsVersion},
                 {"sender_public_key", canonical.sender_public_key},
                 {"sender_lan_id", canonical.sender_lan_id},
                 {"sender_name", canonical.sender_name},
                 {"issued_at", canonical.issued_at},
                 {"nonce", canonical.nonce},
                 {"contacts", ContactArray(canonical.contacts)},
                 {"signature", signature}};
    auto text = wire.dump();
    if (text.size() > kPairedContactsMaxWireBytes) {
      Fail(error, "contact bundle too large");
      return {};
    }
    return text;
  } catch (const std::exception&) {
    Fail(error, "signing failed");
    return {};
  }
}

std::optional<PairedContactBundle> ParseSignedPairedContacts(
    std::string_view wire, const ContactVerifier& verifier,
    std::string* error) {
  if (wire.empty() || wire.size() > kPairedContactsMaxWireBytes) {
    Fail(error, "contact bundle size");
    return std::nullopt;
  }
  if (!verifier) {
    Fail(error, "no verifier");
    return std::nullopt;
  }
  try {
    const auto document = Json::parse(wire.begin(), wire.end(), nullptr, false);
    if (!document.is_object() || document.size() != 9)
      return Fail(error, "malformed contact bundle"), std::nullopt;
    if (document.at("type") != kPairedContactsMessageType ||
        document.at("version") != kPairedContactsVersion)
      return Fail(error, "unsupported contact bundle"), std::nullopt;
    PairedContactBundle bundle;
    bundle.sender_public_key = document.at("sender_public_key").get<std::string>();
    bundle.sender_lan_id = document.at("sender_lan_id").get<std::string>();
    bundle.sender_name = document.at("sender_name").get<std::string>();
    if (!document.at("issued_at").is_number_unsigned())
      return Fail(error, "invalid issue time"), std::nullopt;
    bundle.issued_at = document.at("issued_at").get<uint64_t>();
    bundle.nonce = document.at("nonce").get<std::string>();
    const auto& contacts = document.at("contacts");
    if (!contacts.is_array()) return Fail(error, "invalid contacts"), std::nullopt;
    if (contacts.size() > kPairedContactsMaxCount)
      return Fail(error, "too many contacts"), std::nullopt;
    for (const auto& row : contacts) {
      if (!row.is_object() || row.size() != 3)
        return Fail(error, "invalid contact"), std::nullopt;
      PairedContact contact;
      contact.lan_id = row.at("lan_id").get<std::string>();
      contact.public_key = row.at("public_key").get<std::string>();
      contact.name = row.at("name").get<std::string>();
      bundle.contacts.push_back(std::move(contact));
    }
    bundle.contacts = SortedContacts(bundle.contacts);
    if (!ValidBundle(bundle, error)) return std::nullopt;
    const auto signature = document.at("signature").get<std::string>();
    if (!IsLowerHex(signature, 64)) {
      Fail(error, "invalid signature encoding");
      return std::nullopt;
    }
    if (!verifier(bundle.sender_public_key, PairedContactTranscript(bundle),
                  signature)) {
      Fail(error, "signature rejected");
      return std::nullopt;
    }
    return bundle;
  } catch (const std::exception&) {
    Fail(error, "malformed contact bundle");
    return std::nullopt;
  }
}

std::string PairedContactOptOutTranscript(const PairedContactOptOut& opt_out) {
  return Json::array({"crossdesk.paired-contacts.optout.v1",
                      opt_out.sender_public_key, opt_out.issued_at,
                      opt_out.nonce})
      .dump();
}

std::string BuildSignedPairedContactOptOut(
    const PairedContactOptOut& opt_out, const ContactSigner& signer,
    std::string* error) {
  if (!signer) {
    Fail(error, "no signer");
    return {};
  }
  if (!IsLowerHex(opt_out.sender_public_key, 32) || !opt_out.issued_at ||
      !IsLowerHex(opt_out.nonce, 16)) {
    Fail(error, "invalid opt-out");
    return {};
  }
  try {
    const auto signature = signer(PairedContactOptOutTranscript(opt_out));
    if (!IsLowerHex(signature, 64)) {
      Fail(error, "invalid signature encoding");
      return {};
    }
    return Json{{"type", kPairedContactsOptOutType},
                {"version", kPairedContactsVersion},
                {"sender_public_key", opt_out.sender_public_key},
                {"issued_at", opt_out.issued_at},
                {"nonce", opt_out.nonce},
                {"signature", signature}}
        .dump();
  } catch (const std::exception&) {
    Fail(error, "signing failed");
    return {};
  }
}

std::optional<PairedContactOptOut> ParseSignedPairedContactOptOut(
    std::string_view wire, const ContactVerifier& verifier,
    std::string* error) {
  if (wire.empty() || wire.size() > 2048) {
    Fail(error, "opt-out size");
    return std::nullopt;
  }
  if (!verifier) {
    Fail(error, "no verifier");
    return std::nullopt;
  }
  try {
    const auto document = Json::parse(wire.begin(), wire.end(), nullptr, false);
    if (!document.is_object() || document.size() != 6)
      return Fail(error, "malformed opt-out"), std::nullopt;
    if (document.at("type") != kPairedContactsOptOutType ||
        document.at("version") != kPairedContactsVersion)
      return Fail(error, "unsupported opt-out"), std::nullopt;
    PairedContactOptOut opt_out;
    opt_out.sender_public_key =
        document.at("sender_public_key").get<std::string>();
    if (!document.at("issued_at").is_number_unsigned())
      return Fail(error, "invalid issue time"), std::nullopt;
    opt_out.issued_at = document.at("issued_at").get<uint64_t>();
    opt_out.nonce = document.at("nonce").get<std::string>();
    if (!IsLowerHex(opt_out.sender_public_key, 32) ||
        !IsLowerHex(opt_out.nonce, 16) || !opt_out.issued_at)
      return Fail(error, "invalid opt-out"), std::nullopt;
    const auto signature = document.at("signature").get<std::string>();
    if (!IsLowerHex(signature, 64) ||
        !verifier(opt_out.sender_public_key,
                  PairedContactOptOutTranscript(opt_out), signature))
      return Fail(error, "opt-out signature rejected"), std::nullopt;
    return opt_out;
  } catch (const std::exception&) {
    Fail(error, "malformed opt-out");
    return std::nullopt;
  }
}

bool PairedContactHandshake::SetRemoteSupports(bool supported) {
  if (remote_supports_ == supported) return false;
  remote_supports_ = supported;
  if (!supported) {
    // Keep verified_peer_key_ as the last proven identity for this connection:
    // it is needed to attribute a signed opt-out that races a capability
    // withdrawal. It never authorizes a response without peer_verified_.
    peer_verified_ = false;
    fresh_proof_required_ = true;
    response_sent_ = false;
    response_accepted_ = false;
    challenge_to_peer_.clear();
    peer_challenge_.clear();
  }
  return true;
}

std::optional<std::string> PairedContactHandshake::StartChallenge(
    std::string nonce) {
  if (!IsLowerHex(nonce, 16) || !challenge_to_peer_.empty()) return std::nullopt;
  challenge_to_peer_ = std::move(nonce);
  response_accepted_ = false;
  // A new challenge starts a new proof round: never let an old verified key
  // authorize disclosure for it. The key itself is retained only so a signed
  // opt-out can still be attributed to this connection's proven peer.
  peer_verified_ = false;
  return challenge_to_peer_;
}

void PairedContactHandshake::ExpireChallenge() {
  challenge_to_peer_.clear();
  response_accepted_ = false;
}

PairedContactHandshakeResult PairedContactHandshake::ReceiveChallenge(
    std::string_view nonce) {
  if (!IsLowerHex(nonce, 16)) return PairedContactHandshakeResult::malformed;
  if (peer_challenge_ == nonce) return PairedContactHandshakeResult::duplicate;
  peer_challenge_ = nonce;
  response_sent_ = false;
  // A challenge proves the peer currently wants the exchange. It is not a
  // response and cannot by itself make us disclose anything.
  remote_supports_ = true;
  return PairedContactHandshakeResult::accepted;
}

bool PairedContactHandshake::ResponseDue(bool peer_identity_verified,
                                         bool allow_session_proof) const {
  return remote_supports_ && !peer_challenge_.empty() && !response_sent_ &&
         (peer_verified_ ||
          (peer_identity_verified &&
           (allow_session_proof || !fresh_proof_required_)));
}

void PairedContactHandshake::MarkResponseSent() { response_sent_ = true; }

bool PairedContactHandshake::IsExpectedResponse(std::string_view nonce) const {
  return !challenge_to_peer_.empty() && !response_accepted_ &&
         !peer_verified_ && nonce == challenge_to_peer_;
}

void PairedContactHandshake::MarkResponseAccepted() {
  response_accepted_ = true;
}

void PairedContactHandshake::MarkPeerVerified(std::string public_key) {
  peer_verified_ = true;
  fresh_proof_required_ = false;
  verified_peer_key_ = std::move(public_key);
}

void PairedContactHandshake::OnRemoteOptOut() {
  remote_supports_ = false;
  peer_verified_ = false;
  fresh_proof_required_ = true;
  response_sent_ = false;
  response_accepted_ = false;
  challenge_to_peer_.clear();
  peer_challenge_.clear();
}

void PairedContactHandshake::OnLocalOptOut() {
  peer_verified_ = false;
  fresh_proof_required_ = true;
  response_sent_ = false;
  response_accepted_ = false;
  challenge_to_peer_.clear();
  peer_challenge_.clear();
}

PairedContactsStore::PairedContactsStore(std::filesystem::path path)
    : path_(std::move(path)) {
  Reload();
}

void PairedContactsStore::Reload() {
  std::lock_guard lock(mutex_);
  contacts_.clear();
  dismissed_.clear();
  revision_ = 0;
  if (!path_.parent_path().empty())
    private_file::EnsureDirectory(path_.parent_path());
  if (!std::filesystem::exists(path_)) return;
  if (!std::filesystem::is_regular_file(path_))
    throw std::runtime_error("Unreadable paired contacts store");
  const auto text = private_file::Read(path_);
  const auto saved = Json::parse(text, nullptr, false);
  if (!saved.is_object() || saved.value("version", 0) !=
                                kPairedContactsStoreVersion)
    throw std::runtime_error("Invalid paired contacts store");
  const auto contacts = saved.find("contacts");
  const auto dismissed = saved.find("dismissed");
  if (contacts == saved.end() || !contacts->is_array() ||
      contacts->size() > kPairedContactsMaxCount ||
      dismissed == saved.end() || !dismissed->is_array() ||
      dismissed->size() > kPairedContactsMaxDismissed)
    throw std::runtime_error("Invalid paired contacts store");
  std::set<std::string> dismissed_ids;
  for (const auto& row : *dismissed) {
    if (!row.is_string()) throw std::runtime_error("Invalid dismissal");
    const auto id = row.get<std::string>();
    if (!IsLowerHex(id, 16) || !dismissed_ids.insert(id).second)
      throw std::runtime_error("Invalid dismissal");
    dismissed_.push_back(id);
  }
  std::set<std::string> lan_ids, keys;
  for (const auto& row : *contacts) {
    if (!row.is_object() || row.size() != 5)
      throw std::runtime_error("Invalid contact row");
    PairedContact contact;
    contact.lan_id = row.at("lan_id").get<std::string>();
    contact.public_key = row.at("public_key").get<std::string>();
    contact.name = row.at("name").get<std::string>();
    contact.introduced_by = row.at("introduced_by").get<std::string>();
    contact.updated_at = row.at("updated_at").get<uint64_t>();
    if (!ValidContactFields(contact) || dismissed_ids.count(contact.lan_id) ||
        !lan_ids.insert(contact.lan_id).second ||
        !keys.insert(contact.public_key).second)
      throw std::runtime_error("Invalid contact row");
    contacts_.push_back(std::move(contact));
  }
  std::sort(contacts_.begin(), contacts_.end(), [](const auto& a, const auto& b) {
    return a.lan_id < b.lan_id;
  });
}

std::vector<PairedContact> PairedContactsStore::Contacts() const {
  std::lock_guard lock(mutex_);
  return contacts_;
}

bool PairedContactsStore::IsDismissed(std::string_view lan_id) const {
  std::lock_guard lock(mutex_);
  return std::find(dismissed_.begin(), dismissed_.end(), lan_id) !=
         dismissed_.end();
}

void PairedContactsStore::Save(const std::vector<PairedContact>& contacts,
                               const std::vector<std::string>& dismissed) const {
  Json rows = Json::array();
  auto sorted = contacts;
  std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
    return a.lan_id < b.lan_id;
  });
  for (const auto& contact : sorted) {
    rows.push_back({{"lan_id", contact.lan_id},
                    {"public_key", contact.public_key},
                    {"name", contact.name},
                    {"introduced_by", contact.introduced_by},
                    {"updated_at", contact.updated_at}});
  }
  const auto text = Json{{"version", kPairedContactsStoreVersion},
                         {"contacts", rows},
                         {"dismissed", dismissed}}
                        .dump();
  if (text.size() > 64 * 1024)
    throw std::runtime_error("Paired contacts store too large");
  private_file::Write(path_, text);
}

bool PairedContactsStore::Upsert(const PairedContact& contact, uint64_t now) {
  if (!ValidContactFields(contact)) return false;
  PairedContact next = contact;
  next.updated_at = now;
  std::lock_guard lock(mutex_);
  if (std::find(dismissed_.begin(), dismissed_.end(), next.lan_id) !=
      dismissed_.end())
    return false;
  auto rows = contacts_;
  for (auto& existing : rows) {
    if (existing.lan_id == next.lan_id) {
      if (existing.public_key != next.public_key) return false;
      if (existing.name == next.name &&
          existing.introduced_by == next.introduced_by &&
          existing.public_key == next.public_key)
        return false;
      existing = next;
      Save(rows, dismissed_);
      contacts_.swap(rows);
      ++revision_;
      return true;
    }
    if (existing.public_key == next.public_key) return false;
  }
  if (rows.size() >= kPairedContactsMaxCount) return false;
  rows.push_back(std::move(next));
  Save(rows, dismissed_);
  contacts_.swap(rows);
  ++revision_;
  return true;
}

PairedContactsStore::AppliedContacts PairedContactsStore::ApplyIntroduced(
    std::string_view introducer, const std::vector<PairedContact>& contacts,
    std::string_view own_public_key, std::string_view own_lan_id,
    uint64_t now) {
  AppliedContacts result;
  if (!IsLowerHex(introducer, 32)) return result;
  std::lock_guard lock(mutex_);
  std::set<std::string> incoming;
  for (const auto& contact : contacts)
    if (IsLowerHex(contact.lan_id, 16)) incoming.insert(contact.lan_id);
  auto rows = contacts_;
  for (auto it = rows.begin(); it != rows.end();) {
    if (it->introduced_by == introducer && !incoming.count(it->lan_id)) {
      result.retracted.push_back(*it);
      it = rows.erase(it);
    } else {
      ++it;
    }
  }
  std::set<std::string> accepted;
  for (const auto& contact : contacts) {
    if (!IsLowerHex(contact.lan_id, 16) ||
        !IsLowerHex(contact.public_key, 32) ||
        !ValidPairedContactLabel(contact.name))
      continue;
    if (contact.public_key == own_public_key ||
        contact.lan_id == own_lan_id ||
        !accepted.insert(contact.lan_id).second ||
        std::find(dismissed_.begin(), dismissed_.end(), contact.lan_id) !=
            dismissed_.end())
      continue;
    PairedContact next = contact;
    next.introduced_by = std::string(introducer);
    next.updated_at = now;
    auto existing = std::find_if(rows.begin(), rows.end(), [&](const auto& row) {
      return row.lan_id == next.lan_id;
    });
    if (existing != rows.end()) {
      if (existing->public_key != next.public_key) continue;
      if (existing->name == next.name &&
          existing->introduced_by == next.introduced_by)
        continue;
      *existing = next;
      ++result.stored;
      continue;
    }
    if (std::any_of(rows.begin(), rows.end(), [&](const auto& row) {
          return row.public_key == next.public_key;
        }))
      continue;
    if (rows.size() >= kPairedContactsMaxCount) continue;
    rows.push_back(std::move(next));
    ++result.stored;
  }
  if (result.stored == 0 && result.retracted.empty()) return result;
  Save(rows, dismissed_);
  contacts_.swap(rows);
  ++revision_;
  return result;
}

bool PairedContactsStore::Dismiss(std::string_view lan_id) {
  if (!IsLowerHex(lan_id, 16)) return false;
  std::lock_guard lock(mutex_);
  if (std::find(dismissed_.begin(), dismissed_.end(), lan_id) !=
      dismissed_.end())
    return true;
  if (dismissed_.size() >= kPairedContactsMaxDismissed) return false;
  auto dismissed = dismissed_;
  dismissed.emplace_back(lan_id);
  auto rows = contacts_;
  rows.erase(std::remove_if(rows.begin(), rows.end(),
                            [&](const auto& contact) {
                              return contact.lan_id == lan_id;
                            }),
             rows.end());
  Save(rows, dismissed);
  contacts_.swap(rows);
  dismissed_.swap(dismissed);
  ++revision_;
  return true;
}

size_t PairedContactsStore::RemoveIntroducedBy(
    std::string_view public_key) {
  if (!IsLowerHex(public_key, 32)) return 0;
  std::lock_guard lock(mutex_);
  auto rows = contacts_;
  const auto before = rows.size();
  rows.erase(std::remove_if(rows.begin(), rows.end(),
                            [&](const auto& contact) {
                              return contact.introduced_by == public_key;
                            }),
             rows.end());
  if (rows.size() == before) return 0;
  Save(rows, dismissed_);
  contacts_.swap(rows);
  ++revision_;
  return before - contacts_.size();
}

size_t PairedContactsStore::ClearContacts() {
  std::lock_guard lock(mutex_);
  if (contacts_.empty()) return 0;
  const auto count = contacts_.size();
  Save(std::vector<PairedContact>{}, dismissed_);
  contacts_.clear();
  ++revision_;
  return count;
}

uint64_t PairedContactsStore::revision() const {
  std::lock_guard lock(mutex_);
  return revision_;
}

bool PairedContactExchangeAllowed(bool local_opt_in, bool remote_opt_in,
                                  bool sender_trusted) {
  return local_opt_in && remote_opt_in && sender_trusted;
}

PairedContactApplyResult ApplyPairedContactBundle(
    PairedContactsStore& store, const PairedContactBundle& bundle,
    std::string_view own_public_key, std::string_view own_lan_id,
    uint64_t now) {
  auto applied = store.ApplyIntroduced(
      bundle.sender_public_key, bundle.contacts, own_public_key, own_lan_id,
      now);
  return {applied.stored, std::move(applied.retracted)};
}

std::vector<ReachablePairedContact> ReachablePairedContacts(
    const std::vector<PairedContact>& contacts,
    const std::vector<DiscoveredPeer>& peers, std::string_view own_lan_id) {
  std::vector<ReachablePairedContact> result;
  for (const auto& contact : contacts) {
    if (!IsLowerHex(contact.lan_id, 16) || contact.lan_id == own_lan_id)
      continue;
    const DiscoveredPeer* best = nullptr;
    for (const auto& peer : peers) {
      // The beacon only carries a 16-byte prefix. Matching the full 32-hex id
      // against that prefix is a routing hint, never an identity proof.
      if (peer.device_id.size() != 16 ||
          contact.lan_id.compare(0, 16, peer.device_id) != 0 ||
          peer.address.empty() || peer.address.size() > 128 ||
          peer.port == 0 || peer.port > 65535)
        continue;
      if (!best || peer.last_seen > best->last_seen) best = &peer;
    }
    if (!best) continue;
    const bool duplicate = std::any_of(result.begin(), result.end(),
        [&](const auto& row) { return row.contact.lan_id == contact.lan_id; });
    if (duplicate) continue;
    result.push_back({contact, best->address, best->port});
  }
  return result;
}

}  // namespace crossdesk::lan

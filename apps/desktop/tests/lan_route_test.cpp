// Offline checks for the saved-device reconnect route. Certificate pinning is
// exercised with two real self-signed certificates; the probe lifecycle is
// exercised through the production state machine. Discovery's candidate
// selection has its own target (lan_discovery_test).
//
//   xmake build lan_route_test && xmake run lan_route_test
#include <openssl/evp.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <chrono>
#include <iostream>
#include <string_view>
#include <utility>

#include "network/lan/lan_certificate.h"
#include "network/lan/lan_route.h"

namespace {

using crossdesk::lan::CertificateFingerprint;
using crossdesk::lan::CertificateMatchesPin;
using crossdesk::lan::route::kProbeWindow;
using crossdesk::lan::route::SavedProbe;
using Action = SavedProbe::Action;

int failures = 0;

void Expect(bool condition, const char* message) {
  if (condition) return;
  std::cerr << "FAIL: " << message << '\n';
  ++failures;
}

struct Certificate {
  EVP_PKEY* key = nullptr;
  X509* certificate = nullptr;
  Certificate() = default;
  Certificate(const Certificate&) = delete;
  Certificate& operator=(const Certificate&) = delete;
  ~Certificate() {
    X509_free(certificate);
    EVP_PKEY_free(key);
  }
};

bool MakeCertificate(Certificate& out, const char* common_name, long serial) {
  out.key = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "prime256v1");
  out.certificate = X509_new();
  if (!out.key || !out.certificate) return false;
  X509_set_version(out.certificate, 2);
  ASN1_INTEGER_set(X509_get_serialNumber(out.certificate), serial);
  X509_gmtime_adj(X509_getm_notBefore(out.certificate), -300);
  X509_gmtime_adj(X509_getm_notAfter(out.certificate), 3600);
  X509_set_pubkey(out.certificate, out.key);
  auto* name = X509_get_subject_name(out.certificate);
  if (X509_NAME_add_entry_by_txt(
          name, "CN", MBSTRING_ASC,
          reinterpret_cast<const unsigned char*>(common_name), -1, -1, 0) != 1)
    return false;
  X509_set_issuer_name(out.certificate, name);
  const std::pair<int, const char*> extensions[] = {
      {NID_basic_constraints, "critical,CA:FALSE"},
      {NID_key_usage, "critical,digitalSignature"},
      {NID_ext_key_usage, "serverAuth"}};
  for (const auto& [nid, value] : extensions) {
    X509_EXTENSION* extension = X509V3_EXT_conf_nid(
        nullptr, nullptr, nid, const_cast<char*>(value));
    if (!extension) return false;
    const int added = X509_add_ext(out.certificate, extension, -1);
    X509_EXTENSION_free(extension);
    if (added != 1) return false;
  }
  return X509_sign(out.certificate, out.key, EVP_sha256()) > 0;
}

void PinnedCertificate() {
  Certificate saved, changed;
  Expect(MakeCertificate(saved, "saved-host", 1), "saved certificate created");
  // Same subject, same host: a replacement certificate still must not pass the
  // pin from the saved endpoint.
  Expect(MakeCertificate(changed, "saved-host", 2),
         "replacement certificate created");
  if (!saved.certificate || !changed.certificate) return;
  const auto pin = CertificateFingerprint(saved.certificate);
  const auto changed_pin = CertificateFingerprint(changed.certificate);
  Expect(pin.size() == 64, "SHA-256 pin is 64 lowercase hex characters");
  Expect(!changed_pin.empty() && changed_pin != pin,
         "a replacement certificate has a different pin");
  Expect(CertificateMatchesPin(pin, pin),
         "the saved endpoint's exact certificate matches its pin");
  Expect(!CertificateMatchesPin(changed_pin, pin),
         "a changed certificate never matches the saved pin");
  Expect(!CertificateMatchesPin(pin, std::string_view{}),
         "an empty pin never adopts an alternative");
}

void AdoptsSameCertificateOnPhysicalPath() {
  SavedProbe probe;
  probe.Begin();
  Expect(probe.pending(), "probe waits after begin");
  // TLS accepted the pinned certificate, the connection opened on a physical
  // local interface, reached the hinted address, and arrived inside the
  // window: adopt it.
  Expect(probe.CandidateOpened(true, true, false, true) == Action::Adopt,
         "same certificate on a physical path is adopted");
  Expect(!probe.pending(), "adoption ends the probe");
  Expect(probe.CandidateClosed() == Action::Fail,
         "late events from a resolved probe are ignored");
}

void FallsBackWhenCandidateFails() {
  SavedProbe probe;
  probe.Begin();
  // A changed certificate fails inside the TLS handshake, so no Open follows
  // and the saved route must continue.
  Expect(probe.CandidateClosed() == Action::Continue,
         "changed certificate keeps the saved route");
  Expect(!probe.pending(), "failure ends the probe");

  probe.Begin();
  Expect(probe.CandidateTimeout() == Action::Continue,
         "timed out candidate keeps the saved route");
  Expect(!probe.pending(), "timeout ends the probe");
  Expect(probe.CandidateOpened(true, true, false, true) == Action::Fail,
         "a late success never steals an authenticated saved route");

  probe.Begin();
  Expect(probe.CandidateOpened(true, true, true, true) == Action::Continue,
         "late candidate keeps the saved route");

  probe.Begin();
  Expect(probe.CandidateOpened(true, false, false, true) == Action::Continue,
         "connection to an unexpected address keeps the saved route");

  probe.Begin();
  Expect(probe.CandidateOpened(false, true, false, true) == Action::Continue,
         "non-physical local socket keeps the saved route");
}

void SavedCloseDuringProbe() {
  SavedProbe probe;
  probe.Begin();
  Expect(probe.SavedClosed() == Action::Wait,
         "saved close keeps waiting for the verified candidate");
  Expect(probe.CandidateOpened(true, true, false, false) == Action::Adopt,
         "same certificate still completes the reconnect");

  probe.Begin();
  probe.SavedClosed();
  Expect(probe.CandidateClosed() == Action::Fail,
         "no trusted candidate remains after the saved path closes");

  probe.Begin();
  probe.SavedClosed();
  Expect(probe.CandidateTimeout() == Action::Fail,
         "candidate timeout after saved close fails the reconnect");

  probe.Begin();
  probe.SavedClosed();
  Expect(probe.CandidateOpened(false, true, false, true) == Action::Fail,
         "non-physical candidate after saved close fails the reconnect");

  Expect(probe.SavedClosed() == Action::Fail,
         "saved close without a pending candidate does not start one");
  Expect(probe.CandidateOpened(true, true, false, true) == Action::Fail,
         "candidate open without begin is rejected");
}

void KeepsClearlyFasterSavedPath() {
  using namespace std::chrono_literals;
  using crossdesk::lan::route::CompetitivePhysicalPath;
  SavedProbe probe;
  probe.Begin();
  Expect(probe.CandidateOpened(true, true, false, CompetitivePhysicalPath(7ms, 90ms)) ==
             Action::Continue, "a slower physical interface cannot displace a fast saved path");
  probe.Begin();
  Expect(probe.CandidateOpened(true, true, false, CompetitivePhysicalPath(12ms, 15ms)) ==
             Action::Adopt, "prefer the local path on a near tie");
}

}  // namespace

int main() {
  static_assert(kProbeWindow > std::chrono::milliseconds::zero() &&
                    kProbeWindow <= std::chrono::milliseconds(2000),
                "probe window stays short");
  PinnedCertificate();
  AdoptsSameCertificateOnPhysicalPath();
  FallsBackWhenCandidateFails();
  SavedCloseDuringProbe();
  KeepsClearlyFasterSavedPath();
  if (failures) {
    std::cerr << failures << " failure(s)\n";
    return 1;
  }
  std::cout << "lan_route_test: ok\n";
  return 0;
}

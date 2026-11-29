/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-29
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _LAN_CERTIFICATE_H_
#define _LAN_CERTIFICATE_H_

#include <openssl/evp.h>
#include <openssl/x509.h>

#include <string>
#include <string_view>

namespace crossdesk::lan {

// SHA-256 of the presented leaf certificate as 64 lowercase hex characters.
// This is the identity anchor for a saved-device reconnect: the exact same
// certificate must appear on any discovered alternative before credentials
// travel over it.
inline std::string CertificateFingerprint(X509* certificate) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int size = 0;
  if (!certificate ||
      X509_digest(certificate, EVP_sha256(), digest, &size) != 1)
    return {};
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string result(size * 2, '0');
  for (unsigned int i = 0; i < size; ++i) {
    result[2 * i] = kDigits[digest[i] >> 4];
    result[2 * i + 1] = kDigits[digest[i] & 15];
  }
  return result;
}

// A saved-device alternative is accepted only when the pin is non-empty and
// matches the presented leaf fingerprint exactly. Ordinary connections skip
// this check by leaving the pin empty.
inline bool CertificateMatchesPin(std::string_view fingerprint,
                                  std::string_view pin) {
  return !pin.empty() && fingerprint == pin;
}

}  // namespace crossdesk::lan

#endif

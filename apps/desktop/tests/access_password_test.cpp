#include "common/credential_cache.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>

namespace {
using namespace std::string_view_literals;
namespace password = crossdesk::access_password;
namespace cache = crossdesk::credential_cache;

bool Check(bool ok, std::string_view message) {
  if (!ok) std::cerr << message << '\n';
  return ok;
}

bool VerifyPasswordPolicy() {
  bool ok = true;
  for (std::size_t length = 0; length <= 70; ++length) {
    const std::string value(length, '!');
    ok &= Check(password::Valid(value) == (length >= 6 && length <= 64),
                "Custom password length boundary failed");
  }
  for (unsigned byte = 0; byte <= 255; ++byte) {
    auto value = std::string("Long passphrase? ");
    value[5] = static_cast<char>(byte);
    const bool accepted = byte >= 0x20 && byte <= 0x7e && byte != '@';
    ok &= Check(password::Valid(value) == accepted, "Password character boundary failed");
  }
  return Check(password::Valid("123456") && !password::Valid("      ") &&
                   password::Valid(" support punctuation! "),
               "Existing and new password formats must coexist") && ok;
}

bool VerifyIdentityMigration() {
  cache::CacheV3 legacy{};
  legacy.magic = cache::kMagic;
  legacy.version = 3;
  std::memcpy(legacy.base.client_id_with_password, "123456789@aBc123", sizeof("123456789@aBc123"));
  std::memcpy(legacy.base.self_hosted_id, "987654321@654321", sizeof("987654321@654321"));
  std::memcpy(legacy.pending_identity, "123456789@ABC123", sizeof("123456789@ABC123"));
  std::memcpy(legacy.pending_server_host, "signal.example.com", sizeof("signal.example.com"));
  std::memcpy(legacy.pending_request_id, "request-1", sizeof("request-1"));
  std::memset(legacy.base.key, 0xc0, sizeof(legacy.base.key));
  std::memset(legacy.base.iv, 0xba, sizeof(legacy.base.iv));
  legacy.pending_server_port = 9099;
  legacy.pending_self_hosted = true;
  legacy.checksum = cache::Checksum(&legacy, offsetof(cache::CacheV3, checksum));
  auto upgraded = cache::Upgrade(legacy);
  bool ok = Check(cache::Valid(legacy) &&
                 cache::PasswordPart(upgraded.client_id_with_password) == "aBc123"sv &&
                 cache::PasswordPart(upgraded.self_hosted_id) == "654321"sv &&
                 std::string_view(upgraded.pending_identity) == "123456789@ABC123"sv &&
                 std::string_view(upgraded.pending_server_host) == "signal.example.com"sv &&
                 std::string_view(upgraded.pending_request_id) == "request-1"sv &&
                 upgraded.pending_server_port == 9099 && upgraded.pending_self_hosted &&
                 std::equal(std::begin(legacy.base.key), std::end(legacy.base.key), upgraded.key) &&
                 std::equal(std::begin(legacy.base.iv), std::end(legacy.base.iv), upgraded.iv),
                 "Migrating the cache must preserve identities, pending changes and thumbnail encryption");
  const std::string value = " Headless office! " + std::string(45, 'B') + " ";
  const std::string composite = "123456789@" + value;
  ok &= Check(cache::ValidIdentity(composite) &&
                  !cache::ValidIdentity(composite + 'z') &&
                  !cache::ValidIdentity("1234567890@Long passphrase") &&
                  !cache::ValidIdentity("12345678@Long passphrase"),
              "Long passwords must not alter device ID validation");
  std::memcpy(upgraded.pending_identity, composite.c_str(), composite.size() + 1);
  cache::Seal(upgraded);
  std::array<unsigned char, sizeof(cache::CacheV4)> bytes{};
  std::memcpy(bytes.data(), &upgraded, bytes.size());
  cache::CacheV4 reloaded{};
  std::memcpy(&reloaded, bytes.data(), bytes.size());
  ok &= Check(cache::Valid(reloaded) && cache::PasswordPart(reloaded.pending_identity) == value,
              "A 64-character pending password must round-trip exactly");
  reloaded.pending_identity[73] = 'x';
  ok &= Check(!cache::Valid(reloaded), "The full pending credential must remain checksum-protected");
  return ok;
}
}  // namespace

int main() {
  return VerifyPasswordPolicy() && VerifyIdentityMigration() ? 0 : 1;
}

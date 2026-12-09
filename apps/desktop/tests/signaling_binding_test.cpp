#include "../../../core/farlink_core/src/signaling_binding.h"
#include <cassert>
#include <iostream>
#include <string>

int main() {
  using namespace crossdesk::signaling_binding;
  for (const char* input : {"example.test", "example.test/proxy/rtc", "lan-host", "192.0.2.1",
          "[2001:0db8:0:0::1]/proxy", "[::ffff:192.0.2.1]", "h/a-._~/B/"})
    assert(ValidEndpoint(input, 443));
  for (const char* input : {"", "h:443", "wss://h", "example.test/", "h/a//", "h//a", "h/a/../b",
          "h/a%2fb", "h/#", "h/?", "user@h", "host.", ".host", "host..test", "h_ost", "-h.test",
          "h-.test", "[::1%eth0]", "[::12345]", "[zzz]", "127.1", "010.0.0.1", "256.1.1.1",
          "123", "h/with space", "K.example", "h/台", "h/a\\b", "UPPER.test"})
    assert(!ValidEndpoint(input, 443));
  assert(!ValidEndpoint(std::string("a\0b", 3), 443));
  assert(ValidEndpoint("h/" + std::string(253, 'a'), 65535));
  assert(!ValidEndpoint("h/" + std::string(254, 'a'), 65535));
  assert(!ValidEndpoint("a", 0) && !ValidEndpoint("a", 65536));
  assert(Classify("", 0, false, "h/sig", 443) == Decision::FirstUse);
  assert(Classify("", 9099, false, "h/sig", 443) == Decision::Deny);
  assert(Classify("other", 443, true, "h/sig", 443) == Decision::Deny);
  assert(Classify("h/sig", 443, false, "h/sig", 443) == Decision::Deny);
  assert(Classify("h/sig", 9099, true, "h/sig", 443) == Decision::Deny);
  assert(Classify("h/sig", 443, true, "h/sig", 443) == Decision::AlreadyBound);
  std::cout << "Signaling binding endpoint and first-use policy tests passed\n";
}

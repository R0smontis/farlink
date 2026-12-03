#ifndef FARLINK_ACCESS_PASSWORD_H_
#define FARLINK_ACCESS_PASSWORD_H_

#include <cstddef>
#include <string_view>

namespace crossdesk::access_password {
inline constexpr std::size_t kMinLength = 6;
inline constexpr std::size_t kMaxLength = 64;
inline constexpr std::size_t kGeneratedLength = 6;

// Printable ASCII keeps lengths consistent across clients. '@' separates the
// device ID from the password in signaling identities. Spaces are significant.
inline constexpr bool ValidEntry(std::string_view value) {
  if (value.empty() || value.size() > kMaxLength) return false;
  bool non_space = false;
  for (const unsigned char c : value) {
    if (c < ' ' || c > '~' || c == '@') return false;
    non_space |= c != ' ';
  }
  return non_space;
}

inline constexpr bool Valid(std::string_view value) {
  return value.size() >= kMinLength && ValidEntry(value);
}
}  // namespace crossdesk::access_password

#endif

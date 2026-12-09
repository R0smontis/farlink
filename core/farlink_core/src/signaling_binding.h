#pragma once

// Include before any headers that pull in windows.h.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

#include <string>
#include <string_view>

namespace crossdesk::signaling_binding {

// This control accepts a normalized host/path and a separate port, never a URL,
// credential, query or override. The manual settings API remains more permissive.
inline bool ValidEndpoint(std::string_view endpoint, int port) {
  if (port < 1 || port > 65535 || endpoint.empty() || endpoint.size() > 255) return false;
  const auto slash = endpoint.find('/');
  const auto host = endpoint.substr(0, slash);
  if (host.empty()) return false;
  if (host.front() == '[') {
    if (host.back() != ']' || host.find_first_not_of("[0123456789abcdef:.]") != std::string_view::npos)
      return false;
    in6_addr ip{};
    if (inet_pton(AF_INET6, std::string(host.substr(1, host.size()-2)).c_str(), &ip) != 1)
      return false;
  } else if (host.find_first_not_of("0123456789.") == std::string_view::npos) {
    in_addr ip{};
    if (inet_pton(AF_INET, std::string(host).c_str(), &ip) != 1) return false;
  } else {
    if (host.size() > 253) return false;
    auto labels = host;
    for (;;) {
      const auto dot = labels.find('.');
      const auto label = labels.substr(0, dot);
      if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-' ||
          label.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != std::string_view::npos)
        return false;
      if (dot == std::string_view::npos) break;
      labels.remove_prefix(dot + 1);
    }
  }
  if (slash != std::string_view::npos) {
    auto path = endpoint.substr(slash + 1);
    if (path.empty()) return false;  // Root slash is omitted in the normalized operation.
    while (!path.empty()) {
      const auto next = path.find('/');
      const auto segment = path.substr(0, next);
      if (segment.empty() || segment == "." || segment == ".." ||
          segment.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~") != std::string_view::npos)
        return false;
      if (next == std::string_view::npos) break;
      path.remove_prefix(next + 1);
    }
  }
  return true;
}

enum class Decision { Deny, AlreadyBound, FirstUse };

inline Decision Classify(std::string_view saved_host, int saved_port, bool enabled,
                         std::string_view new_host, int new_port) {
  if (!ValidEndpoint(new_host, new_port)) return Decision::Deny;
  if (enabled && saved_host == new_host && saved_port == new_port) return Decision::AlreadyBound;
  if (enabled || !saved_host.empty() || saved_port != 0) return Decision::Deny;
  return Decision::FirstUse;
}

}  // namespace crossdesk::signaling_binding

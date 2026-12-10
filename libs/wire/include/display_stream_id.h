/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-01
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DISPLAY_STREAM_ID_H_
#define _DISPLAY_STREAM_ID_H_

#include <charconv>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace crossdesk {

// MiniRTC stream identifiers are wire-facing logical identifiers. Keep
// them independent from platform display handles and user-visible names, both
// of which may change or contain duplicate/Unicode text.
inline std::string MakeDisplayStreamId(size_t display_index) {
  return "Display" + std::to_string(display_index + 1);
}

// Decode only canonical wire labels. This also works on MiniRTC's bounded,
// not necessarily null-terminated receive callback strings.
inline std::optional<size_t> DisplayStreamIndex(std::string_view id) {
  constexpr std::string_view prefix = "Display";
  if (id.size() <= prefix.size() || id.compare(0, prefix.size(), prefix) != 0)
    return std::nullopt;
  id.remove_prefix(prefix.size());
  if (id.front() < '1' || id.front() > '9') return std::nullopt;
  size_t number = 0;
  const char* end = id.data() + id.size();
  const auto parsed = std::from_chars(id.data(), end, number);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return std::nullopt;
  return number - 1;
}

inline bool IsRegisteredDisplayStreamId(const std::string& stream_id,
                                        size_t display_count) {
  const auto slot = DisplayStreamIndex(stream_id);
  return slot && *slot < display_count;
}

// Resolves a backend-reported identifier to a stream registered with MiniRTC.
// Backends should report MakeDisplayStreamId(index); the fallbacks keep older
// capture plugins and hotplug transitions safe.
inline std::string ResolveDisplayStreamId(
    const char* reported_id, size_t display_count, int preferred_index = -1,
    const std::string& previous_id = {}) {
  if (reported_id) {
    const auto slot = DisplayStreamIndex(reported_id);
    if (slot && *slot < display_count) return reported_id;
  }

  if (preferred_index >= 0 && static_cast<size_t>(preferred_index) < display_count) {
    return MakeDisplayStreamId(static_cast<size_t>(preferred_index));
  }

  if (IsRegisteredDisplayStreamId(previous_id, display_count)) {
    return previous_id;
  }

  if (display_count == 1) {
    return MakeDisplayStreamId(0);
  }

  return {};
}

}  // namespace crossdesk

#endif
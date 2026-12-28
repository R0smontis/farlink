// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <string_view>

namespace crossdesk::voice {
// VB-CABLE's playback endpoint feeds its recording endpoint. Match the
// device family and direction, never a partial name such as "Input".
template <class Char>
bool CableEndpoint(std::basic_string_view<Char> name, bool recording) {
  char ascii[160]{};
  if (name.size() >= sizeof(ascii)) return false;
  for (size_t i = 0; i < name.size(); ++i) {
    const auto c = static_cast<unsigned>(name[i]);
    ascii[i] = c > 127 ? '?' : static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
  }
  const std::string_view text(ascii, name.size());
  if (text.find("vb-audio virtual cable") == text.npos) return false;
  return recording ? text.find("cable output (") == 0 || text.find("cable out 16ch (") == 0
                   : text.find("cable input (") == 0 || text.find("cable in 16ch (") == 0;
}
}  // namespace crossdesk::voice

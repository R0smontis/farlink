// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <chrono>
#include <cstdint>
#include <future>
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
enum class CableBlock { none, input, output, application, input_muted };

// Serialized by the owning runtime's microphone lock. Core Audio can take
// several milliseconds, so don't query it on the RTC callback or tick thread.
class CableMonitor {
 public:
  void Begin() {
    pending_previous_ = probe_.valid();
    next_ms_ = 0;
    checked_ = false;
    last_ = CableBlock::none;
  }
  bool Checked() const { return checked_; }
  CableBlock Last() const { return last_; }

  CableBlock Poll(uint64_t now, CableBlock (*read_levels)()) {
    using namespace std::chrono_literals;
    if (probe_.valid()) {
      if (probe_.wait_for(0ms) != std::future_status::ready) return CableBlock::none;
      CableBlock result = CableBlock::none;
      try { result = probe_.get(); } catch (...) {}
      if (!pending_previous_) {
        checked_ = true;
        last_ = result;
        next_ms_ = now + 1500;
        return result;
      }
      pending_previous_ = false;
    }
    if (now >= next_ms_) {
      try {
        probe_ = std::async(std::launch::async, read_levels);
      } catch (...) {
        // Metering is advisory. An unavailable meter is not evidence of mute.
        checked_ = true;
        next_ms_ = now + 1500;
      }
    }
    return CableBlock::none;
  }

 private:
  CableBlock last_ = CableBlock::none;
  bool checked_ = false;
  bool pending_previous_ = false;
  uint64_t next_ms_ = 0;
  std::future<CableBlock> probe_;
};

}  // namespace crossdesk::voice

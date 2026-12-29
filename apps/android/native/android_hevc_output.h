#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "android_h264_output.h"

namespace crossdesk::android_host {

// MediaCodec may send all three HEVC parameter sets in csd-0, repeat only
// some of them in-band or provide a separate codec-config buffer. Cache only
// the current encoder generation. Never resume a broken chain on a P frame.
class HevcOutput {
 public:
  bool Configure(const std::vector<uint8_t>& bytes) {
    Headers headers;
    return Inspect(bytes, headers) && !headers.slice;
  }

  bool Prepare(std::vector<uint8_t>& bytes, bool& key) {
    Headers headers;
    if (!Inspect(bytes, headers) || !headers.slice) return false;
    if (!headers.random_access) return started_ && !key;
    size_t missing = 0;
    for (size_t i = 0; i < sets_.size(); ++i) {
      if (sets_[i].empty()) return false;
      if (!headers.end[i]) missing += sets_[i].size();
    }
    if (missing) {
      bytes.reserve(bytes.size() + missing);
      size_t offset = 0;
      size_t inserted = 0;
      for (size_t i = 0; i < sets_.size(); ++i) {
        if (headers.end[i]) {
          offset = headers.end[i] + inserted;
        } else {
          bytes.insert(bytes.begin() + offset, sets_[i].begin(), sets_[i].end());
          offset += sets_[i].size();
          inserted += sets_[i].size();
        }
      }
    }
    started_ = true;
    key = true;
    return true;
  }

 private:
  struct Headers {
    std::array<size_t, 3> end{};
    bool slice = false, random_access = false;
  };
  bool Inspect(const std::vector<uint8_t>& bytes, Headers& headers) {
    using minirtc::android::FindStartCode;
    size_t prefix = 0;
    size_t start = FindStartCode(bytes.data(), bytes.size(), 0, &prefix);
    if (start != 0) return false;
    while (start < bytes.size()) {
      const size_t payload = start + prefix;
      if (payload + 2 >= bytes.size() || (bytes[payload] & 0x80) ||
          !(bytes[payload + 1] & 7)) return false;
      const int type = (bytes[payload] >> 1) & 63;
      if (type < 32) {
        headers.slice = true;
        headers.random_access = type >= 16 && type <= 21;  // BLA, IDR, CRA
        return type <= 9 || headers.random_access;
      }
      const size_t next = FindStartCode(bytes.data(), bytes.size(), payload, &prefix);
      if (type >= 32 && type <= 34) {
        if (next <= payload + 2 || next - start > 65536) return false;
        sets_[type - 32].assign(bytes.begin() + start, bytes.begin() + next);
        headers.end[type - 32] = next;
      }
      start = next;
    }
    return true;
  }
  bool started_ = false;
  std::array<std::vector<uint8_t>, 3> sets_;
};
}  // namespace crossdesk::android_host

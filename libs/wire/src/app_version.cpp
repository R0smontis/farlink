/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-28
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include <app_version.h>

#include <cstddef>
#include <limits>

namespace crossdesk {
namespace {

bool IsDigit(char value) { return value >= '0' && value <= '9'; }

}  // namespace

bool IsValidAppVersion(const std::string& version) {
  if (version.empty()) return false;
  const std::size_t start =
      version.front() == 'v' || version.front() == 'V' ? 1 : 0;
  std::size_t end = start;
  while (end < version.size() &&
         (IsDigit(version[end]) || version[end] == '.')) {
    ++end;
  }
  if (end == start || version[end - 1] == '.') return false;
  // A suffix must exist and start the metadata segment; "1.2.3-" is not a
  // usable display version.
  if (end < version.size() &&
      (end + 1 >= version.size() ||
       (version[end] != '-' && version[end] != '+'))) {
    return false;
  }
  std::size_t part_start = start;
  while (part_start < end) {
    std::size_t dot = version.find('.', part_start);
    if (dot == std::string::npos || dot > end) dot = end;
    if (dot == part_start) return false;
    long long number = 0;
    for (std::size_t index = part_start; index < dot; ++index) {
      if (!IsDigit(version[index])) return false;
      number = number * 10 + (version[index] - '0');
      if (number > std::numeric_limits<int>::max()) return false;
    }
    if (dot == end) break;
    part_start = dot + 1;
  }
  return true;
}

}  // namespace crossdesk

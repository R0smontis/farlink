#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

// Observations only. Raw mouse counts are not screen pixels and cannot be
// substituted for Farlink's in-process absolute pointer destinations.
struct ProbeSample {
  int64_t us;
  uintptr_t window;
  bool eligible, hidden, clipped;
  int x, y, cx, cy;
  int64_t travel;
};

struct ProbeEvidence {
  enum Flag { Confined = 1, Returned = 2, Repeated = 4, StationaryMotion = 8 };
  int update(ProbeSample s) {
    if (!s.eligible || !s.hidden || !s.window || s.window != last.window ||
        !last.eligible || !last.hidden || s.us - last.us > 100000 ||
        s.cx != last.cx || s.cy != last.cy) {
      away = false;
      returned = -1000000;
      anchor = s;
      motion = 0;
      last = s;
    }
    if (!s.eligible || !s.hidden || !s.window)
      return 0;
    const int distance = std::max(std::abs(s.x - s.cx), std::abs(s.y - s.cy));
    int flags = s.clipped ? Confined : 0;
    if (distance >= 24)
      away = true;
    if (distance <= 12 && away) {
      flags |= Returned;
      if (s.us - returned <= 500000)
        flags |= Repeated;
      returned = s.us;
      away = false;
    }
    if (std::abs(anchor.x - s.x) > 3 || std::abs(anchor.y - s.y) > 3 ||
        s.us - anchor.us > 250000) {
      anchor = s;
      motion = 0;
    }
    motion += s.travel;
    if (motion >= 24 && s.us - anchor.us >= 40000 && s.travel)
      flags |= StationaryMotion;
    last = s;
    return flags;
  }

private:
  ProbeSample last{}, anchor{};
  int64_t returned = -1000000, motion = 0;
  bool away = false;
};

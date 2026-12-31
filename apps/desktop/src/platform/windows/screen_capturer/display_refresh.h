// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace crossdesk {

inline int NormalizeNominalRefreshHz(int raw_hz) {
  if (raw_hz <= 1) return 0;
  // Windows reports 59 for 59.94Hz, 119 for 119.88Hz, 143 for 143.85Hz, 159 for 159.84Hz.
  for (int nominal : {60, 75, 100, 120, 144, 160, 165, 180, 240, 360}) {
    if (raw_hz == nominal - 1) return nominal;
  }
  return raw_hz;
}

// An omitted DM_DISPLAYFREQUENCY often selects the driver's first mode
// (30 Hz). Try only explicit rates advertised on the requested raster.
inline void RankSessionRates(std::vector<int>& rates, int requested) {
  const auto invalid = [requested](int hz) {
    return hz <= 1 || hz > 1000 || hz == requested;
  };
  rates.erase(std::remove_if(rates.begin(), rates.end(), invalid), rates.end());
  std::sort(rates.begin(), rates.end(), [requested](int a, int b) {
    const int da = std::abs(a - requested);
    const int db = std::abs(b - requested);
    return da == db ? a > b : da < db;
  });
  rates.erase(std::unique(rates.begin(), rates.end()), rates.end());
}

inline bool MatchesSessionRate(int actual, int requested) {
  return requested <= 1 ||
         NormalizeNominalRefreshHz(actual) == NormalizeNominalRefreshHz(requested);
}

}  // namespace crossdesk

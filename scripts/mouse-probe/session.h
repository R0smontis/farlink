#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

inline constexpr const char *kScenes[] = {"desktop",       "player",      "fps",
                                          "game",          "alt-release", "switch",
                                          "multi-monitor", "remote"};
inline constexpr int kSceneCount = int(std::size(kScenes));
// The scene buttons and their shortcuts use the same IDs.
enum Command { Mark = kSceneCount + 1, Pause, Stop };

// CSV timestamps use wall time since start. Only active time advances the
// sampling schedule and the optional time limit.
struct Timeline {
  int64_t pausedAt = -1, pausedUs = 0, next = 0, last = -1, samples = 0, missed = 0;
  bool paused() const { return pausedAt >= 0; }
  int64_t active(int64_t us) const { return (paused() ? pausedAt : us) - pausedUs; }
  void toggle(int64_t us) {
    if (paused()) {
      pausedUs += us - pausedAt;
      pausedAt = -1;
      last = -1;
    } else {
      pausedAt = us;
    }
  }
  struct Tick {
    int64_t interval, skipped;
  };
  Tick sample(int64_t activeUs, int hz) {
    const auto slot = activeUs * hz / 1000000;
    Tick tick{last < 0 ? 0 : activeUs - last, slot - samples - missed};
    missed += tick.skipped;
    next = ((slot + 1) * 1000000 + hz - 1) / hz;
    last = activeUs;
    ++samples;
    return tick;
  }
};

// Bounded memory even over multi-hour captures. Exact to 100 ms, then
// millisecond bins up to one minute. The maximum is always exact.
struct Intervals {
  std::vector<int64_t> bins = std::vector<int64_t>(160001);
  int64_t count = 0, maximum = 0;
  void add(int64_t us) {
    if (us <= 0)
      return;
    maximum = std::max(maximum, us);
    ++count;
    ++bins[us <= 100000 ? us : 100000 + std::min<int64_t>(60000, us / 1000)];
  }
  int64_t percentile(int pc) const {
    if (!count || pc == 100)
      return maximum;
    auto rank = (count - 1) * pc / 100;
    for (int i = 0; i < int(bins.size()); ++i) {
      rank -= bins[i];
      if (rank < 0)
        return i <= 100000 ? i : (i - 100000LL) * 1000;
    }
    return maximum;
  }
};

// The UI displays the strongest observation per 100 ms of active time.
// Markers have a separate bit so that transient evidence stays visible.
struct History {
  enum Level : uint8_t { Unknown, Visible, Hidden, Evidence, Marker = 8 };
  static constexpr int size = 200;
  static constexpr int64_t step = 100000;
  std::array<uint8_t, size> data{};
  int64_t end = -1;
  void put(int64_t activeUs, Level level) {
    const auto index = activeUs / step;
    end = std::max(end, index - size);
    while (end < index)
      data[++end % size] = 0;
    auto &v = data[end % size];
    if (level == Marker)
      v |= Marker;
    else
      v = uint8_t((v & Marker) | std::max<int>(v & ~Marker, level));
  }
  uint8_t at(int col) const { return data[(end + 1 + col) % size]; }
};

struct Progress {
  History history;
  int scene = 1;
  bool paused = false, saving = false, lowSpace = false;
  int64_t us = 0, activeUs = 0, samples = 0, valid = 0, hidden = 0, returns = 0,
          markers = 0, rawPackets = 0, missed = 0;
  unsigned long rawError = 0;
  double hz = 0;
};

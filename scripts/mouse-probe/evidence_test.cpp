#include "evidence.h"
#include "session.h"
#include <cassert>
void TestClock() {
  Timeline clock;
  assert(clock.sample(0, 250).skipped == 0);
  assert(clock.sample(4000, 250).interval == 4000);
  clock.toggle(5000);
  assert(clock.paused() && clock.active(5000000000LL) == 5000);
  clock.toggle(5000005000LL);
  assert(!clock.paused() && clock.active(5000008000LL) == 8000);
  auto first = clock.sample(clock.active(5000008000LL), 250);
  assert(first.skipped == 0 && first.interval == 0);
  auto late = clock.sample(24000, 250);
  assert(late.skipped == 3 && late.interval == 16000 && clock.missed == 3);
  assert(clock.next == 28000);

  // Non-integer periods must not accrue rounding errors over a long run.
  Timeline longRun;
  for (int i = 0; i < 2000000; ++i)
    assert(longRun.sample(longRun.next, 333).skipped == 0);
  assert(longRun.next > 6000000000LL && longRun.missed == 0);
  Intervals intervals;
  for (int value : {0, 4000, 8000, 4167, 8333, 100000000})
    intervals.add(value);
  assert(intervals.percentile(50) == 8000);
  assert(intervals.percentile(95) == 8333);
  assert(intervals.percentile(100) == 100000000);
}

void TestHistory() {
  History h;
  h.put(100, History::Hidden);
  h.put(101, History::Marker);
  h.put(102, History::Evidence);
  h.put(103, History::Visible);
  assert(h.at(199) == (History::Marker | History::Evidence));
  h.put(19900000, History::Visible);
  assert(h.at(0) == (History::Marker | History::Evidence));
  h.put(20000000, History::Hidden);
  assert(h.at(0) == 0 && h.at(199) == History::Hidden);
  h.put(90000000000LL, History::Visible);
  for (int i = 0; i < 199; ++i)
    assert(h.at(i) == History::Unknown);
  assert(h.at(199) == History::Visible);
}

int main() {
  TestClock();
  TestHistory();
  ProbeEvidence e;
  ProbeSample s{0, 42, true, true, false, 50, 50, 50, 50, 0};
  for (int i = 0; i < 1000; ++i) {
    s.us += 8000;
    assert(!e.update(s));
  }
  s.travel = 6;
  for (int i = 0; i < 8; ++i) {
    s.us += 8000;
    e.update(s);
  }
  assert(e.update(s) & ProbeEvidence::StationaryMotion);
  s.travel = 0;
  for (int i = 0; i < 2; ++i) {
    s.x = 90;
    s.us += 5000;
    assert(e.update(s) == 0);
    s.x = 50;
    s.us += 5000;
    assert(e.update(s) == (i ? 6 : 2));
  }
  s.clipped = true;
  assert(e.update(s) == 1);
  s.eligible = false;
  assert(!e.update(s));
  s.eligible = true;
  s.hidden = false;
  assert(!e.update(s));
  s.hidden = true;
  s.x = 80;
  e.update(s);
  s.x = 50;
  s.window++;
  assert(e.update(s) == 1);
}

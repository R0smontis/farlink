#include "evidence.h"
#include <cassert>
int main() {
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

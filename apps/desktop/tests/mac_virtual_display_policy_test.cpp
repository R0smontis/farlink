/*
 * Deterministic unit test for mac_virtual_display_policy.h.
 *
 * Pure C++ — no CoreGraphics, no Objective-C, no I/O. Exercises:
 *   1. Dimension clamping to the supported envelope.
 *   2. Even-dimension alignment.
 *   3. HiDPI logical-vs-backing constraints.
 *   4. Refresh rate snapping.
 *   5. Lifecycle state machine transitions.
 *
 * Compile & run standalone:
 *   clang++ -std=c++17 -Wall -Wextra -Werror \
 *     -I apps/desktop/src/platform/macos/virtual_display \
 *     -o /tmp/mac_vd_policy_test \
 *     apps/desktop/tests/mac_virtual_display_policy_test.cpp && \
 *     /tmp/mac_vd_policy_test
 *
 * Exit 0 on success, non-zero on first failure count (printed).
 */

#include <cstdio>
#include <cstdlib>
#include <optional>
#include <set>
#include <tuple>

#include "../src/common/display_info.h"
#include "mac_session_displays.h"

#include "mac_virtual_display_policy.h"
#include "mac_headless_display_options.h"

using crossdesk::mac_virtual_display_policy::AlignEvenDown;
using crossdesk::mac_virtual_display_policy::ClampResult;
using crossdesk::mac_virtual_display_policy::ClampSpec;
using crossdesk::mac_virtual_display_policy::kDefaultRefreshRate;
using crossdesk::mac_virtual_display_policy::kMaxHeight;
using crossdesk::mac_virtual_display_policy::kMaxWidth;
using crossdesk::mac_virtual_display_policy::kMinHeight;
using crossdesk::mac_virtual_display_policy::kMinWidth;
using crossdesk::mac_virtual_display_policy::LifecycleAction;
using crossdesk::mac_virtual_display_policy::LifecycleEvent;
using crossdesk::mac_virtual_display_policy::LifecycleInput;
using crossdesk::mac_virtual_display_policy::LifecycleOutput;
using crossdesk::mac_virtual_display_policy::LifecycleState;
using crossdesk::mac_virtual_display_policy::SpecForControllerViewport;
using crossdesk::mac_virtual_display_policy::Step;

namespace {

int failures = 0;

void ExpectEq(const char* what, long long got, long long want, int line) {
  if (got != want) {
    std::fprintf(stderr, "FAIL line %d: %s — got %lld, want %lld\n", line,
                 what, got, want);
    ++failures;
  }
}
void ExpectTrue(const char* what, bool cond, int line) {
  if (!cond) {
    std::fprintf(stderr, "FAIL line %d: %s — expected true\n", line, what);
    ++failures;
  }
}
void ExpectFalse(const char* what, bool cond, int line) {
  if (cond) {
    std::fprintf(stderr, "FAIL line %d: %s — expected false\n", line, what);
    ++failures;
  }
}
void ExpectNear(const char* what, double got, double want, double tol,
                int line) {
  const double diff = got > want ? got - want : want - got;
  if (diff > tol) {
    std::fprintf(stderr, "FAIL line %d: %s — got %.4f, want %.4f\n", line,
                 what, got, want);
    ++failures;
  }
}

#define EXPECT_EQ(g, w) ExpectEq(#g, static_cast<long long>(g), \
                                 static_cast<long long>(w), __LINE__)
#define EXPECT_TRUE(c) ExpectTrue(#c, c, __LINE__)
#define EXPECT_FALSE(c) ExpectFalse(#c, c, __LINE__)
#define EXPECT_NEAR(g, w, t) ExpectNear(#g, g, w, t, __LINE__)

// ── AlignEvenDown ────────────────────────────────────────────────────────
void TestAlignEvenDown() {
  EXPECT_EQ(AlignEvenDown(1920), 1920);
  EXPECT_EQ(AlignEvenDown(1921), 1920);
  EXPECT_EQ(AlignEvenDown(1), 0);
  EXPECT_EQ(AlignEvenDown(0), 0);
  EXPECT_EQ(AlignEvenDown(2559), 2558);
}

// ── ClampSpec — basic envelope ──────────────────────────────────────────
void TestClampSpecEnvelop() {
  // Pass-through: 1920x1080@60 non-HiDPI is the canonical case.
  {
    const auto r = ClampSpec(1920, 1080, 60.0, false);
    EXPECT_EQ(r.width, 1920);
    EXPECT_EQ(r.height, 1080);
    EXPECT_NEAR(r.refresh_rate, 60.0, 1e-6);
    EXPECT_FALSE(r.adjusted);
  }
  // Under minimum: clamped up.
  {
    const auto r = ClampSpec(320, 200, 60.0, false);
    EXPECT_EQ(r.width, kMinWidth);
    EXPECT_EQ(r.height, kMinHeight);
    EXPECT_TRUE(r.adjusted);
  }
  // Over maximum non-HiDPI: clamped down.
  {
    const auto r = ClampSpec(9999, 9999, 60.0, false);
    EXPECT_EQ(r.width, kMaxWidth);
    EXPECT_EQ(r.height, kMaxHeight);
    EXPECT_TRUE(r.adjusted);
  }
  // Zero width/height: fallback to min.
  {
    const auto r = ClampSpec(0, 0, 60.0, false);
    EXPECT_EQ(r.width, kMinWidth);
    EXPECT_EQ(r.height, kMinHeight);
    EXPECT_TRUE(r.adjusted);
  }
}

// ── ClampSpec — even alignment ──────────────────────────────────────────
void TestClampSpecEvenAlignment() {
  // Odd input is rounded down to even.
  const auto r = ClampSpec(1921, 1081, 60.0, false);
  EXPECT_EQ(r.width, 1920);
  EXPECT_EQ(r.height, 1080);
  EXPECT_TRUE(r.adjusted);
}

// ── ClampSpec — HiDPI halves the maximum logical size ───────────────────
void TestClampSpecHiDpi() {
  // Under HiDPI, a 5120x2880 logical request must clamp to half-envelope
  // because the backing store would be 10240x5760 otherwise.
  const auto r = ClampSpec(5120, 2880, 60.0, true);
  EXPECT_EQ(r.width, kMaxWidth / 2);
  EXPECT_EQ(r.height, kMaxHeight / 2);
  EXPECT_TRUE(r.hi_dpi);
  EXPECT_TRUE(r.adjusted);

  // Reasonable HiDPI request passes through unmodified.
  const auto ok = ClampSpec(1920, 1080, 60.0, true);
  EXPECT_EQ(ok.width, 1920);
  EXPECT_EQ(ok.height, 1080);
  EXPECT_TRUE(ok.hi_dpi);
  EXPECT_FALSE(ok.adjusted);
}

// ── ClampSpec — refresh rate snapping ───────────────────────────────────
void TestClampSpecRefreshSnap() {
  // 60 stays 60.
  EXPECT_NEAR(ClampSpec(1920, 1080, 60.0, false).refresh_rate, 60.0, 1e-6);
  // 59.94 snaps to 60.
  EXPECT_NEAR(ClampSpec(1920, 1080, 59.94, false).refresh_rate, 60.0, 1e-6);
  // 30 stays 30.
  EXPECT_NEAR(ClampSpec(1920, 1080, 30.0, false).refresh_rate, 30.0, 1e-6);
  // 144 snaps to nearest in {30, 60, 120} = 120.
  EXPECT_NEAR(ClampSpec(1920, 1080, 144.0, false).refresh_rate, 120.0, 1e-6);
  // 90 is equidistant between 60 and 120 — either is acceptable, but must
  // be one of them (not 90).
  const double v = ClampSpec(1920, 1080, 90.0, false).refresh_rate;
  EXPECT_TRUE(v == 60.0 || v == 120.0);
}

// ── SpecForControllerViewport ───────────────────────────────────────────
void TestSpecForControllerViewport() {
  // Controller at 2560x1440, no HiDPI preference.
  const auto r = SpecForControllerViewport(2560, 1440, 60.0, false);
  EXPECT_EQ(r.width, 2560);
  EXPECT_EQ(r.height, 1440);
  EXPECT_FALSE(r.hi_dpi);
  EXPECT_FALSE(r.adjusted);

  // Controller at 3000x2000 with HiDPI preference — must fit in half
  // envelope (2560x1440 logical) because backing would be 6000x4000.
  const auto hi = SpecForControllerViewport(3000, 2000, 60.0, true);
  EXPECT_TRUE(hi.hi_dpi);
  EXPECT_EQ(hi.width, kMaxWidth / 2);
  EXPECT_EQ(hi.height, kMaxHeight / 2);
}

void TestHostLogicalMode() {
  using crossdesk::mac_virtual_display_policy::ParseLogicalMode;
  uint32_t w = 0, h = 0;
  EXPECT_TRUE(ParseLogicalMode("800x600", w, h));
  EXPECT_EQ(w, 800);
  EXPECT_EQ(h, 600);
  EXPECT_TRUE(ParseLogicalMode("5120x2880", w, h));
  EXPECT_EQ(w, 5120);
  EXPECT_EQ(h, 2880);
  EXPECT_TRUE(ParseLogicalMode("2560x1440", w, h));
  EXPECT_EQ(w, 2560);
  EXPECT_EQ(h, 1440);
  for (const char* invalid : {"", "2560", "x1080", "1920x", "0x0",
                              "799x600", "800x598", "5122x2880", "5120x2882",
                              "1921x1080", "1920x1081", " 1920x1080",
                              "1920x1080@60", "-1920x1080", "1920xx1080",
                              "999999999999999999x1080"}) {
    EXPECT_FALSE(ParseLogicalMode(invalid, w, h));
    EXPECT_EQ(w, 2560);
    EXPECT_EQ(h, 1440);
  }
}

void TestLocalHeadlessOptIn() {
  using crossdesk::MacHeadlessDisplayOptions;
  const auto saved = MacHeadlessDisplayOptions::Parse(nullptr, "2560x1440");
  EXPECT_FALSE(saved.Enabled(false));
  EXPECT_TRUE(saved.Enabled(true));
  EXPECT_EQ(saved.spec.width, 2560);
  EXPECT_FALSE(MacHeadlessDisplayOptions::Parse("off", nullptr).Enabled(true));
  EXPECT_FALSE(MacHeadlessDisplayOptions::Parse("0", nullptr).Enabled(true));
  EXPECT_TRUE(MacHeadlessDisplayOptions::Parse("1", nullptr).Enabled(false));
  EXPECT_FALSE(MacHeadlessDisplayOptions::Parse("1", "800x599").Enabled(true));
}

void TestHostAcquisitionOnSuccessiveStarts() {
  using crossdesk::mac_virtual_display_policy::ShouldAcquireOnCaptureStart;
  int probe_count = 0;
  std::optional<uint32_t> displays = 1;
  auto probe = [&] { ++probe_count; return displays; };
  EXPECT_FALSE(ShouldAcquireOnCaptureStart(false, false, probe));
  EXPECT_EQ(probe_count, 0);
  EXPECT_FALSE(ShouldAcquireOnCaptureStart(true, false, probe)); // headful
  displays.reset(); // WindowServer query failed; do not create.
  EXPECT_FALSE(ShouldAcquireOnCaptureStart(true, false, probe));
  displays = 0; // Next capture starts after the monitor was unplugged.
  EXPECT_TRUE(ShouldAcquireOnCaptureStart(true, false, probe));
  EXPECT_EQ(probe_count, 3);
  // Failed acquisition can retry, but successful ownership survives Stop.
  EXPECT_TRUE(ShouldAcquireOnCaptureStart(true, false, probe));
  EXPECT_FALSE(ShouldAcquireOnCaptureStart(true, true, probe));
  EXPECT_EQ(probe_count, 4);
}

namespace policy = crossdesk::mac_virtual_display_policy;

void TestSessionModes() {
  const auto defaults = policy::SessionModes({});
  EXPECT_EQ(defaults.size(), 9);
  EXPECT_EQ(defaults.front().width, 1920);
  EXPECT_EQ(defaults.front().height, 1080);
  EXPECT_EQ(defaults.front().refresh_rate, 60);
  for (auto preferred : defaults) {
    const auto modes = policy::SessionModes(preferred);
    EXPECT_TRUE(modes.front() == preferred);
    std::set<std::tuple<uint32_t, uint32_t, double>> unique;
    for (auto mode : modes) {
      EXPECT_TRUE(policy::ValidSessionMode(mode));
      EXPECT_TRUE(unique.emplace(mode.width, mode.height, mode.refresh_rate).second);
    }
    for (double hz : {30., 60., 120.}) {
      EXPECT_EQ(unique.count({1920, 1080, hz}), 1);
      EXPECT_EQ(unique.count({2560, 1440, hz}), 1);
      EXPECT_EQ(unique.count({3840, 2160, hz}), 1);
    }
  }
  for (const auto panel : {policy::SessionMode{3200, 1440, 120},
                           policy::SessionMode{3200, 2136, 60}}) {
    const auto mobile = policy::SessionModes(panel);
    EXPECT_TRUE(!mobile.empty() && mobile.front() == panel);
    EXPECT_EQ(mobile.size(), defaults.size() + 3);
    for (const double hz : policy::kSupportedRefreshRates) {
      const policy::SessionMode rate{panel.width, panel.height, hz};
      EXPECT_EQ(std::count(mobile.begin(), mobile.end(), rate), 1);
    }
  }
  const auto tablet = policy::SessionPointModes({3200, 2136, 120}, true);
  EXPECT_TRUE((tablet.front() == policy::SessionMode{1600, 1068, 120}));
  for (const double hz : policy::kSupportedRefreshRates) {
    for (const auto size : {policy::SessionMode{3200, 2136, hz},
                            policy::SessionMode{1280, 854, hz},
                            policy::SessionMode{1400, 935, hz},
                            policy::SessionMode{1600, 1068, hz},
                            policy::SessionMode{1800, 1202, hz},
                            policy::SessionMode{2000, 1335, hz}}) {
      EXPECT_EQ(std::count(tablet.begin(), tablet.end(), size), 1);
    }
  }
  EXPECT_TRUE((policy::SessionPointModes({3030, 1440, 60}, true).front() ==
               policy::SessionMode{1515, 720, 60}));
  EXPECT_TRUE((policy::SessionPointModes({1920, 1080, 60}, false) == defaults));
  EXPECT_TRUE(policy::SessionPointModes({2556, 1179, 120}, true).empty());
  EXPECT_TRUE(policy::SessionPointModes({0, 0, 75}, true).empty());
  EXPECT_FALSE(policy::PreferSessionHiDpi({1920, 1080, 60}));
  EXPECT_TRUE(policy::SessionModes({2556, 1179, 120}).empty());
  EXPECT_TRUE(policy::SessionModes({1920, 1080, 75}).empty());
  EXPECT_TRUE(policy::SessionModes({3840, 1080, 60}).empty());
  EXPECT_TRUE(policy::SessionModes({0, 0, 0}).empty());
}

struct FakeDisplay {
  inline static uint32_t next_id = 100;
  uint32_t id = 0;
  bool toggle_ok = true;
  bool online = false;
  bool hi_dpi = false;
  uint32_t width = 0, height = 0;
  std::string name;

  bool active() const { return id != 0; }
  uint32_t display_id() const { return id; }
  bool Create(const crossdesk::MacVirtualDisplaySpec& spec, std::string*) {
    EXPECT_FALSE(active());
    EXPECT_TRUE(spec.session_modes);
    hi_dpi = spec.hi_dpi;
    width = spec.width;
    height = spec.height;
    name = spec.name;
    id = next_id++;
    online = true;
    return true;
  }
  bool SetSessionOutputEnabled(bool enabled) {
    EXPECT_TRUE(active());
    if (!toggle_ok) return false;
    online = enabled;
    return true;
  }
  void Destroy() {
    id = 0;
    online = false;
  }
};

void TestSessionLeases() {
  using Pool = crossdesk::MacSessionDisplays<FakeDisplay>;
  Pool pool;
  std::string error;
  auto create = [&](policy::SessionMode mode = {}, size_t capacity = 4) {
    return pool.Create(mode, capacity, [&](uint32_t id) {
      return !pool.Find(id)->display.online;
    }, error);
  };
  EXPECT_FALSE(pool.OwnsAny());
  EXPECT_EQ(create({}, 0), 0);
  EXPECT_EQ(create({1920, 1080, 90}), 0);
  {
    Pool retained;
    const auto offline = [](uint32_t) { return true; };
    const auto tablet = retained.Create({3200, 2136, 120}, 4, offline, error);
    EXPECT_TRUE(tablet != 0);
    for (const auto rate : {60.0, 120.0}) {
      EXPECT_TRUE(retained.Release(tablet, true));
      EXPECT_TRUE(retained.ConfirmOffline(tablet));
      EXPECT_EQ(retained.Create({3200, 2136, rate}, 4, offline, error), tablet);
      EXPECT_EQ(retained.Find(tablet)->requested.refresh_rate, rate);
    }
  }
  const auto a = create();
  EXPECT_EQ(create({}, 1), 0);
  const auto b = create({2560, 1440, 120});
  const auto c = create({3840, 2160, 30});
  const auto d = create();
  EXPECT_FALSE(pool.Find(a)->display.hi_dpi);
  EXPECT_TRUE(pool.Find(b)->display.hi_dpi);
  EXPECT_EQ(pool.Find(b)->display.width, 1280);
  EXPECT_EQ(pool.Find(b)->display.height, 720);
  EXPECT_TRUE(pool.Find(c)->display.hi_dpi);
  std::set<std::string> names;
  for (auto id : {a, b, c, d}) {
    EXPECT_TRUE(id && pool.Find(id));
    EXPECT_TRUE(names.insert(pool.Find(id)->display.name).second);
  }
  EXPECT_EQ(create(), 0);
  EXPECT_FALSE(pool.Release(0, true));
  EXPECT_FALSE(pool.Release(42, false));
  auto* target = pool.Find(b);
  target->bound = true;
  target->display.toggle_ok = false;
  EXPECT_FALSE(pool.Release(b, true));
  EXPECT_FALSE(pool.ConfirmOffline(b));
  EXPECT_TRUE(target->bound && !target->parked);
  target->display.toggle_ok = true;
  EXPECT_TRUE(pool.Release(b, true));
  EXPECT_TRUE(target->parked && !target->bound);
  EXPECT_TRUE(pool.Find(c)->display.online);
  EXPECT_EQ(create(), 0);  // Old owner has not observed offline yet.
  EXPECT_TRUE(pool.ConfirmOffline(b));
  target->display.online = true;
  EXPECT_EQ(create(), 0);  // Never resume a still-online ID.
  target->display.online = false;
  target->display.toggle_ok = false;
  EXPECT_EQ(create(), 0);
  EXPECT_TRUE(target->parked);
  target->display.toggle_ok = true;
  EXPECT_EQ(create({2560, 1440, 120}), b);
  EXPECT_TRUE(target->display.online && !target->parked);
  EXPECT_TRUE(pool.Release(a, true));
  pool.ConfirmOffline(a);
  int released = 0;
  pool.ReleaseAll([&](uint32_t id) {
    ++released;
    EXPECT_TRUE(pool.Release(id, true));
    pool.ConfirmOffline(id);
  });
  EXPECT_EQ(released, 3);
  EXPECT_EQ(create({3840, 2160, 30}), c);
  EXPECT_TRUE(pool.OwnsAny());
}

void TestReliableTeardown() {
  crossdesk::MacSessionDisplays<FakeDisplay> pool;
  std::string error;
  auto create = [&] { return pool.Create({}, 2, [](uint32_t) { return false; }, error); };
  const auto a = create(), b = create();
  pool.Find(a)->display.toggle_ok = false;
  EXPECT_TRUE(pool.Release(a, false));  // No private toggle on older systems.
  EXPECT_FALSE(pool.Find(a));
  EXPECT_FALSE(pool.Release(a, false));
  EXPECT_TRUE(pool.Find(b)->display.online);
  const auto c = create();
  EXPECT_TRUE(c && c != a && c != b);
  pool.ReleaseAll([&](uint32_t id) { EXPECT_TRUE(pool.Release(id, false)); });
  EXPECT_FALSE(pool.OwnsAny());
}

void TestSessionStreamSlots() {
  using crossdesk::DisplayInfo;
  std::map<int, uint32_t> ids{{0, 11}, {1, 12}};
  std::vector<DisplayInfo> list;
  auto make_info = [](uint32_t id) {
    return DisplayInfo(reinterpret_cast<void*>(uintptr_t(id)), "display", false,
                       0, 0, 1920, 1080);
  };
  for (const auto& item : ids) list.push_back(make_info(item.second));
  auto bind = [&](uint32_t id) {
    const int slot = policy::SessionStreamSlot(ids, 2, 32, id);
    if (slot >= 0) {
      ids[slot] = id;
      if (slot == int(list.size())) list.push_back(make_info(id));
      else list.at(slot) = make_info(id);
    }
    return slot;
  };
  auto release = [&](uint32_t id, int current) {
    return policy::RemoveSessionStream(ids, list, 2, current, id);
  };
  EXPECT_EQ(bind(0), -1);
  EXPECT_EQ(bind(12), -1);
  EXPECT_EQ(bind(101), 2);
  EXPECT_EQ(policy::SessionStreamSlot(ids, 2, 3, 102), -1);
  EXPECT_EQ(bind(102), 3);
  EXPECT_EQ(bind(103), 4);
  EXPECT_EQ(bind(104), 5);
  EXPECT_EQ(bind(105), -1);
  EXPECT_EQ(release(11, 0).slot, -1);
  EXPECT_FALSE(release(102, 5).reset_selection);
  EXPECT_EQ(ids.count(3), 0);
  EXPECT_FALSE(list.at(3).handle);
  EXPECT_EQ(list.at(3).width, 0);
  EXPECT_EQ(ids.at(5), 104);
  EXPECT_EQ(bind(104), 5);  // Rebinding must not consume the hole.
  EXPECT_EQ(bind(105), 3);
  EXPECT_EQ(list.size(), 6);
  EXPECT_TRUE(release(103, 4).reset_selection);
  EXPECT_EQ(release(103, 0).slot, -1);
  EXPECT_FALSE(release(104, 0).reset_selection);
  EXPECT_EQ(list.size(), 4);  // Retire the trailing hole as well.
  EXPECT_EQ(bind(103), 4);
  EXPECT_TRUE(release(101, 2).reset_selection);
  release(105, 0);
  release(103, 0);
  EXPECT_EQ(list.size(), 2);
  EXPECT_EQ(ids.at(0), 11);
  EXPECT_EQ(ids.at(1), 12);
}

// ── Lifecycle state machine ─────────────────────────────────────────────
LifecycleInput MakeInput(LifecycleState state, LifecycleEvent event,
                         uint32_t active_sessions, uint32_t physical_displays,
                         bool explicit_request) {
  LifecycleInput in;
  in.state = state;
  in.event = event;
  in.active_sessions = active_sessions;
  in.physical_displays = physical_displays;
  in.explicit_request = explicit_request;
  return in;
}

void TestLifecycleHeadlessAutoCreate() {
  // Headless (0 physical displays) + capture starts -> create.
  const auto out = Step(MakeInput(LifecycleState::kIdle,
                                  LifecycleEvent::kSessionCaptureStarted,
                                  1, 0, false));
  EXPECT_EQ(static_cast<int>(out.next_state),
            static_cast<int>(LifecycleState::kActive));
  EXPECT_EQ(static_cast<int>(out.action),
            static_cast<int>(LifecycleAction::kCreate));
}

void TestLifecycleNoCreateWhenPhysicalPresent() {
  // 1 physical display + capture starts + no explicit request -> no create.
  const auto out = Step(MakeInput(LifecycleState::kIdle,
                                  LifecycleEvent::kSessionCaptureStarted,
                                  1, 1, false));
  EXPECT_EQ(static_cast<int>(out.next_state),
            static_cast<int>(LifecycleState::kIdle));
  EXPECT_EQ(static_cast<int>(out.action),
            static_cast<int>(LifecycleAction::kNone));
}

void TestLifecycleExplicitRequestOverridesPhysical() {
  // 1 physical display + capture starts + explicit request -> create.
  const auto out = Step(MakeInput(LifecycleState::kIdle,
                                  LifecycleEvent::kSessionCaptureStarted,
                                  1, 1, true));
  EXPECT_EQ(static_cast<int>(out.next_state),
            static_cast<int>(LifecycleState::kActive));
  EXPECT_EQ(static_cast<int>(out.action),
            static_cast<int>(LifecycleAction::kCreate));
}

void TestLifecycleDestroyOnLastSessionStop() {
  // Active + last session stops -> destroy.
  const auto out = Step(MakeInput(LifecycleState::kActive,
                                  LifecycleEvent::kSessionCaptureStopped,
                                  0, 0, false));
  EXPECT_EQ(static_cast<int>(out.next_state),
            static_cast<int>(LifecycleState::kIdle));
  EXPECT_EQ(static_cast<int>(out.action),
            static_cast<int>(LifecycleAction::kDestroy));
}

void TestLifecycleNoDestroyWhileSessionsRemain() {
  // Active + one session stops but others remain -> no destroy.
  const auto out = Step(MakeInput(LifecycleState::kActive,
                                  LifecycleEvent::kSessionCaptureStopped,
                                  1, 0, false));
  EXPECT_EQ(static_cast<int>(out.next_state),
            static_cast<int>(LifecycleState::kActive));
  EXPECT_EQ(static_cast<int>(out.action),
            static_cast<int>(LifecycleAction::kNone));
}

void TestLifecycleProcessExitingAlwaysDestroys() {
  // Active + process exit -> destroy regardless of session count.
  const auto out = Step(MakeInput(LifecycleState::kActive,
                                  LifecycleEvent::kProcessExiting,
                                  5, 1, false));
  EXPECT_EQ(static_cast<int>(out.next_state),
            static_cast<int>(LifecycleState::kIdle));
  EXPECT_EQ(static_cast<int>(out.action),
            static_cast<int>(LifecycleAction::kDestroy));
}

void TestLifecycleProcessExitingNoopWhenIdle() {
  // Idle + process exit -> nothing to do.
  const auto out = Step(MakeInput(LifecycleState::kIdle,
                                  LifecycleEvent::kProcessExiting,
                                  0, 0, false));
  EXPECT_EQ(static_cast<int>(out.next_state),
            static_cast<int>(LifecycleState::kIdle));
  EXPECT_EQ(static_cast<int>(out.action),
            static_cast<int>(LifecycleAction::kNone));
}

void TestLifecycleNoDoubleCreate() {
  // Already active + another capture starts -> no re-create.
  const auto out = Step(MakeInput(LifecycleState::kActive,
                                  LifecycleEvent::kSessionCaptureStarted,
                                  2, 0, false));
  EXPECT_EQ(static_cast<int>(out.next_state),
            static_cast<int>(LifecycleState::kActive));
  EXPECT_EQ(static_cast<int>(out.action),
            static_cast<int>(LifecycleAction::kNone));
}

}  // namespace

int main() {
  using crossdesk::mac_virtual_display_policy::SessionOutputSupported;
  static_assert(SessionOutputSupported("", true, false, true));
  static_assert(SessionOutputSupported("", true, true, false));
  static_assert(!SessionOutputSupported("", true, false, false));
  static_assert(!SessionOutputSupported("0", true, true, true));
  static_assert(!SessionOutputSupported("1", false, true, true));
  TestSessionModes();
  TestSessionLeases();
  TestReliableTeardown();
  TestSessionStreamSlots();
  TestAlignEvenDown();
  TestClampSpecEnvelop();
  TestClampSpecEvenAlignment();
  TestClampSpecHiDpi();
  TestClampSpecRefreshSnap();
  TestSpecForControllerViewport();
  TestHostLogicalMode();
  TestLocalHeadlessOptIn();
  TestHostAcquisitionOnSuccessiveStarts();
  TestLifecycleHeadlessAutoCreate();
  TestLifecycleNoCreateWhenPhysicalPresent();
  TestLifecycleExplicitRequestOverridesPhysical();
  TestLifecycleDestroyOnLastSessionStop();
  TestLifecycleNoDestroyWhileSessionsRemain();
  TestLifecycleProcessExitingAlwaysDestroys();
  TestLifecycleProcessExitingNoopWhenIdle();
  TestLifecycleNoDoubleCreate();

  if (failures == 0) {
    std::printf("mac_virtual_display_policy_test: PASS\n");
    return 0;
  }
  std::fprintf(stderr, "mac_virtual_display_policy_test: %d failure(s)\n",
               failures);
  return failures > 0 ? 1 : 0;
}

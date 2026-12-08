#include "gui/runtime/device_presence_cache.h"

#include <chrono>
#include <optional>
#include <iostream>
#include <string_view>
namespace {

using crossdesk::DevicePresenceCache;
using Clock = DevicePresenceCache::Clock;

int failures = 0;

void Expect(bool condition, std::string_view message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
  }
}

}  // namespace

int main() {
  DevicePresenceCache cache;
  const auto now = Clock::now();

  cache.SetSignalConnected(true);
  cache.SetOnline("alpha", true, now);
  Expect(!cache.GetOnline("alpha", now).has_value(),
         "presence before a complete snapshot must stay unknown");

  const auto first = cache.BeginSnapshot();
  cache.SetSnapshotOnline(first, "alpha", true, now);
  Expect(!cache.GetOnline("alpha", now).has_value(),
         "an incomplete snapshot must stay unknown");
  Expect(cache.EndSnapshot(first), "the active snapshot can be committed");
  Expect(cache.GetOnline("alpha", now) == std::optional<bool>(true),
         "a completed snapshot must expose its device state");

  Expect(cache.PrepareForSnapshot(now),
         "the next snapshot request can be started");
  Expect(!cache.PrepareForSnapshot(now + std::chrono::seconds(4)),
         "an in-flight snapshot cannot be overlapped before timeout");
  Expect(cache.PrepareForSnapshot(
             now + DevicePresenceCache::kSnapshotRequestTimeout),
         "a timed-out snapshot request must not wedge future refreshes");
  Expect(!cache.SetDeltaOnline("beta", true, now),
         "a delta while a fresh snapshot is pending must be ignored");
  const auto second = cache.BeginResponseSnapshot();
  Expect(second != 0, "a prepared response starts a current snapshot");
  cache.SetSnapshotOnline(second, "beta", false, now);
  Expect(cache.EndSnapshot(second), "the second snapshot can be committed");
  Expect(!cache.GetOnline("alpha", now).has_value(),
         "a new snapshot must remove devices omitted by the server");
  Expect(cache.GetOnline("beta", now) == std::optional<bool>(false),
         "the new snapshot must expose its own device state");
  Expect(cache.PrepareForSnapshot(now),
         "a snapshot can be requested after response commit");
  cache.CancelSnapshotRequest();

  cache.SetSignalConnected(false);
  Expect(!cache.GetOnline("beta", now).has_value(),
         "disconnect must clear cloud presence");
  cache.SetSignalConnected(true);
  Expect(!cache.GetOnline("beta", now).has_value(),
         "reconnect must wait for a fresh snapshot");
  Expect(cache.PrepareForSnapshot(), "a snapshot request can start after reconnect");
  const auto reconnect_snapshot = cache.BeginResponseSnapshot();
  Expect(reconnect_snapshot != 0,
         "a prepared snapshot is accepted on the new signal session");

  cache.Clear();
  const auto third = cache.BeginSnapshot();
  cache.SetSnapshotOnline(third, "gamma", true, now);
  cache.EndSnapshot(third);
  Expect(!cache.GetOnline("gamma", now + DevicePresenceCache::kMaxAge)
              .has_value(),
         "expired cloud presence must become unknown");
  Expect(!cache.GetOnline("gamma", now + DevicePresenceCache::kMaxAge +
                                     std::chrono::seconds(1))
              .has_value(),
         "expired entries are removed rather than retained as offline");

  cache.Clear();
  Expect(!cache.GetOnline("gamma", now).has_value(),
         "Clear must invalidate the current snapshot");

  if (failures == 0) {
    std::cout << "device_presence_cache_test: all checks passed\n";
    return 0;
  }
  return 1;
}

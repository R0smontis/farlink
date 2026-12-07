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

  cache.BeginSnapshot();
  cache.SetOnline("alpha", true, now);
  cache.EndSnapshot();
  Expect(cache.GetOnline("alpha", now) == std::optional<bool>(true),
         "a completed snapshot must expose its device state");

  cache.BeginSnapshot();
  cache.SetOnline("beta", false, now);
  Expect(!cache.GetOnline("beta", now).has_value(),
         "a delta-like entry before snapshot completion must stay hidden");
  cache.EndSnapshot();
  Expect(!cache.GetOnline("alpha", now).has_value(),
         "a new snapshot must remove devices omitted by the server");
  Expect(cache.GetOnline("beta", now) == std::optional<bool>(false),
         "the new snapshot must expose its own device state");

  cache.SetSignalConnected(false);
  Expect(!cache.GetOnline("beta", now).has_value(),
         "disconnect must clear cloud presence");
  cache.SetSignalConnected(true);
  Expect(!cache.GetOnline("beta", now).has_value(),
         "reconnect must wait for a fresh snapshot");

  cache.BeginSnapshot();
  cache.SetOnline("gamma", true, now);
  cache.EndSnapshot();
  Expect(!cache.GetOnline("gamma", now + DevicePresenceCache::kMaxAge)
              .has_value(),
         "expired cloud presence must become unknown");

  cache.Clear();
  Expect(!cache.GetOnline("gamma", now).has_value(),
         "Clear must invalidate the current snapshot");

  if (failures == 0) {
    std::cout << "device_presence_cache_test: all checks passed\n";
    return 0;
  }
  return 1;
}

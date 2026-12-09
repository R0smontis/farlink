#ifndef FARLINK_CORE_PRIVACY_REPORT_SNAPSHOT_H_
#define FARLINK_CORE_PRIVACY_REPORT_SNAPSHOT_H_

#include <cstdint>

#include <nlohmann/json.hpp>
#include <remote_action.h>

namespace crossdesk::core_snapshot {

// The existing native publisher repeats an unchanged privacy report every
// second. This is only a coarse UI receipt budget, not a transport SLA or
// a test of native privacy cover health.
inline constexpr uint64_t kPrivacyReportRecentWindowMs = 5000;

inline const char* PrivacyReportStateName(PrivacyState state) {
  switch (state) {
    case PrivacyState::unsupported: return "unsupported";
    case PrivacyState::off: return "off";
    case PrivacyState::starting: return "starting";
    case PrivacyState::on: return "on";
    case PrivacyState::stopping: return "stopping";
    case PrivacyState::failed: return "failed";
  }
  return "unknown";
}

struct PrivacyReportSnapshot {
  const char* freshness = "absent";
  const char* last_state = nullptr;
};

// Copy a coherent phase and receipt under the existing session lock; this
// classification is independent of all command and capability checks.
inline PrivacyReportSnapshot ProjectPrivacyReport(bool has_report,
                                                  PrivacyState last_state,
                                                  uint64_t last_tick,
                                                  uint64_t now) {
  if (!has_report || now < last_tick) return {};
  return {now - last_tick <= kPrivacyReportRecentWindowMs ? "recent" : "stale",
          PrivacyReportStateName(last_state)};
}

// An additive ABI 2 observation, serialized after the session lock is released.
inline void AppendPrivacyReport(nlohmann::json& row,
                                const PrivacyReportSnapshot& report) {
  auto& field = row["privacy_report"];
  field = {{"freshness", report.freshness}};
  if (report.last_state) field["last_state"] = report.last_state;
}

}  // namespace crossdesk::core_snapshot

#endif  // FARLINK_CORE_PRIVACY_REPORT_SNAPSHOT_H_

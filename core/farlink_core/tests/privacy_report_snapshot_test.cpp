#include "privacy_report_snapshot.h"

#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <utility>

namespace {
using crossdesk::PrivacyState;
using crossdesk::core_snapshot::AppendPrivacyReport;
using crossdesk::core_snapshot::ProjectPrivacyReport;
using crossdesk::core_snapshot::kPrivacyReportRecentWindowMs;
using Json = nlohmann::json;

void Expect(bool passed, const char* description) {
  if (!passed) {
    std::cerr << "FAIL: " << description << '\n';
    std::exit(1);
  }
}

Json Project(bool has_report, PrivacyState state, uint64_t tick, uint64_t now) {
  Json row = Json::object();
  AppendPrivacyReport(row, ProjectPrivacyReport(has_report, state, tick, now));
  return row.at("privacy_report");
}

void CheckLegacyFields() {
  const Json legacy = {
      {"remote_id", "fixture"},
      {"status", "connected"},
      {"privacy_active", true},
      {"privacy_available", false},
      {"host_mute", true},
  };
  auto row = legacy;
  AppendPrivacyReport(
      row, ProjectPrivacyReport(true, PrivacyState::starting, 1, 10'001));
  const auto old_reader = [](const Json& snapshot) {
    return std::pair(snapshot.at("privacy_active").get<bool>(),
                     snapshot.at("privacy_available").get<bool>());
  };
  Expect(old_reader(row) == old_reader(legacy),
         "legacy reader sees the same Booleans");
  row.erase("privacy_report");
  Expect(row == legacy, "the optional report did not alter existing fields");
}
}  // namespace

int main() {
  const Json absent = {{"freshness", "absent"}};
  Expect(Project(false, PrivacyState::on, 8000, 8001) == absent,
         "no current receipt leaks no old phase");
  Expect(Project(true, PrivacyState::on, 9000, 8000) == absent,
         "clock-order violation exposes no phase");
  Expect(Project(true, PrivacyState::on, 0, 0).at("freshness") == "recent",
         "valid first monotonic tick is not the no-report sentinel");
  Expect(Project(true, PrivacyState::on, 10, 10 + kPrivacyReportRecentWindowMs)
             .at("freshness") == "recent",
         "inclusive recent boundary");
  const auto beyond = Project(
      true, PrivacyState::on, 10, 11 + kPrivacyReportRecentWindowMs);
  Expect(beyond.at("freshness") == "stale" && beyond.at("last_state") == "on",
         "silence preserves the last phase, not off or unsupported");
  Expect(Project(true, PrivacyState::on, 0, std::numeric_limits<uint64_t>::max())
             .at("freshness") == "stale",
         "large age does not wrap into recent");

  const std::array phases{
      std::pair(PrivacyState::unsupported, "unsupported"),
      std::pair(PrivacyState::off, "off"),
      std::pair(PrivacyState::starting, "starting"),
      std::pair(PrivacyState::on, "on"),
      std::pair(PrivacyState::stopping, "stopping"),
      std::pair(PrivacyState::failed, "failed"),
  };
  for (const auto& [state, name] : phases) {
    const auto report = Project(true, state, 101, 202);
    Expect(report.at("freshness") == "recent" &&
               report.at("last_state") == name,
           "recent receipt and exact reported phase are separate");
  }

  for (uint64_t now = 0; now < 120'000; now += 60) {
    const auto last_heartbeat = now / 1020 * 1020;
    const auto report = Project(true, PrivacyState::on, last_heartbeat, now);
    Expect(report.at("freshness") == "recent",
           "normal repeated idle receipts remain recent");
  }
  CheckLegacyFields();
  std::cout << "PASS: optional privacy report projection and ABI2 legacy fields\n";
}

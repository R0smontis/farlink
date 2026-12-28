/*
 * @Author: DI JUNKUN
 * @Date: 2026-11-06
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _DESKTOP_AUTOMATION_H_
#define _DESKTOP_AUTOMATION_H_

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace crossdesk {
struct DesktopSnapshot;
struct DesktopItem {
  nlohmann::json data;
  std::function<nlohmann::json(const std::string&, const std::string&)> perform;
  std::function<DesktopSnapshot(int, int)> inspect;
};
struct DesktopSnapshot {
  std::vector<DesktopItem> items;
  bool truncated = false;
};
struct DesktopApplication {
  std::string name, path;
  std::string icon;  // Optional platform icon lookup key.
};
// Snapshot functions execute on the desktop UI thread. Listing/launching runs
// on the automation worker pool; references remain owned by a bounded,
// connection-scoped snapshot until expiry or a mutating action.
nlohmann::json DesktopCapabilities();
std::vector<DesktopApplication> DesktopInstalledApps();
// One icon always fits a control frame beside its row.
inline constexpr size_t kDesktopIconBase64 = 48000;
// Icons are encoded at 96x96 so high-DPI macOS and Windows tiles stay crisp.
inline constexpr int kDesktopIconEdge = 96;
// A base64 PNG of at most size x size pixels and kDesktopIconBase64 characters.
std::string DesktopApplicationIcon(const DesktopApplication& app, int size);
bool DesktopUninstaller(const std::string& name);
DesktopSnapshot DesktopWindows();
DesktopSnapshot DesktopTree(int pid, int limit, int depth);
nlohmann::json DesktopLaunch(const std::string& application);
nlohmann::json DesktopOpenUrl(const std::string& url);
std::string DesktopText(std::string text, size_t limit = 256);
class DesktopAutomation {
 public:
  using Completion = std::function<void(nlohmann::json result, std::string error)>;
  ~DesktopAutomation();
  void Stop();
  nlohmann::json Execute(const std::string& owner, const nlohmann::json& request);
  // Runs list/launch operations on the shared worker pool; the completion runs
  // only when PollCompleted is called on the owning thread.
  bool Submit(const std::string& owner, const nlohmann::json& request, Completion done,
              std::function<bool()> allowed = {});
  void PollCompleted();
 private:
  struct Snapshot {
    std::string id, owner;
    std::chrono::steady_clock::time_point expires;
    DesktopSnapshot content;
  };
  struct Job {
    std::string owner;
    nlohmann::json request;
    Completion done;
    std::function<bool()> allowed;
  };
  struct Completed {
    Completion done;
    nlohmann::json result;
    std::string error;
  };
  void EnsureWorkers();
  void Worker();
  nlohmann::json ListInstalledApps(const nlohmann::json& request);
  std::mutex state_mutex_;
  std::vector<DesktopApplication> applications_;
  std::chrono::steady_clock::time_point applications_expire_{};
  std::unordered_map<std::string, std::string> icons_;
  std::deque<Snapshot> snapshots_;
  uint64_t sequence_ = 0;
  std::mutex workers_mutex_;
  std::condition_variable workers_ready_;
  std::deque<Job> jobs_;
  std::deque<Completed> completed_;
  std::vector<std::thread> workers_;
  bool stopping_ = false;
};
} // namespace crossdesk

#endif

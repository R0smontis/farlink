#include "desktop_automation.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace crossdesk {
using nlohmann::json;
std::string DesktopText(std::string text, size_t limit) {
  if (text.size() > limit) {
    while (limit && (static_cast<unsigned char>(text[limit]) & 0xc0) == 0x80) --limit;
    text.resize(limit);
  }
  for (auto& character : text) if (static_cast<unsigned char>(character) < 32 && character != '\n') character = ' ';
  return json::parse(json(text).dump(-1, ' ', false, json::error_handler_t::replace)).get<std::string>();
}
bool DesktopUninstaller(const std::string& name) {
  auto lower = name;
  for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return lower.find("uninstall") != std::string::npos || lower.find("unins0") != std::string::npos ||
         lower.find("卸载") != std::string::npos || lower.find("解除安裝") != std::string::npos ||
         lower.find("アンインストール") != std::string::npos;
}
json DesktopAutomation::ListInstalledApps(const json& request) {
  // A Start menu holds several hundred shortcuts, and names outside ASCII sort
  // last. The bound only keeps a broken profile off the control channel.
  constexpr size_t kMaxApps = 2000;
  // Keep every response safely below RtpDataSender's 64-packet ring buffer
  // (~24 KiB = ~20 KCP segments at 1150 B MTU); 92 KiB (~84 segments) burst-dropped
  // tail segments in RtpDataSender and stalled Mac icon loading after page 0 (08-04).
  constexpr size_t kPageBudgetBytes = 24 * 1024;

  const auto offset = request.value("offset", size_t{0});
  const auto limit = request.value("limit", kMaxApps);
  const bool icons = request.value("include_icons", true);
  const int requested_size = request.value("icon_size", 32);
  if (offset > kMaxApps || !limit || limit > kMaxApps || requested_size < 16 || requested_size > 128)
    throw std::invalid_argument("INVALID_ARGUMENT");
  const int icon_size = std::min(requested_size, kDesktopIconEdge);
  std::lock_guard lock(state_mutex_);
  if (applications_expire_ <= std::chrono::steady_clock::now()) {
    applications_ = DesktopInstalledApps();
    const auto less = [](unsigned char a, unsigned char b) { return std::tolower(a) < std::tolower(b); };
    std::sort(applications_.begin(), applications_.end(), [less](const auto& a, const auto& b) {
      return std::lexicographical_compare(a.name.begin(), a.name.end(), b.name.begin(), b.name.end(), less);
    });
    if (applications_.size() > kMaxApps) applications_.resize(kMaxApps);
    applications_expire_ = std::chrono::steady_clock::now() + std::chrono::seconds(600);
  }
  json apps = json::array();
  size_t bytes = 0, next = offset;
  // Encode only this page of icons. A complete list can exceed one control frame.
  while (next < applications_.size() && apps.size() < limit) {
    const auto& app = applications_[next];
    json row{{"name", app.name}, {"path", app.path}, {"icon_b64", ""}};
    std::string icon;
    if (icons) {
      const auto key = app.path + '\n' + std::to_string(icon_size);
      const auto cached = icons_.find(key);
      if (cached != icons_.end()) {
        icon = cached->second;
      } else {
        icon = DesktopApplicationIcon(app, icon_size);
        if (icon.size() > kDesktopIconBase64) icon.clear();
        if (!icon.empty()) icons_.emplace(key, icon);
      }
    }
    const auto encoded = row.dump().size() + 1 + icon.size();
    if (bytes + encoded > kPageBudgetBytes && !apps.empty()) break;
    bytes += encoded;
    row["icon_b64"] = std::move(icon);
    apps.push_back(std::move(row));
    ++next;
  }
  const bool more = next < applications_.size();
  json result{{"ok", true}, {"total", applications_.size()},
              {"truncated", more}, {"next_offset", more ? next : 0}};
  result["apps"] = std::move(apps);
  return result;
}
void DesktopAutomation::EnsureWorkers() {
  if (!workers_.empty()) return;
  const unsigned available = std::thread::hardware_concurrency();
  const unsigned count = std::max(4u, std::min(8u, available ? available : 8u));
  workers_.reserve(count);
  for (unsigned i = 0; i < count; ++i) workers_.emplace_back([this] { Worker(); });
}
void DesktopAutomation::Worker() {
  for (;;) {
    Job job;
    {
      std::unique_lock lock(workers_mutex_);
      workers_ready_.wait(lock, [&] { return stopping_ || !jobs_.empty(); });
      if (stopping_ && jobs_.empty()) return;
      job = std::move(jobs_.front());
      jobs_.pop_front();
    }
    json result;
    std::string error;
    try {
      if (job.allowed && !job.allowed()) error = "REQUEST_EXPIRED";
      else result = Execute(job.owner, job.request);
    } catch (const std::exception& failure) {
      const std::string code = failure.what();
      error = !code.empty() && code.size() <= 64 &&
                      code.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_") == std::string::npos
                  ? code
                  : "UI_AUTOMATION_FAILED";
    } catch (...) {
      error = "UI_AUTOMATION_FAILED";
    }
    {
      std::lock_guard lock(workers_mutex_);
      if (!stopping_)
        completed_.push_back({std::move(job.done), std::move(result), std::move(error)});
    }
  }
}
bool DesktopAutomation::Submit(const std::string& owner, const json& request, Completion done,
                               std::function<bool()> allowed) {
  std::lock_guard lock(workers_mutex_);
  if (stopping_ || jobs_.size() + completed_.size() >= 128) return false;
  EnsureWorkers();
  jobs_.push_back({owner, request, std::move(done), std::move(allowed)});
  workers_ready_.notify_one();
  return true;
}
void DesktopAutomation::PollCompleted() {
  std::deque<Completed> completed;
  {
    std::lock_guard lock(workers_mutex_);
    completed.swap(completed_);
  }
  for (auto& item : completed) {
    if (!item.done) continue;
    try {
      item.done(std::move(item.result), std::move(item.error));
    } catch (...) {
    }
  }
}
DesktopAutomation::~DesktopAutomation() { Stop(); }
void DesktopAutomation::Stop() {
  {
    std::lock_guard lock(workers_mutex_);
    stopping_ = true;
    jobs_.clear();
  }
  workers_ready_.notify_all();
  for (auto& worker : workers_)
    if (worker.joinable()) worker.join();
  std::lock_guard lock(workers_mutex_);
  completed_.clear();
}
json DesktopAutomation::Execute(const std::string& owner, const json& request) {
  const auto now = std::chrono::steady_clock::now();
  const auto operation = request.at("operation").get<std::string>();
  if (operation == "capabilities") return DesktopCapabilities();
  if (operation == "list_installed_apps") return ListInstalledApps(request);
  if (operation == "launch" || operation == "open_url") {
    const auto value = request.at(operation == "launch" ? "application" : "url").get<std::string>();
    if (value.empty() || value.size() > 4096 || value.find_first_of("\r\n") != std::string::npos ||
        value.find('\0') != std::string::npos) throw std::invalid_argument("INVALID_ARGUMENT");
    if (operation == "launch") return DesktopLaunch(value);
    if (value.rfind("https://", 0) != 0 && value.rfind("http://", 0) != 0)
      throw std::invalid_argument("INVALID_URL");
    return DesktopOpenUrl(value);
  }
  DesktopItem item;
  bool found_snapshot = false;
  if (operation == "windows" || operation == "tree" || request.contains("snapshot_id")) {
    const bool has_id = request.contains("snapshot_id");
    std::string id;
    int element_index = -1;
    if (has_id) {
      id = request.at("snapshot_id").get<std::string>();
      element_index = request.at("element_id").get<int>();
    }
    std::lock_guard lock(state_mutex_);
    while (!snapshots_.empty() && snapshots_.front().expires <= now) snapshots_.pop_front();
    if (has_id) {
      auto found = std::find_if(snapshots_.begin(), snapshots_.end(), [&](const auto& snapshot) {
        return snapshot.id == id && snapshot.owner == owner;
      });
      if (found == snapshots_.end()) throw std::invalid_argument("STALE_UI_SNAPSHOT");
      if (element_index < 0 || size_t(element_index) >= found->content.items.size())
        throw std::invalid_argument("INVALID_ELEMENT");
      item = found->content.items[size_t(element_index)];
      found_snapshot = true;
      if (operation != "windows" && operation != "tree") snapshots_.erase(found);
    }
  }
  if (operation == "windows" || operation == "tree") {
    const int limit = request.value("max_nodes", 128), depth = request.value("max_depth", 8);
    const int pid = request.value("pid", 0);
    if (limit < 1 || limit > 128 || depth < 0 || depth > 16 || pid < 0)
      throw std::invalid_argument("INVALID_ARGUMENT");
    DesktopSnapshot content;
    if (operation == "windows") content = DesktopWindows();
    else if (found_snapshot) {
      if (!item.inspect) throw std::invalid_argument("UNSUPPORTED_OPERATION");
      content = item.inspect(limit, depth);
    } else content = DesktopTree(pid, limit, depth);
    json elements = json::array();
    size_t bytes = 0;
    for (size_t index = 0; index < content.items.size(); ++index) {
      auto data = content.items[index].data;
      data["element_id"] = index;
      bytes += data.dump(-1, ' ', false, json::error_handler_t::replace).size();
      if (bytes > 48000 || index >= 128) { content.truncated = true; content.items.resize(index); break; }
      elements.push_back(std::move(data));
    }
    std::lock_guard lock(state_mutex_);
    const auto id = "ui_" + std::to_string(++sequence_);
    if (snapshots_.size() >= 8) snapshots_.pop_front();
    const bool truncated = content.truncated;
    snapshots_.push_back({id, owner, now + std::chrono::seconds(30), std::move(content)});
    return {{"snapshot_id", id}, {"expires_in_ms", 30000}, {"elements", elements},
      {"truncated", truncated}, {"coordinate_space", "desktop_native"}};
  }
  if (operation != "activate" && operation != "press" && operation != "focus" && operation != "set_value")
    throw std::invalid_argument("UNSUPPORTED_OPERATION");
  if (!found_snapshot || !item.perform) throw std::invalid_argument("INVALID_ELEMENT");
  const auto value = request.value("value", std::string{});
  if (value.size() > 16384 || value.find('\0') != std::string::npos) throw std::invalid_argument("INVALID_ARGUMENT");
  if (item.data.value("secure", false)) throw std::invalid_argument("SECURE_ELEMENT");
  // The next operation must inspect the resulting UI again, even if an OS
  // provider returns an uncertain result after accepting a mutation.
  return item.perform(operation, value);
}
#if defined(__OHOS__)
json DesktopCapabilities() { return {{"available", false}}; }
std::vector<DesktopApplication> DesktopInstalledApps() { throw std::runtime_error("UI_AUTOMATION_UNSUPPORTED"); }
std::string DesktopApplicationIcon(const DesktopApplication&, int) { throw std::runtime_error("UI_AUTOMATION_UNSUPPORTED"); }
DesktopSnapshot DesktopWindows() { throw std::runtime_error("UI_AUTOMATION_UNSUPPORTED"); }
DesktopSnapshot DesktopTree(int, int, int) { throw std::runtime_error("UI_AUTOMATION_UNSUPPORTED"); }
json DesktopLaunch(const std::string&) { throw std::runtime_error("UI_AUTOMATION_UNSUPPORTED"); }
json DesktopOpenUrl(const std::string&) { throw std::runtime_error("UI_AUTOMATION_UNSUPPORTED"); }
#endif
} // namespace crossdesk

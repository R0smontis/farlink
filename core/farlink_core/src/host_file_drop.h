#pragma once

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace crossdesk::core_detail {

// The platform window thread offers one explicit shell drop to the Flutter UI.
// A new recipient set, dismissed prompt or detached window invalidates it.
class HostFileDrop {
 public:
  void Bind(uint64_t token) {
    std::lock_guard lock(mutex_);
    if (token == token_) return;
    token_ = token;
    count_ = 0;
    paths_.clear();
  }

  bool Accepts(uint64_t token) const {
    std::lock_guard lock(mutex_);
    return token && token == token_ && !count_;
  }

  bool Offer(uint64_t token, std::vector<std::string> paths, uint64_t last_ticket) {
    std::lock_guard lock(mutex_);
    if (!token || token != token_ || count_ || paths.empty() || !last_ticket) return false;
    ++id_;
    count_ = paths.size();
    last_ticket_ = last_ticket;
    if (count_ <= 256) paths_ = std::move(paths);
    return true;
  }

  void Append(nlohmann::json& preferences) const {
    std::lock_guard lock(mutex_);
    if (!count_) return;
    auto names = nlohmann::json::array();
    for (std::size_t i = 0; i < (std::min)(paths_.size(), std::size_t{3}); ++i) {
      const auto& path = paths_[i];
      names.push_back(path.substr(path.find_last_of("/\\") + 1));
    }
    preferences["host_file_drop"] = {{"id", id_}, {"token", token_},
                                     {"count", count_}, {"names", std::move(names)}};
  }

  std::vector<std::string> Take(uint64_t token, uint64_t id, uint64_t ticket = 0) {
    std::lock_guard lock(mutex_);
    if (!token || token != token_ || id != id_ || !count_) return {};
    if (ticket > last_ticket_) return {};
    count_ = 0;
    return std::exchange(paths_, {});
  }

 private:
  mutable std::mutex mutex_;
  uint64_t token_ = 0;
  uint64_t id_ = 0;
  uint64_t last_ticket_ = 0;
  std::size_t count_ = 0;
  std::vector<std::string> paths_;
};

}  // namespace crossdesk::core_detail

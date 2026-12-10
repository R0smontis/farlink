#pragma once

#include <chrono>
#include <future>
#include <string>
#include <system_error>
#include <thread>

#include <nlohmann/json.hpp>

#include "config_center.h"
#include "platform/autostart_backend.h"
#include "release_check.h"

namespace crossdesk::core_detail {

class LocalPreferencesRuntime {
 public:
  explicit LocalPreferencesRuntime(const std::string& version) : version_(version) { RefreshLoginItem(); }
  using LoginItem = platform::VisibleLoginItem;

  bool Tick(ConfigCenter& config) {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    bool login_changed = false;
    if (now >= next_login_poll_) {
      next_login_poll_ = now + seconds(2);
      const auto previous = login_item_;
      RefreshLoginItem();
      login_changed = previous != login_item_;
    }
    if (pending_.valid()) {
      if (pending_.wait_for(seconds(0)) != std::future_status::ready) return login_changed;
      const auto result = pending_.get();
      if (!(check_proxy_ == config.GetNetworkProxy()) ||
          (!manual_ && !config.AutomaticUpdateChecks())) {
        status_ = "idle";
      } else if (result.error != updates::CheckError::none) {
        status_ = result.error == updates::CheckError::proxy ? "proxy_failed" : "failed";
        next_check_ = now + hours(1);
      } else {
        config.RecordUpdateCheckMinute(EpochMinute());
        status_ = result.tag.empty() ? "current" : "available";
        release_tag_ = result.tag;
        release_url_ = result.release_url;
      }
      return true;
    }
    if (!config.AutomaticUpdateChecks() || now < next_check_) return login_changed;
    const auto minute = EpochMinute();
    const auto previous = config.LastUpdateCheckMinute();
    if (previous > 0 && previous <= minute && minute - previous < 24 * 60) {
      next_check_ = now + minutes(24 * 60 - (minute - previous));
      return login_changed;
    }
    if (StartUpdateCheck(config, false)) return true;
    next_check_ = now + hours(1);
    return login_changed;
  }

  bool StartUpdateCheck(const ConfigCenter& config, bool manual) {
    if (pending_.valid()) {
      manual_ |= manual;
      return true;
    }
    const auto saved = config.GetUpdateChannel();
    const auto channel = !saved ? updates::DefaultUpdateChannel(version_) :
        *saved == ConfigCenter::UPDATE_CHANNEL::BETA ? updates::UpdateChannel::beta : updates::UpdateChannel::stable;
    auto proxy = config.GetNetworkProxy();
    try {
      std::packaged_task<updates::CheckResult()> job([version = version_, channel, proxy] {
        return updates::CheckForUpdate(version, channel, proxy);
      });
      auto result = job.get_future();
      std::thread(std::move(job)).detach();
      pending_ = std::move(result);
    } catch (const std::system_error&) {
      return false;
    }
    check_proxy_ = std::move(proxy);
    manual_ = manual;
    next_check_ = std::chrono::steady_clock::now() + std::chrono::hours(24);
    status_ = "checking";
    release_tag_.clear();
    release_url_.clear();
    return true;
  }

  const std::string& ReleaseUrl() const { return release_url_; }

  bool ChangeLoginItem(ConfigCenter& config, bool enabled) {
#if defined(_WIN32) || defined(__APPLE__)
    RefreshLoginItem();
    if (login_item_ == LoginItem::unsupported || login_item_ == LoginItem::unavailable) return false;
    const bool registered = login_item_ != LoginItem::absent;
    auto p = config.GetFrontendPreferences();
    if (registered != enabled && !platform::SetVisibleLoginItem(enabled)) return false;
    RefreshLoginItem();
    const bool applied = enabled ? login_item_ == LoginItem::enabled || login_item_ == LoginItem::needs_approval
                                 : login_item_ == LoginItem::absent;
    p.open_at_login = enabled;
    if (applied && config.SetFrontendPreferences(p) == 0) return true;
    if (registered != enabled) platform::SetVisibleLoginItem(registered);
    RefreshLoginItem();
#endif
    return false;
  }

  void RefreshLoginItem() {
#if defined(_WIN32) || defined(__APPLE__)
    login_item_ = platform::GetVisibleLoginItem();
#endif
  }

  void Append(const ConfigCenter& config, nlohmann::json& json) const {
    const auto p = config.GetFrontendPreferences();
    const auto proxy = config.GetNetworkProxy();
    json = {{"theme_mode", p.theme_mode}, {"accent_color", p.accent_color},
            {"show_network_overlay", config.ShowNetworkOverlay()},
            {"automatic_update_checks", config.AutomaticUpdateChecks()},
            {"update_check_status", status_}, {"update_release_tag", release_tag_},
            {"clipboard_assist_detect", p.clipboard_assist_detect},
            {"proxy", {{"mode", static_cast<int>(proxy.mode)}, {"host", proxy.host}, {"port", proxy.port}}}};
    if (login_item_ != LoginItem::unsupported) {
      json["open_at_login"] = p.open_at_login;
      json["login_item_status"] = LoginItemCode(login_item_);
    }
#if defined(_WIN32) || defined(__APPLE__)
    json["drag_drop_prompt"] = p.drag_drop_prompt;
#endif
    auto& tiers = json["bitrate_tiers"] = nlohmann::json::array();
    for (const auto& tier : config.GetBitrateTiers())
      tiers.push_back({{"name", tier.name}, {"mbps", tier.mbps}});
  }

 private:
  static const char* LoginItemCode(LoginItem state) {
    switch (state) {
      case LoginItem::absent: return "absent";
      case LoginItem::enabled: return "enabled";
      case LoginItem::needs_approval: return "needs_approval";
      case LoginItem::unavailable: return "unavailable";
      case LoginItem::unsupported: return "unsupported";
    }
    return "unsupported";
  }

  static long EpochMinute() {
    using namespace std::chrono;
    return static_cast<long>(duration_cast<minutes>(system_clock::now().time_since_epoch()).count());
  }

  LoginItem login_item_ = LoginItem::unsupported;
  std::chrono::steady_clock::time_point next_login_poll_{};
  std::chrono::steady_clock::time_point next_check_{};
  std::future<updates::CheckResult> pending_;
  ConfigCenter::NetworkProxy check_proxy_;
  bool manual_ = false;
  std::string version_;
  std::string status_ = "idle";
  std::string release_tag_;
  std::string release_url_;
};

}  // namespace crossdesk::core_detail

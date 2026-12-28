#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>

#include "config_center.h"
#include "platform/autostart_backend.h"
#include "release_check.h"
#include "update_installer.h"

namespace crossdesk::core_detail {

class LocalPreferencesRuntime {
 public:
  explicit LocalPreferencesRuntime(const std::string& version) : version_(version) { RefreshLoginItem(); }
  // The detached download outlives this runtime at exit; stop its transfer.
  ~LocalPreferencesRuntime() {
    if (download_) download_->cancel_download_ = true;
  }
  using LoginItem = platform::VisibleLoginItem;

  // Verified packages are staged below the profile's cache directory.
  void SetCacheDirectory(std::filesystem::path directory) { cache_directory_ = std::move(directory); }

  bool Tick(ConfigCenter& config) {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    bool changed = FinishUpdateDownload();
    if (now >= next_login_poll_) {
      next_login_poll_ = now + seconds(2);
      const auto previous = login_item_;
      RefreshLoginItem();
      changed |= previous != login_item_;
    }
    if (pending_.valid()) {
      if (pending_.wait_for(seconds(0)) != std::future_status::ready) return changed;
      auto result = pending_.get();
      if (!(check_proxy_ == config.GetNetworkProxy()) ||
          (!manual_ && !config.AutomaticUpdateChecks())) {
        status_ = "idle";
      } else if (result.error != updates::CheckError::none) {
        status_ = result.error == updates::CheckError::proxy ? "proxy_failed" : "failed";
        next_check_ = now + hours(1);
      } else {
        config.RecordUpdateCheckMinute(EpochMinute());
        status_ = result.tag.empty() ? "current" : "available";
        can_auto_install_ = result.HasVerifiedAsset() && updates::CanAutoInstall(result.asset.kind);
        release_ = std::move(result);
      }
      return true;
    }
    if (!config.AutomaticUpdateChecks() || now < next_check_ || UpdateDownloadBusy()) return changed;
    const auto minute = EpochMinute();
    const auto previous = config.LastUpdateCheckMinute();
    if (previous > 0 && previous <= minute && minute - previous < 24 * 60) {
      next_check_ = now + minutes(24 * 60 - (minute - previous));
      return changed;
    }
    if (StartUpdateCheck(config, false)) return true;
    next_check_ = now + hours(1);
    return changed;
  }

  bool StartUpdateCheck(const ConfigCenter& config, bool manual) {
    if (pending_.valid()) {
      manual_ |= manual;
      return true;
    }
    // The release being downloaded, staged or installed stays authoritative.
    if (UpdateDownloadBusy()) return true;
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
    release_ = {};
    can_auto_install_ = false;
    download_.reset();
    download_status_ = DownloadStatus::idle;
    download_error_.clear();
    return true;
  }

  const std::string& ReleaseUrl() const { return release_.release_url; }

  // Downloads the retained release and verifies it against its published
  // checksum on a detached worker. Tick publishes the outcome.
  bool StartUpdateDownload(const ConfigCenter& config) {
    if (status_ != "available" || !can_auto_install_ || !release_.IsUpdateFor(version_) ||
        cache_directory_.empty() ||
        UpdateDownloadBusy()) return false;
    auto job = std::make_shared<Download>();
    job->total_bytes_ = release_.asset.size_bytes;
    try {
      std::thread([job, version = version_, release = release_,
                   staging = updates::UpdateStagingDirectory(cache_directory_, release_.tag),
                   proxy = config.GetNetworkProxy()] {
        auto result = updates::DownloadVerifiedRelease(version, release, staging, job->cancel_download_,
            [&job](updates::DownloadProgress progress) {
              job->downloaded_bytes_ = progress.downloaded;
              if (progress.total) job->total_bytes_ = progress.total;
            }, proxy);
        std::lock_guard lock(job->mutex);
        job->result = std::move(result);
      }).detach();
    } catch (const std::system_error&) {
      return false;
    }
    download_ = std::move(job);
    download_status_ = DownloadStatus::downloading;
    download_error_.clear();
    staged_asset_.clear();
    return true;
  }

  bool CancelUpdateDownload() {
    if (download_status_ != DownloadStatus::downloading) return false;
    download_->cancel_download_ = true;
    return true;
  }

  // The helper replaces this installation after the process has exited.
  bool InstallDownloadedUpdate() {
    if (download_status_ != DownloadStatus::ready || !release_.IsUpdateFor(version_)) return false;
    auto launch = updates::LaunchStagedInstall(staged_asset_, release_.asset.kind, release_.tag);
    download_status_ = launch.launched ? DownloadStatus::installing : DownloadStatus::failed;
    download_error_ = std::move(launch.error);
    return launch.launched;
  }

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
            {"update_check_status", status_}, {"update_release_tag", release_.tag},
            {"update_release_url", release_.release_url},
            {"update_can_auto_install", can_auto_install_},
            {"update_error", download_error_},
            {"clipboard_assist_detect", p.clipboard_assist_detect},
            {"proxy", {{"mode", static_cast<int>(proxy.mode)}, {"host", proxy.host}, {"port", proxy.port}}}};
    const uint64_t downloaded = download_ ? download_->downloaded_bytes_.load() : 0;
    const uint64_t total = download_ ? download_->total_bytes_.load() : 0;
    // The worker hashes the complete package before it reports a result.
    json["update_download_status"] =
        download_status_ == DownloadStatus::downloading && total && downloaded >= total
            ? "verifying" : DownloadStatusCode(download_status_);
    json["update_downloaded_bytes"] = static_cast<int64_t>(downloaded);
    json["update_total_bytes"] = static_cast<int64_t>(total);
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
  enum class DownloadStatus { idle, downloading, ready, installing, failed, cancelled };
  // Shared with the detached worker, which may outlive this runtime.
  struct Download {
    std::atomic<bool> cancel_download_{false};
    std::atomic<uint64_t> downloaded_bytes_{0};
    std::atomic<uint64_t> total_bytes_{0};
    std::mutex mutex;
    std::optional<updates::DownloadResult> result;
  };

  bool UpdateDownloadBusy() const {
    return download_status_ == DownloadStatus::downloading ||
           download_status_ == DownloadStatus::ready ||
           download_status_ == DownloadStatus::installing;
  }

  bool FinishUpdateDownload() {
    if (download_status_ != DownloadStatus::downloading) return false;
    std::optional<updates::DownloadResult> result;
    {
      std::lock_guard lock(download_->mutex);
      result.swap(download_->result);
    }
    if (!result) return false;
    if (result->error == updates::DownloadError::none) {
      staged_asset_ = std::move(result->file_path);
      download_status_ = DownloadStatus::ready;
    } else if (result->error == updates::DownloadError::cancelled) {
      download_status_ = DownloadStatus::cancelled;
    } else {
      download_status_ = DownloadStatus::failed;
      download_error_ = DownloadErrorCode(result->error);
    }
    return true;
  }

  static const char* DownloadStatusCode(DownloadStatus status) {
    switch (status) {
      case DownloadStatus::idle: return "idle";
      case DownloadStatus::downloading: return "downloading";
      case DownloadStatus::ready: return "ready";
      case DownloadStatus::installing: return "installing";
      case DownloadStatus::failed: return "failed";
      case DownloadStatus::cancelled: return "cancelled";
    }
    return "idle";
  }

  static const char* DownloadErrorCode(updates::DownloadError error) {
    using Error = updates::DownloadError;
    switch (error) {
      case Error::none: return "";
      case Error::cancelled: return "cancelled";
      case Error::invalid_url: return "invalid_url";
      case Error::network: return "network";
      case Error::timeout: return "timeout";
      case Error::tls: return "tls";
      case Error::http: return "http";
      case Error::io: return "io";
      case Error::checksum_missing: return "checksum_missing";
      case Error::checksum_mismatch: return "checksum_mismatch";
    }
    return "network";
  }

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
  // The release found by the last completed check, including its package.
  updates::CheckResult release_;
  bool can_auto_install_ = false;
  std::filesystem::path cache_directory_;
  std::shared_ptr<Download> download_;
  DownloadStatus download_status_ = DownloadStatus::idle;
  std::string download_error_;
  std::filesystem::path staged_asset_;
};

}  // namespace crossdesk::core_detail

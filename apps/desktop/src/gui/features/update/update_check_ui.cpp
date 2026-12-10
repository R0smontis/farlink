#include "update_check_ui.h"

#include <algorithm>
#include <system_error>
#include <thread>
#include <utility>

#include "config_center.h"
#include "localization.h"
#include "update_installer.h"

namespace crossdesk::updates {
namespace {

using namespace std::chrono_literals;
constexpr auto kStartupInterval = std::chrono::minutes(24h).count();

long EpochMinute() {
  // Minutes fit a Windows INI long well beyond the 32-bit time_t boundary.
  return static_cast<long>(std::chrono::duration_cast<std::chrono::minutes>(
      std::chrono::system_clock::now().time_since_epoch()).count());
}

const char* StatusKey(CheckError error) {
  switch (error) {
    case CheckError::none: return "已是最新版本";
    case CheckError::invalid_version: return "无法识别当前版本。";
    case CheckError::network: return "无法连接 GitHub。请检查网络后重试。";
    case CheckError::proxy: return "无法连接 GitHub。请检查网络后重试。";
    case CheckError::timeout: return "连接 GitHub 超时。请重试。";
    case CheckError::tls: return "无法验证 GitHub 的安全连接。";
    case CheckError::rate_limited: return "GitHub 暂时限制更新查询。请稍后重试。";
    case CheckError::http: return "GitHub 返回错误";
    case CheckError::invalid_response: return "无法读取 GitHub 的发布信息。";
  }
  return "检查失败，请稍后重试";
}

const char* DownloadErrorKey(DownloadError error) {
  switch (error) {
    case DownloadError::cancelled: return "已取消下载更新";
    case DownloadError::checksum_missing:
    case DownloadError::checksum_mismatch: return "更新包校验失败，请重试";
    case DownloadError::timeout: return "下载更新超时，请重试";
    case DownloadError::tls: return "无法验证更新下载的安全连接";
    case DownloadError::io: return "无法保存更新文件";
    default: return "下载更新失败，请重试";
  }
}

}  // namespace

UpdateCheckUi::UpdateCheckUi(
    std::string_view version, ConfigCenter& config,
    std::filesystem::path cache_dir,
    const slint::ComponentHandle<ui::MainWindow>& main,
    const slint::ComponentHandle<ui::MainWindow>& wall,
    std::function<bool(const std::string&)> open_url,
    InstallCallback on_install_ready)
    : version_(version),
      config_(config),
      cache_dir_(std::move(cache_dir)),
      windows_{main, wall},
      open_url_(std::move(open_url)),
      on_install_ready_(std::move(on_install_ready)) {
  for (const auto& window : windows_) {
    window->set_update_check_supported(true);
    window->on_check_for_updates([this] { Start(true); });
    window->on_open_update_release([this] { OpenReleasePage(); });
    window->on_start_update_download([this] { StartDownload(); });
    window->on_cancel_update_download([this] { CancelDownload(); });
  }
}

void UpdateCheckUi::StartAutomatic() {
  if (!config_.AutomaticUpdateChecks()) return;
  const auto previous = config_.LastUpdateCheckMinute();
  const auto now = EpochMinute();
  if (previous > 0 && previous <= now && now - previous <= kStartupInterval) return;
  Start(false);
}

void UpdateCheckUi::Start(bool manual) {
  if (download_timer_.running() || installing_) return;
  if (timer_.running()) {
    // A click during the silent startup request makes that result visible.
    if (manual && !manual_) {
      manual_ = true;
      Present();
    }
    return;
  }
  if (pending_.valid() && pending_.wait_for(0s) != std::future_status::ready) {
    // The UI's deadline expired while the request was still unwinding.
    if (manual) {
      result_ = CheckResult{.error = CheckError::timeout};
      Present();
    }
    return;
  }

  manual_ = manual;
  browser_failed_ = false;
  install_error_.clear();
  download_result_.reset();
  result_.reset();
  try {
    // Resolve the channel on the UI thread so the worker only performs the
    // network request. An absent preference follows the installed build.
    const auto configured_channel = config_.GetUpdateChannel();
    const UpdateChannel channel = configured_channel
        ? (*configured_channel == ConfigCenter::UPDATE_CHANNEL::BETA
               ? UpdateChannel::beta
               : UpdateChannel::stable)
        : DefaultUpdateChannel(version_);
    // Only the worker owns the HTTPS request. Dropping the future on quit
    // neither waits on DNS nor lets the worker touch the destroyed UI.
    std::packaged_task<CheckResult()> work(
        [version = version_, channel, proxy = config_.GetNetworkProxy()] {
          return CheckForUpdate(version, channel, proxy);
        });
    auto pending = work.get_future();
    std::thread(std::move(work)).detach();
    pending_ = std::move(pending);
    deadline_ = std::chrono::steady_clock::now() + kCheckDeadline;
    timer_.start(slint::TimerMode::Repeated, 100ms, [this] { Poll(); });
  } catch (const std::system_error&) {
    if (manual_) result_ = CheckResult{.error = CheckError::network};
  }
}

void UpdateCheckUi::StartDownload() {
  if (download_timer_.running() || installing_ || !result_ ||
      !result_->HasVerifiedAsset() || !CanAutoInstall(result_->asset.kind)) {
    return;
  }
  if (download_pending_.valid() &&
      download_pending_.wait_for(0s) != std::future_status::ready) {
    return;
  }
  browser_failed_ = false;
  install_error_.clear();
  download_result_.reset();
  auto shared = std::make_shared<DownloadSharedState>();
  shared->total.store(result_->asset.size_bytes, std::memory_order_relaxed);
  download_state_ = shared;
  const auto staging = UpdateStagingDirectory(cache_dir_, result_->tag);
  const CheckResult release = *result_;
  try {
    std::packaged_task<DownloadResult()> work(
        [version = version_, release, staging, shared, proxy = config_.GetNetworkProxy()] {
          return DownloadVerifiedRelease(
              version, release, staging, shared->cancel,
              [shared](DownloadProgress progress) {
                shared->downloaded.store(progress.downloaded,
                                         std::memory_order_relaxed);
                if (progress.total > 0) {
                  shared->total.store(progress.total, std::memory_order_relaxed);
                }
              }, proxy);
        });
    auto future = work.get_future();
    std::thread(std::move(work)).detach();
    download_pending_ = std::move(future);
    download_timer_.start(slint::TimerMode::Repeated, 100ms,
                          [this] { PollDownload(); });
  } catch (const std::system_error&) {
    download_state_.reset();
    download_result_ = DownloadResult{.error = DownloadError::network};
  }
  Present();
}

void UpdateCheckUi::CancelDownload() {
  if (download_state_) {
    download_state_->cancel.store(true, std::memory_order_release);
  }
}

void UpdateCheckUi::Poll() {
  CheckResult result;
  if (pending_.wait_for(0s) == std::future_status::ready) {
    result = pending_.get();
  } else if (std::chrono::steady_clock::now() >= deadline_) {
    result.error = CheckError::timeout;
  } else {
    return;
  }
  timer_.stop();
  config_.RecordUpdateCheckMinute(EpochMinute());
  if (manual_ || !result.tag.empty()) result_ = std::move(result);
  Present();
}

void UpdateCheckUi::PollDownload() {
  if (!download_pending_.valid()) {
    download_timer_.stop();
    Present();
    return;
  }
  if (download_pending_.wait_for(0s) != std::future_status::ready) {
    Present();
    return;
  }
  download_timer_.stop();
  download_result_ = download_pending_.get();
  if (download_result_->error == DownloadError::none && result_ &&
      on_install_ready_) {
    installing_ = true;
    Present();
    std::string err;
    if (!on_install_ready_(download_result_->file_path, result_->asset.kind,
                           result_->tag, &err)) {
      installing_ = false;
      install_error_ = err.empty() ? "无法启动安装程序" : std::move(err);
    }
  }
  Present();
}

void UpdateCheckUi::SetLanguage(int language) {
  language_ = language;
  Present();
}

void UpdateCheckUi::Present() {
  const bool checking = timer_.running() && manual_;
  const bool downloading = download_timer_.running();
  const bool can_install = result_ && !result_->tag.empty() &&
                           result_->HasVerifiedAsset() &&
                           CanAutoInstall(result_->asset.kind) &&
                           static_cast<bool>(on_install_ready_);
  float progress = 0.0f;
  if (downloading && download_state_) {
    const uint64_t done = download_state_->downloaded.load(std::memory_order_relaxed);
    const uint64_t total = download_state_->total.load(std::memory_order_relaxed);
    if (total > 0) {
      progress = std::clamp(static_cast<float>(done) / static_cast<float>(total),
                            0.0f, 1.0f);
    }
  }

  const auto& localized = [this](const char* key) -> const std::string& {
    return localization::Literal(key, language_);
  };
  std::string status;
  if (browser_failed_) {
    status = localized("无法打开网页");
  } else if (installing_) {
    status = localized("正在安装更新并重启…");
  } else if (!install_error_.empty()) {
    status = localized(install_error_.c_str());
  } else if (downloading) {
    status = localized("正在下载更新…");
    if (progress > 0.0f) {
      status += " " + std::to_string(static_cast<int>(progress * 100.0f)) + "%";
    }
  } else if (download_result_ &&
             download_result_->error != DownloadError::none) {
    status = localized(DownloadErrorKey(download_result_->error));
  } else if (checking) {
    status = localized("正在检查更新…");
  } else if (result_ && result_->tag.empty()) {
    status = localized(StatusKey(result_->error));
    if (result_->error == CheckError::http)
      status += " (HTTP " + std::to_string(result_->http_status) + ")";
  }
  const slint::SharedString text(status);
  const slint::SharedString tag = result_ ? slint::SharedString(result_->tag)
                                         : slint::SharedString{};
  for (const auto& window : windows_) {
    window->set_update_checking(checking);
    window->set_update_install_supported(can_install);
    window->set_update_downloading(downloading);
    window->set_update_installing(installing_);
    window->set_update_download_progress(progress);
    window->set_update_check_status(text);
    window->set_available_update_tag(tag);
  }
}

void UpdateCheckUi::OpenReleasePage() {
  if (result_ && !result_->release_url.empty()) {
    browser_failed_ = !open_url_(result_->release_url);
    Present();
  }
}

}  // namespace crossdesk::updates

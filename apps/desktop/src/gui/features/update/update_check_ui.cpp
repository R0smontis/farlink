#include "update_check_ui.h"

#include <system_error>
#include <thread>
#include <utility>

#include "config_center.h"
#include "localization.h"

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
    case CheckError::timeout: return "连接 GitHub 超时。请重试。";
    case CheckError::tls: return "无法验证 GitHub 的安全连接。";
    case CheckError::rate_limited: return "GitHub 暂时限制更新查询。请稍后重试。";
    case CheckError::http: return "GitHub 返回错误";
    case CheckError::invalid_response: return "无法读取 GitHub 的发布信息。";
  }
  return "检查失败，请稍后重试";
}

}  // namespace

UpdateCheckUi::UpdateCheckUi(
    std::string_view version, ConfigCenter& config,
    const slint::ComponentHandle<ui::MainWindow>& main,
    const slint::ComponentHandle<ui::MainWindow>& wall,
    std::function<bool(const std::string&)> open_url)
    : version_(version), config_(config), windows_{main, wall},
      open_url_(std::move(open_url)) {
  for (const auto& window : windows_) {
    window->set_update_check_supported(true);
    window->on_check_for_updates([this] { Start(true); });
    window->on_open_update_release([this] { OpenReleasePage(); });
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
  result_.reset();
  try {
    // Only the worker owns the HTTPS request. Dropping the future on quit
    // neither waits on DNS nor lets the worker touch the destroyed UI.
    std::packaged_task<CheckResult()> work(
        [version = version_] { return CheckForUpdate(version); });
    auto pending = work.get_future();
    std::thread(std::move(work)).detach();
    pending_ = std::move(pending);
    deadline_ = std::chrono::steady_clock::now() + kCheckDeadline;
    timer_.start(slint::TimerMode::Repeated, 100ms, [this] { Poll(); });
  } catch (const std::system_error&) {
    if (manual_) result_ = CheckResult{.error = CheckError::network};
  }
  Present();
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

void UpdateCheckUi::SetLanguage(int language) {
  language_ = language;
  Present();
}

void UpdateCheckUi::Present() {
  const bool checking = timer_.running() && manual_;
  const auto& localized = [this](const char* key) -> const std::string& {
    return localization::Literal(key, language_);
  };
  std::string status;
  if (browser_failed_) {
    status = localized("无法打开网页");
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

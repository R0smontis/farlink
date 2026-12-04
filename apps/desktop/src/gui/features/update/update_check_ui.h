#pragma once

#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>

#include "crossdesk_ui.h"
#include "release_check.h"

namespace crossdesk {

class ConfigCenter;

namespace updates {

class UpdateCheckUi {
 public:
  using InstallCallback =
      std::function<bool(const std::filesystem::path& asset_path,
                         UpdateAssetKind kind, const std::string& target_tag,
                         std::string* error_out)>;

  UpdateCheckUi(std::string_view version, ConfigCenter& config,
                std::filesystem::path cache_dir,
                const slint::ComponentHandle<ui::MainWindow>& main,
                const slint::ComponentHandle<ui::MainWindow>& wall,
                std::function<bool(const std::string&)> open_url,
                InstallCallback on_install_ready = {});

  void StartAutomatic();
  void SetLanguage(int language);

 private:
  struct DownloadSharedState {
    std::atomic<bool> cancel{false};
    std::atomic<uint64_t> downloaded{0};
    std::atomic<uint64_t> total{0};
  };

  void Start(bool manual);
  void StartDownload();
  void CancelDownload();
  void Poll();
  void PollDownload();
  void Present();
  void OpenReleasePage();

  std::string version_;
  ConfigCenter& config_;
  std::filesystem::path cache_dir_;
  std::array<slint::ComponentHandle<ui::MainWindow>, 2> windows_;
  std::function<bool(const std::string&)> open_url_;
  InstallCallback on_install_ready_;
  std::future<CheckResult> pending_;
  std::chrono::steady_clock::time_point deadline_;
  std::optional<CheckResult> result_;
  std::future<DownloadResult> download_pending_;
  std::shared_ptr<DownloadSharedState> download_state_;
  std::optional<DownloadResult> download_result_;
  std::string install_error_;
  bool installing_ = false;
  int language_ = 1;
  bool manual_ = false;
  bool browser_failed_ = false;
  slint::Timer timer_;
  slint::Timer download_timer_;
};

}  // namespace updates
}  // namespace crossdesk

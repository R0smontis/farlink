#pragma once

#include <array>
#include <functional>
#include <future>
#include <optional>

#include "crossdesk_ui.h"
#include "release_check.h"

namespace crossdesk {

class ConfigCenter;

namespace updates {

class UpdateCheckUi {
 public:
  UpdateCheckUi(std::string_view version, ConfigCenter& config,
                const slint::ComponentHandle<ui::MainWindow>& main,
                const slint::ComponentHandle<ui::MainWindow>& wall,
                std::function<bool(const std::string&)> open_url);

  void StartAutomatic();
  void SetLanguage(int language);

 private:
  void Start(bool manual);
  void Poll();
  void Present();
  void OpenReleasePage();

  std::string version_;
  ConfigCenter& config_;
  std::array<slint::ComponentHandle<ui::MainWindow>, 2> windows_;
  std::function<bool(const std::string&)> open_url_;
  std::future<CheckResult> pending_;
  std::chrono::steady_clock::time_point deadline_;
  std::optional<CheckResult> result_;
  int language_ = 1;
  bool manual_ = false;
  bool browser_failed_ = false;
  slint::Timer timer_;
};

}  // namespace updates
}  // namespace crossdesk

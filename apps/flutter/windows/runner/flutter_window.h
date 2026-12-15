#ifndef RUNNER_FLUTTER_WINDOW_H_
#define RUNNER_FLUTTER_WINDOW_H_

#include <flutter/dart_project.h>
#include <flutter/flutter_view_controller.h>
#include <windows.h>
#include <shellapi.h>

#include <memory>

#include "farlink_native_plugin.h"
#include "win32_window.h"

// The main Flutter window and its background-host system tray lifecycle.
class FlutterWindow : public Win32Window {
 public:
  // Creates a new FlutterWindow hosting a Flutter view running |project|.
  explicit FlutterWindow(const flutter::DartProject& project,
                         bool start_hidden = false);
  virtual ~FlutterWindow();

 protected:
  // Win32Window:
  bool OnCreate() override;
  void OnDestroy() override;
  LRESULT MessageHandler(HWND window, UINT const message, WPARAM const wparam,
                         LPARAM const lparam) noexcept override;

 private:
  void AddTrayIcon();
  void RemoveTrayIcon();
  void ShowMainWindow();
  void ShowTrayMenu();
  void RequestQuit();

  NOTIFYICONDATAW tray_icon_{};
  bool tray_icon_added_ = false;
  bool allow_quit_ = false;
  bool start_hidden_ = false;

  // The project to run.
  flutter::DartProject project_;

  // The Flutter instance hosted by this window.
  std::unique_ptr<flutter::FlutterViewController> flutter_controller_;
  std::unique_ptr<FarlinkNativePlugin> farlink_native_plugin_;
};

#endif  // RUNNER_FLUTTER_WINDOW_H_

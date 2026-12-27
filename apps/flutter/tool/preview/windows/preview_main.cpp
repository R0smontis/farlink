// Separate UI-only host for the Flutter debug engine. No tray, core, elevation
// or single-instance handoff to an installed Farlink client.
#ifndef FARLINK_UI_PREVIEW
#error This entry point is only for the Farlink UI preview.
#endif

#include <flutter/dart_project.h>
#include <flutter/flutter_view_controller.h>
#include <windows.h>

#include <memory>
#include <string>

#include "farlink_native_plugin.h"
#include "flutter/generated_plugin_registrant.h"
#include "utils.h"
#include "win32_window.h"

namespace {
class PreviewWindow final : public Win32Window {
 public:
  explicit PreviewWindow(const flutter::DartProject& project)
      : project_(project) {}
  ~PreviewWindow() override { Destroy(); }

 protected:
  bool OnCreate() override {
    if (!Win32Window::OnCreate()) return false;
    const auto size = GetClientArea();
    view_ = std::make_unique<flutter::FlutterViewController>(
        size.right - size.left, size.bottom - size.top, project_);
    if (!view_->engine() || !view_->view()) return false;
    RegisterPlugins(view_->engine());
    const HWND child = view_->view()->GetNativeWindow();
    plugin_ = std::make_unique<FarlinkNativePlugin>(view_->engine(), child);
    SetChildContent(child);
    view_->engine()->SetNextFrameCallback([this]() { Show(); });
    view_->ForceRedraw();
    return true;
  }

  void OnDestroy() override {
    plugin_.reset();
    view_.reset();
    Win32Window::OnDestroy();
  }

  LRESULT MessageHandler(HWND hwnd, UINT message, WPARAM wparam,
                         LPARAM lparam) noexcept override {
    if (view_ && message != WM_DESTROY) {
      if (auto handled = view_->HandleTopLevelWindowProc(
              hwnd, message, wparam, lparam)) {
        return *handled;
      }
    }
    return Win32Window::MessageHandler(hwnd, message, wparam, lparam);
  }

 private:
  flutter::DartProject project_;
  std::unique_ptr<flutter::FlutterViewController> view_;
  std::unique_ptr<FarlinkNativePlugin> plugin_;
};
}  // namespace

int APIENTRY wWinMain(HINSTANCE, HINSTANCE, wchar_t*, int) {
  AttachConsole(ATTACH_PARENT_PROCESS);
  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  std::wstring filename(32768, L'\0');
  const auto len = GetModuleFileNameW(nullptr, filename.data(),
                                      static_cast<DWORD>(filename.size()));
  if (!len || len >= filename.size()) return EXIT_FAILURE;
  filename.resize(filename.find_last_of(L"\\/") + 1);
  flutter::DartProject project(filename + L"data");
  project.set_dart_entrypoint_arguments(GetCommandLineArguments());
  PreviewWindow window(project);
  if (!window.Create(L"Farlink UI Preview", {30, 30}, {920, 680})) {
    return EXIT_FAILURE;
  }
  window.SetQuitOnClose(true);
  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (SUCCEEDED(com)) CoUninitialize();
  return EXIT_SUCCESS;
}

#include "farlink_native_plugin.h"
#include "flutter_window.h"

#include <optional>

#include "flutter/generated_plugin_registrant.h"
#include "resource.h"

namespace {

constexpr UINT kTrayCallbackMessage = WM_APP + 101;
constexpr UINT kTrayIconId = 1;
constexpr UINT kTrayOpenCommand = 1;
constexpr UINT kTrayQuitCommand = 2;
const UINT kTaskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");
const UINT kShowMainMessage = RegisterWindowMessageW(L"FarlinkFlutterShowMain");
const UINT kQuitMessage = RegisterWindowMessageW(L"FarlinkFlutterQuit");

}  // namespace

FlutterWindow::FlutterWindow(const flutter::DartProject& project,
                             bool start_hidden)
    : start_hidden_(start_hidden), project_(project) {}

FlutterWindow::~FlutterWindow() {
  Destroy();
}

bool FlutterWindow::OnCreate() {
  if (!Win32Window::OnCreate()) {
    return false;
  }

  // A second ordinary launch must still be able to reveal the elevated tray
  // window. Only the parameterless show request crosses integrity levels.
  if (kShowMainMessage) {
    ChangeWindowMessageFilterEx(GetHandle(), kShowMainMessage, MSGFLT_ALLOW, nullptr);
  }

  RECT frame = GetClientArea();

  // The size here must match the window dimensions to avoid unnecessary surface
  // creation / destruction in the startup path.
  flutter_controller_ = std::make_unique<flutter::FlutterViewController>(
      frame.right - frame.left, frame.bottom - frame.top, project_);
  // Ensure that basic setup of the controller was successful.
  if (!flutter_controller_->engine() || !flutter_controller_->view()) {
    return false;
  }
  RegisterPlugins(flutter_controller_->engine());
  const auto view = flutter_controller_->view()->GetNativeWindow();
  farlink_native_plugin_ =
      std::make_unique<FarlinkNativePlugin>(flutter_controller_->engine(), view);
  SetChildContent(view);

  tray_icon_.cbSize = sizeof(tray_icon_);
  tray_icon_.hWnd = GetHandle();
  tray_icon_.uID = kTrayIconId;
  tray_icon_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
  tray_icon_.uCallbackMessage = kTrayCallbackMessage;
  tray_icon_.hIcon =
      LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP_ICON));
  lstrcpynW(tray_icon_.szTip, L"Farlink",
            static_cast<int>(ARRAYSIZE(tray_icon_.szTip)));
  AddTrayIcon();

  flutter_controller_->engine()->SetNextFrameCallback([&]() {
    if (!start_hidden_) {
      this->Show();
    }
  });

  // Flutter can complete the first frame before the "show window" callback is
  // registered. The following call ensures a frame is pending to ensure the
  // window is shown. It is a no-op if the first frame hasn't completed yet.
  flutter_controller_->ForceRedraw();

  return true;
}

void FlutterWindow::OnDestroy() {
  RemoveTrayIcon();
  farlink_native_plugin_.reset();
  if (flutter_controller_) {
    flutter_controller_ = nullptr;
  }

  Win32Window::OnDestroy();
}

void FlutterWindow::AddTrayIcon() {
  if (!allow_quit_ && !tray_icon_added_) {
    tray_icon_added_ = Shell_NotifyIconW(NIM_ADD, &tray_icon_) != FALSE;
  }
}

void FlutterWindow::RemoveTrayIcon() {
  if (tray_icon_added_) {
    Shell_NotifyIconW(NIM_DELETE, &tray_icon_);
    tray_icon_added_ = false;
  }
}

void FlutterWindow::ShowMainWindow() {
  const HWND hwnd = GetHandle();
  ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
  SetForegroundWindow(hwnd);
}

void FlutterWindow::ShowTrayMenu() {
  POINT cursor{};
  if (!GetCursorPos(&cursor)) {
    return;
  }
  const HMENU menu = CreatePopupMenu();
  if (!menu) {
    return;
  }
  AppendMenuW(menu, MF_STRING, kTrayOpenCommand, L"\u6253\u5f00 Farlink");
  AppendMenuW(menu, MF_STRING, kTrayQuitCommand, L"\u9000\u51fa Farlink");
  const HWND hwnd = GetHandle();
  SetForegroundWindow(hwnd);
  const UINT command = static_cast<UINT>(TrackPopupMenu(
      menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
      cursor.x, cursor.y, 0, hwnd, nullptr));
  PostMessageW(hwnd, WM_NULL, 0, 0);
  DestroyMenu(menu);
  if (command == kTrayOpenCommand) {
    ShowMainWindow();
  } else if (command == kTrayQuitCommand) {
    RequestQuit();
  }
}

void FlutterWindow::RequestQuit() {
  allow_quit_ = true;
  RemoveTrayIcon();
  DestroyWindow(GetHandle());
}

LRESULT
FlutterWindow::MessageHandler(HWND hwnd, UINT const message,
                              WPARAM const wparam,
                              LPARAM const lparam) noexcept {
  if (kShowMainMessage && message == kShowMainMessage) {
    ShowMainWindow();
    return 0;
  }
  if (kQuitMessage && message == kQuitMessage) {
    RequestQuit();
    return 0;
  }
  if (kTaskbarCreatedMessage && message == kTaskbarCreatedMessage) {
    tray_icon_added_ = false;
    AddTrayIcon();
    return 0;
  }
  switch (message) {
    case WM_CLOSE:
      if (allow_quit_) {
        RequestQuit();
      } else {
        AddTrayIcon();
        ShowWindow(hwnd, SW_HIDE);
      }
      return 0;
    case WM_QUERYENDSESSION:
      return TRUE;
    case WM_ENDSESSION:
      if (wparam != FALSE) {
        RequestQuit();
      }
      return 0;
    case WM_DESTROY:
      // Destruction must reach the base lifecycle even if a plugin handles it.
      return Win32Window::MessageHandler(hwnd, message, wparam, lparam);
    case kTrayCallbackMessage:
      switch (lparam) {
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
          ShowMainWindow();
          break;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
          ShowTrayMenu();
          break;
      }
      return 0;
  }

  // Give Flutter, including plugins, an opportunity to handle window messages.
  if (flutter_controller_) {
    std::optional<LRESULT> result =
        flutter_controller_->HandleTopLevelWindowProc(hwnd, message, wparam,
                                                      lparam);
    if (result) {
      return *result;
    }
  }

  switch (message) {
    case WM_FONTCHANGE:
      flutter_controller_->engine()->ReloadSystemFonts();
      break;
  }

  return Win32Window::MessageHandler(hwnd, message, wparam, lparam);
}

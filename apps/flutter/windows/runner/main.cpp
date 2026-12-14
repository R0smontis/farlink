#include <flutter/dart_project.h>
#include <flutter/flutter_view_controller.h>
#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "flutter_window.h"
#include "platform/windows/executable_path.h"
#include "utils.h"
#include "windows_input_startup.h"

int APIENTRY wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE prev,
                      _In_ wchar_t *command_line, _In_ int show_command) {
  std::vector<std::string> command_line_arguments = GetCommandLineArguments();
  const bool handoff = std::find(command_line_arguments.begin(),
      command_line_arguments.end(), "--elevated-relaunch") != command_line_arguments.end();
  // Keep ownership across UAC. Only the relaunch waits for the original GUI
  // to give up its lease, so a cancelled prompt cannot lose the instance.
  const HANDLE mutex = CreateMutexExW(nullptr, farlink::kSingleInstanceMutex,
                                      0, SYNCHRONIZE);
  if (!mutex) return EXIT_FAILURE;
  const DWORD acquired = WaitForSingleObject(mutex, handoff ? 30000 : 0);
  if (acquired != WAIT_OBJECT_0 && acquired != WAIT_ABANDONED) {
    CloseHandle(mutex);
    if (acquired != WAIT_TIMEOUT) return EXIT_FAILURE;
    const UINT show_main_message = RegisterWindowMessageW(L"FarlinkFlutterShowMain");
    const HWND existing =
        FindWindowW(L"FLUTTER_RUNNER_WIN32_WINDOW", L"Farlink");
    if (existing) {
      DWORD process_id = 0;
      GetWindowThreadProcessId(existing, &process_id);
      AllowSetForegroundWindow(process_id);
    }
    if (show_main_message) {
      PostMessageW(existing ? existing : HWND_BROADCAST, show_main_message, 0, 0);
    }
    return EXIT_SUCCESS;
  }

  const auto release = [](HANDLE handle) {
    ReleaseMutex(handle);
    CloseHandle(handle);
  };
  const std::unique_ptr<void, decltype(release)> instance_mutex(mutex, release);
  const std::wstring executable = crossdesk::platform::CurrentExecutablePath();
  if (executable.empty()) return EXIT_FAILURE;

  // Attach to console when present (e.g., 'flutter run') or create a
  // new console when running with a debugger.
  if (!::AttachConsole(ATTACH_PARENT_PROCESS) && ::IsDebuggerPresent()) {
    CreateAndAttachConsole();
  }

  // Initialize COM, so that it is available for use in the library and/or
  // plugins.
  const HRESULT com = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (!farlink::PrepareWindowsInput(executable, command_line, command_line_arguments)) {
    if (SUCCEEDED(com)) ::CoUninitialize();
    return EXIT_SUCCESS;
  }

  // Login Items can launch with a different working directory from the app.
  std::wstring data = executable;
  data.resize(data.find_last_of(L"\\/") + 1);
  data += L"data";
  flutter::DartProject project(data);

  project.set_dart_entrypoint_arguments(std::move(command_line_arguments));

  FlutterWindow window(project);
  Win32Window::Point origin(10, 10);
  Win32Window::Size size(1280, 720);
  if (!window.Create(L"Farlink", origin, size)) {
    if (SUCCEEDED(com)) ::CoUninitialize();
    return EXIT_FAILURE;
  }
  window.SetQuitOnClose(true);

  ::MSG msg;
  while (::GetMessage(&msg, nullptr, 0, 0)) {
    ::TranslateMessage(&msg);
    ::DispatchMessage(&msg);
  }

  if (SUCCEEDED(com)) ::CoUninitialize();
  return EXIT_SUCCESS;
}

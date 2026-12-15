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

namespace {

struct FarlinkCoreOpaque;
using CoreCreateFn = FarlinkCoreOpaque* (*)(const char*);
using CoreStartFn = int32_t (*)(FarlinkCoreOpaque*);
using CoreTickFn = void (*)(FarlinkCoreOpaque*, int32_t);
using CoreDestroyFn = void (*)(FarlinkCoreOpaque*);

std::wstring Utf8ToWide(const std::string& utf8) {
  if (utf8.empty()) return {};
  const int count = MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                        static_cast<int>(utf8.size()), nullptr, 0);
  if (count <= 0) return {};
  std::wstring wide(static_cast<size_t>(count), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                      wide.data(), count);
  return wide;
}

int RunHeadlessUnattendedHost(const std::wstring& executable,
                              const std::string& stop_event_name,
                              const std::string& lifetime_mutex_name) {
  const std::wstring stop_name = Utf8ToWide(stop_event_name);
  const std::wstring lifetime_name = Utf8ToWide(lifetime_mutex_name);
  if (stop_name.empty()) return EXIT_FAILURE;

  HANDLE stop_event = OpenEventW(SYNCHRONIZE, FALSE, stop_name.c_str());
  if (!stop_event) return EXIT_FAILURE;
  HANDLE lifetime_mutex =
      lifetime_name.empty()
          ? nullptr
          : OpenMutexW(SYNCHRONIZE, FALSE, lifetime_name.c_str());

  // Signal farlink_core to run with the machine shared unattended identity.
  SetEnvironmentVariableW(L"FARLINK_UNATTENDED_HOST", L"1");

  std::wstring dll_path = executable;
  const size_t slash = dll_path.find_last_of(L"\\/");
  if (slash != std::wstring::npos) {
    dll_path.resize(slash + 1);
  } else {
    dll_path.clear();
  }
  dll_path += L"farlink_core.dll";

  HMODULE core_dll = LoadLibraryW(dll_path.c_str());
  if (!core_dll) {
    if (lifetime_mutex) CloseHandle(lifetime_mutex);
    CloseHandle(stop_event);
    return EXIT_FAILURE;
  }

  const auto create_fn = reinterpret_cast<CoreCreateFn>(
      GetProcAddress(core_dll, "farlink_core_create"));
  const auto start_fn = reinterpret_cast<CoreStartFn>(
      GetProcAddress(core_dll, "farlink_core_start"));
  const auto tick_fn = reinterpret_cast<CoreTickFn>(
      GetProcAddress(core_dll, "farlink_core_tick"));
  const auto destroy_fn = reinterpret_cast<CoreDestroyFn>(
      GetProcAddress(core_dll, "farlink_core_destroy"));

  int exit_code = EXIT_FAILURE;
  if (create_fn && start_fn && tick_fn && destroy_fn) {
    if (FarlinkCoreOpaque* core = create_fn("unattended")) {
      if (start_fn(core) == 0) {
        exit_code = EXIT_SUCCESS;
        HANDLE wait_handles[2] = {stop_event, lifetime_mutex};
        const DWORD wait_count = lifetime_mutex ? 2 : 1;
        while (true) {
          tick_fn(core, 0);
          const DWORD waited =
              WaitForMultipleObjects(wait_count, wait_handles, FALSE, 50);
          if (waited == WAIT_OBJECT_0 ||
              (wait_count == 2 &&
               (waited == WAIT_OBJECT_0 + 1 ||
                waited == WAIT_ABANDONED_0 + 1))) {
            if (lifetime_mutex &&
                (waited == WAIT_OBJECT_0 + 1 ||
                 waited == WAIT_ABANDONED_0 + 1)) {
              ReleaseMutex(lifetime_mutex);
            }
            break;
          }
          if (waited == WAIT_FAILED) break;
        }
      }
      destroy_fn(core);
    }
  }

  FreeLibrary(core_dll);
  if (lifetime_mutex) CloseHandle(lifetime_mutex);
  CloseHandle(stop_event);
  return exit_code;
}

}  // namespace

int APIENTRY wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE prev,
                      _In_ wchar_t *command_line, _In_ int show_command) {
  std::vector<std::string> command_line_arguments = GetCommandLineArguments();
  const std::wstring early_executable =
      crossdesk::platform::CurrentExecutablePath();
  for (size_t i = 0; i < command_line_arguments.size(); ++i) {
    if (command_line_arguments[i] == "--unattended-host" &&
        i + 2 < command_line_arguments.size()) {
      if (early_executable.empty()) return EXIT_FAILURE;
      const HRESULT com = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
      const int rc = RunHeadlessUnattendedHost(
          early_executable, command_line_arguments[i + 1],
          command_line_arguments[i + 2]);
      if (SUCCEEDED(com)) ::CoUninitialize();
      return rc;
    }
  }
  const bool start_hidden =
      std::find(command_line_arguments.begin(), command_line_arguments.end(),
                "--autostart") != command_line_arguments.end();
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

  FlutterWindow window(project, start_hidden);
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

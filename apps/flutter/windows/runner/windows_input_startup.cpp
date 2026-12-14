#include "windows_input_startup.h"

#include <shellapi.h>

#include <algorithm>
#include <filesystem>
#include <string_view>

#include "platform/windows/service/input_service_security.h"
#include "platform/windows/service/input_startup_policy.h"
#include "platform/windows/service/named_pipe_deadline.h"
#include "resource.h"

namespace farlink {
namespace {

using namespace crossdesk;
constexpr wchar_t kPromptKey[] = L"Software\\Farlink\\Input";
constexpr wchar_t kPromptValue[] = L"LastElevationPrompt";
constexpr wchar_t kDeclinedCopy[] = L"DeclinedPortableExecutable";

void LogStartup(const wchar_t* message, DWORD error = ERROR_SUCCESS) {
  const auto line = std::wstring(L"Farlink input: ") + message +
                    L" (Windows code " + std::to_wstring(error) + L")\n";
  OutputDebugStringW(line.c_str());
}

uint64_t CurrentTimeStamp() {
  FILETIME value{};
  GetSystemTimeAsFileTime(&value);
  return (uint64_t{value.dwHighDateTime} << 32) | value.dwLowDateTime;
}

bool PromptSuppressed() {
  uint64_t last = 0;
  DWORD size = sizeof(last);
  return RegGetValueW(HKEY_CURRENT_USER, kPromptKey, kPromptValue,
                      RRF_RT_REG_QWORD, nullptr, &last, &size) == ERROR_SUCCESS &&
         input_startup::RecentlyPrompted(CurrentTimeStamp(), last);
}

void RecordPrompt(uint64_t timestamp) {
  const auto result = RegSetKeyValueW(HKEY_CURRENT_USER, kPromptKey, kPromptValue,
      REG_QWORD, &timestamp, sizeof(timestamp));
  if (result != ERROR_SUCCESS)
    LogStartup(L"cannot save elevation cooldown", static_cast<DWORD>(result));
}

bool DeclinedPortableCopy(const std::wstring& executable) {
  std::wstring saved(executable.size() + 1, L'\0');
  DWORD size = static_cast<DWORD>(saved.size() * sizeof(wchar_t));
  return RegGetValueW(HKEY_CURRENT_USER, kPromptKey, kDeclinedCopy, RRF_RT_REG_SZ,
                      nullptr, saved.data(), &size) == ERROR_SUCCESS &&
         CompareStringOrdinal(executable.c_str(), -1, saved.c_str(), -1, TRUE) == CSTR_EQUAL;
}

void DeclinePortableCopy(const std::wstring& executable) {
  const auto result = RegSetKeyValueW(HKEY_CURRENT_USER, kPromptKey, kDeclinedCopy,
      REG_SZ, executable.c_str(), static_cast<DWORD>((executable.size() + 1) * sizeof(wchar_t)));
  if (result != ERROR_SUCCESS)
    LogStartup(L"cannot save portable elevation preference", static_cast<DWORD>(result));
}

bool OfferSessionElevation() {
  wchar_t message[512]{};
  return LoadStringW(GetModuleHandleW(nullptr), IDS_PORTABLE_ELEVATION, message,
                     static_cast<int>(ARRAYSIZE(message))) != 0 &&
         MessageBoxW(nullptr, message, platform::kMachineAppNameWide,
                     MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MB_SETFOREGROUND) == IDYES;
}

bool RegisteredServiceMatches(SC_HANDLE service, const std::filesystem::path& executable) {
  alignas(QUERY_SERVICE_CONFIGW) BYTE buffer[8192]{};
  DWORD bytes = 0;
  auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer);
  if (!QueryServiceConfigW(service, config, sizeof(buffer), &bytes) ||
      config->dwServiceType != SERVICE_WIN32_OWN_PROCESS ||
      config->dwStartType == SERVICE_DISABLED || !config->lpBinaryPathName ||
      !config->lpServiceStartName || _wcsicmp(config->lpServiceStartName, L"LocalSystem"))
    return false;
  const std::wstring command = L"\"" + executable.wstring() + L"\" --service";
  return _wcsicmp(config->lpBinaryPathName, command.c_str()) == 0;
}

bool InputPipeReady(DWORD pid) {
  if (!pid) return false;
  // The SCM can report RUNNING before the IPC thread creates its pipe. Give
  // only that startup race a grace period. A rejection is already final.
  const auto deadline = GetTickCount64() + 1000;
  std::vector<uint8_t> reply;
  std::string error;
  DWORD code = ERROR_SUCCESS;
  while (const DWORD remaining = pipe_deadline_detail::Remaining(deadline)) {
    if (QueryNamedPipeWithDeadline(kCrossDeskServicePipeName, "ping-input", remaining,
                                   &reply, &error, &code, pid)) {
      return !reply.empty() &&
             std::string_view(reinterpret_cast<const char*>(reply.data()), reply.size()) ==
                 R"({"ok":true,"reply":"pong"})";
    }
    if (code != ERROR_FILE_NOT_FOUND || error != "pipe_unavailable") break;
    Sleep(50);
  }
  return false;
}

bool EnsureExistingService() {
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!manager) return false;
  SC_HANDLE service = OpenServiceW(manager, kCrossDeskServiceName,
                                   SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG);
  if (!service) {
    CloseServiceHandle(manager);
    return false;
  }
  const auto service_path = platform::InstalledFarlinkDirectory() /
                            input_service::kServiceExecutable;
  if (!RegisteredServiceMatches(service, service_path)) {
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return false;
  }
  // Setup grants SERVICE_START to authenticated users. A stopped service
  // normally needs no consent, including after Windows has just started.
  const auto deadline = GetTickCount64() + 5000;
  bool started = false;
  bool ready = false;
  do {
    SERVICE_STATUS_PROCESS status{};
    DWORD bytes = 0;
    if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
                             reinterpret_cast<LPBYTE>(&status), sizeof(status),
                             &bytes)) break;
    if (status.dwCurrentState == SERVICE_RUNNING) {
      ready = InputPipeReady(status.dwProcessId);
      break;
    } else if (status.dwCurrentState == SERVICE_STOPPED && !started) {
      if (!input_service::ProtectedServicePair(service_path)) break;
      SC_HANDLE starter = OpenServiceW(manager, kCrossDeskServiceName, SERVICE_START);
      if (!starter) break;
      started = StartServiceW(starter, 0, nullptr) ||
                GetLastError() == ERROR_SERVICE_ALREADY_RUNNING;
      CloseServiceHandle(starter);
      if (!started) break;
    } else if (status.dwCurrentState != SERVICE_START_PENDING &&
               status.dwCurrentState != SERVICE_STOP_PENDING) {
      break;
    }
    Sleep(50);
  } while (GetTickCount64() < deadline);
  CloseServiceHandle(service);
  CloseServiceHandle(manager);
  return ready;
}

}  // namespace

bool PrepareWindowsInput(const std::wstring& executable, const wchar_t* arguments,
                         std::vector<std::string>& dart_arguments) {
  using namespace crossdesk;
  bool skip = false;
  dart_arguments.erase(std::remove_if(dart_arguments.begin(), dart_arguments.end(),
      [&](const std::string& arg) {
        if (!input_startup::SkipPrompt(arg)) return false;
        skip = true;
        return arg != "--windows-daemon";
      }), dart_arguments.end());
  const auto directory = std::filesystem::path(executable).parent_path();
  const auto service = directory / input_service::kServiceExecutable;
  const bool elevated = input_service::AdministratorProcess();
  const bool suppressed = skip || (!elevated && PromptSuppressed());
  const auto action = input_startup::Decide(elevated, suppressed, EnsureExistingService,
      [&] { return input_service::ProtectedServicePair(service); });
  if (action == input_startup::Action::run_normally) {
    if (suppressed) LogStartup(L"automatic elevation suppressed");
    return true;
  }

  const bool portable = action == input_startup::Action::offer_session_elevation;
  if (portable && DeclinedPortableCopy(executable)) {
    LogStartup(L"portable elevation previously declined");
    return true;
  }
  RecordPrompt(CurrentTimeStamp());
  std::wstring parameters;
  if (portable) {
    if (!OfferSessionElevation()) {
      DeclinePortableCopy(executable);
      LogStartup(L"portable elevation declined, continuing normally");
      return true;
    }
    // wWinMain supplies the original Unicode argument tail, including quotes.
    parameters = L"--elevated-relaunch";
    if (arguments && *arguments) {
      parameters += L' ';
      parameters += arguments;
    }
  } else {
    parameters = L"--bootstrap-service";
  }
  SHELLEXECUTEINFOW request{};
  request.cbSize = sizeof(request);
  request.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  request.lpVerb = L"runas";
  request.lpFile = portable ? executable.c_str() : service.c_str();
  request.lpParameters = parameters.c_str();
  request.lpDirectory = directory.c_str();
  request.nShow = portable ? SW_SHOWNORMAL : SW_HIDE;
  if (!ShellExecuteExW(&request)) {
    const DWORD error = GetLastError();
    if (portable && error == ERROR_CANCELLED) DeclinePortableCopy(executable);
    LogStartup(error == ERROR_CANCELLED ? L"elevation declined, continuing normally"
                                        : L"elevation failed, continuing normally", error);
    return true;
  }
  if (portable) {
    if (request.hProcess) CloseHandle(request.hProcess);
    return false;
  }
  DWORD result = ERROR_PROCESS_ABORTED;
  if (request.hProcess) {
    const DWORD wait = WaitForSingleObject(request.hProcess, 35000);
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(request.hProcess, &result);
    else result = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
    CloseHandle(request.hProcess);
  }
  if (result == ERROR_SUCCESS && InputPipeReady(input_service::RunningServicePid())) {
    RecordPrompt(0);
    LogStartup(L"Windows input service ready");
  } else {
    LogStartup(L"input service unavailable, continuing normally",
               result ? result : ERROR_NOT_READY);
  }
  return true;
}

}  // namespace farlink

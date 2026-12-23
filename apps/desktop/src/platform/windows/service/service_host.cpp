#include "service_host.h"

#include <Aclapi.h>
#include <TlHelp32.h>
#include <Userenv.h>
#include <WtsApi32.h>
#include <d3dkmthk.h>
#include <sddl.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>
#include <thread>

#include "input_service_security.h"
#include "../virtual_display/mttvdd_display.h"
#include "../virtual_keyboard/virtual_keyboard.h"
#include "../virtual_touchpad/service_device.h"
#include "interactive_state.h"
#include "interactive_desktop.h"
#include "desktop_transition_policy.h"
#include "named_pipe_deadline.h"
#include "path_manager.h"
#include "platform/machine_identity.h"
#include "rd_log.h"
#include "session_helper_shared.h"
#include "secure_text_input.h"
#include "unattended_config.h"
#include "unattended_policy.h"
#include "shared_identity.h"
#include "rdp_session_handoff.h"

namespace crossdesk {

namespace {

using Json = nlohmann::json;

constexpr char kSecureDesktopKeyboardIpcCommandPrefix[] = "secure-input-key:";
constexpr char kSecureDesktopMouseIpcCommandPrefix[] = "secure-input-mouse:";
constexpr char kProvisionMttVddPrefix[] = "PROVISION_MTTVDD:";
constexpr char kGpuClassHighCommand[] = "gpu-class-high";
constexpr char kGpuClassRealtimeCommand[] = "gpu-class-realtime";
constexpr char kPadPrefix[] = "precision-pad:";
constexpr char kVirtualKeyboardPrefix[] = "virtual-keyboard:";
constexpr DWORD kCrossDeskClientMonitorIntervalMs = 1000;
constexpr ULONGLONG kSasSecureDesktopGraceMs = 15000;
constexpr ULONGLONG kUserDesktopInputIdleMs = 5000;

using SendSasFunction = VOID(WINAPI*)(BOOL);

// gdi32 exports the D3DKMT entry points, but not every import library lists them.
template <typename Function>
Function GdiFunction(const char* name) {
  const HMODULE gdi = LoadLibraryW(L"gdi32.dll");
  return gdi ? reinterpret_cast<Function>(GetProcAddress(gdi, name)) : nullptr;
}

bool SetGpuSchedulingClass(HANDLE process, bool realtime) {
  using Set = NTSTATUS(APIENTRY*)(HANDLE, D3DKMT_SCHEDULINGPRIORITYCLASS);
  const auto set = GdiFunction<Set>("D3DKMTSetProcessSchedulingPriorityClass");
  if (!set) return false;
  // Present in an elevated or service token, but not always enabled.
  HANDLE token = nullptr;
  if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(nullptr, SE_INC_BASE_PRIORITY_NAME, &privileges.Privileges[0].Luid))
      AdjustTokenPrivileges(token, FALSE, &privileges, 0, nullptr, nullptr);
    CloseHandle(token);
  }
  return set(process, realtime ? D3DKMT_SCHEDULINGPRIORITYCLASS_REALTIME
                               : D3DKMT_SCHEDULINGPRIORITYCLASS_HIGH) >= 0;
}

// Hardware-accelerated GPU scheduling moves the queue into the driver.
bool HardwareGpuScheduling(const LUID& adapter) {
  using Open = NTSTATUS(APIENTRY*)(D3DKMT_OPENADAPTERFROMLUID*);
  using Query = NTSTATUS(APIENTRY*)(const D3DKMT_QUERYADAPTERINFO*);
  using Close = NTSTATUS(APIENTRY*)(const D3DKMT_CLOSEADAPTER*);
  const auto open = GdiFunction<Open>("D3DKMTOpenAdapterFromLuid");
  const auto query = GdiFunction<Query>("D3DKMTQueryAdapterInfo");
  const auto close = GdiFunction<Close>("D3DKMTCloseAdapter");
  D3DKMT_OPENADAPTERFROMLUID opened{};
  opened.AdapterLuid = adapter;
  if (!open || !query || !close || open(&opened) < 0) return false;
  D3DKMT_WDDM_2_7_CAPS caps{};
  D3DKMT_QUERYADAPTERINFO info{};
  info.hAdapter = opened.hAdapter;
  info.Type = KMTQAITYPE_WDDM_2_7_CAPS;
  info.pPrivateDriverData = &caps;
  info.PrivateDriverDataSize = sizeof(caps);
  const bool enabled = query(&info) >= 0 && caps.HwSchEnabled;
  D3DKMT_CLOSEADAPTER closing{};
  closing.hAdapter = opened.hAdapter;
  close(&closing);
  return enabled;
}

struct SasResult {
  bool success = false;
  DWORD error_code = 0;
  std::string error;
};

struct InputDesktopInfo {
  bool available = false;
  DWORD error_code = 0;
  std::string name;
};

struct SecureDesktopMouseRequest {
  int x = 0;
  int y = 0;
  int wheel = 0;
  int flag = 0;
  int wheel_units = 0;
  bool has_wheel_units = false;
};

struct ScopedEnvironmentBlock {
  ~ScopedEnvironmentBlock() {
    if (environment != nullptr) {
      DestroyEnvironmentBlock(environment);
    }
  }

  LPVOID environment = nullptr;
};

std::wstring Utf8ToWide(const std::string& value);
std::string WideToUtf8(const std::wstring& value);

std::wstring GetCurrentExecutablePathW() {
  wchar_t path[MAX_PATH] = {0};
  DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return L"";
  }
  return std::wstring(path, length);
}

std::wstring QuoteWindowsArgument(const std::wstring& value) {
  std::wstring escaped = L"\"";
  for (wchar_t character : value) {
    if (character == L'\"') {
      escaped += L"\\\"";
      continue;
    }
    escaped += character;
  }
  escaped += L"\"";
  return escaped;
}

void InitializeServiceLogger() {
  static std::once_flag once_flag;
  std::call_once(once_flag, []() {
    PathManager path_manager(platform::kMachineAppName);
    std::filesystem::path log_path = path_manager.GetLogPath() / "service";
    if (!log_path.empty() && path_manager.CreateDirectories(log_path)) {
      InitLogger(log_path.string());
      return;
    }
    InitLogger("logs/service");
  });
}

std::string EscapeJsonString(const std::string& value) {
  std::string escaped;
  escaped.reserve(value.size());
  for (char character : value) {
    switch (character) {
      case '\\':
        escaped += "\\\\";
        break;
      case '"':
        escaped += "\\\"";
        break;
      case '\b':
        escaped += "\\b";
        break;
      case '\f':
        escaped += "\\f";
        break;
      case '\n':
        escaped += "\\n";
        break;
      case '\r':
        escaped += "\\r";
        break;
      case '\t':
        escaped += "\\t";
        break;
      default:
        escaped += character;
        break;
    }
  }
  return escaped;
}

std::string Trim(const std::string& value) {
  size_t begin = 0;
  while (begin < value.size() &&
         std::isspace(static_cast<unsigned char>(value[begin])) != 0) {
    ++begin;
  }

  size_t end = value.size();
  while (end > begin &&
         std::isspace(static_cast<unsigned char>(value[end - 1])) != 0) {
    --end;
  }

  return value.substr(begin, end - begin);
}

std::string ToLower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char character) {
                   return static_cast<char>(std::tolower(character));
                 });
  return value;
}

std::string BuildErrorJson(const char* error, DWORD error_code = 0) {
  std::ostringstream stream;
  stream << "{\"ok\":false,\"error\":\"" << error << "\"";
  if (error_code != 0) {
    stream << ",\"code\":" << error_code;
  }
  stream << "}";
  return stream.str();
}

bool GrantCrossDeskServiceStartAccessToAuthenticatedUsers(SC_HANDLE service) {
  if (service == nullptr) {
    return false;
  }

  PACL existing_dacl = nullptr;
  PACL updated_dacl = nullptr;
  PSECURITY_DESCRIPTOR security_descriptor = nullptr;
  DWORD error =
      GetSecurityInfo(service, SE_SERVICE, DACL_SECURITY_INFORMATION, nullptr,
                      nullptr, &existing_dacl, nullptr, &security_descriptor);
  if (error != ERROR_SUCCESS) {
    LOG_ERROR("GetSecurityInfo failed, error={}", error);
    return false;
  }

  BYTE sid_buffer[SECURITY_MAX_SID_SIZE] = {0};
  DWORD sid_size = sizeof(sid_buffer);
  if (!CreateWellKnownSid(WinAuthenticatedUserSid, nullptr, sid_buffer,
                          &sid_size)) {
    error = GetLastError();
    LOG_ERROR("CreateWellKnownSid failed, error={}", error);
    LocalFree(security_descriptor);
    return false;
  }

  EXPLICIT_ACCESSW access{};
  access.grfAccessPermissions =
      SERVICE_START | SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG;
  access.grfAccessMode = SET_ACCESS;
  access.grfInheritance = NO_INHERITANCE;
  access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
  access.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
  access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid_buffer);

  error = SetEntriesInAclW(1, &access, existing_dacl, &updated_dacl);
  if (error != ERROR_SUCCESS) {
    LOG_ERROR("SetEntriesInAclW failed, error={}", error);
    LocalFree(security_descriptor);
    return false;
  }

  error = SetSecurityInfo(service, SE_SERVICE, DACL_SECURITY_INFORMATION,
                          nullptr, nullptr, updated_dacl, nullptr);
  if (error != ERROR_SUCCESS) {
    LOG_ERROR("SetSecurityInfo failed, error={}", error);
    LocalFree(updated_dacl);
    LocalFree(security_descriptor);
    return false;
  }

  LocalFree(updated_dacl);
  LocalFree(security_descriptor);
  return true;
}

std::string QueryNamedPipeMessage(const std::wstring& pipe_name,
                                  const std::string& command,
                                  DWORD timeout_ms, DWORD expected_pid) {
  std::vector<uint8_t> response;
  std::string error;
  DWORD code = ERROR_SUCCESS;
  if (!QueryNamedPipeWithDeadline(pipe_name, command, timeout_ms,
                                  &response, &error, &code, expected_pid)) {
    return BuildErrorJson(error.c_str(), code);
  }
  return std::string(response.begin(), response.end());
}

std::string BuildSecureDesktopKeyboardIpcCommand(int key_code, bool is_down,
                                                 uint32_t scan_code,
                                                 bool extended) {
  std::ostringstream stream;
  stream << kSecureDesktopKeyboardIpcCommandPrefix << key_code << ":"
         << (is_down ? 1 : 0) << ":" << scan_code << ":" << (extended ? 1 : 0);
  return stream.str();
}

std::string BuildSecureDesktopMouseIpcCommand(int x, int y, int wheel,
                                              int flag) {
  std::ostringstream stream;
  stream << kSecureDesktopMouseIpcCommandPrefix << x << ":" << y << ":" << wheel
         << ":" << flag;
  return stream.str();
}
std::string BuildSecureDesktopMouseIpcCommandWithWheelUnits(int x, int y,
                                                             int wheel,
                                                             int flag,
                                                             int wheel_units) {
  return BuildSecureDesktopMouseIpcCommand(x, y, wheel, flag) +
         ":wheel_units=" + std::to_string(wheel_units);
}

std::string BuildSecureInputHelperKeyboardCommand(
    int key_code, bool is_down, uint32_t scan_code, bool extended,
    const std::string& interactive_stage,
    const std::string& interactive_desktop) {
  std::ostringstream stream;
  stream << kCrossDeskSecureInputKeyboardCommandPrefix << key_code << ":"
         << (is_down ? 1 : 0) << ":" << scan_code << ":" << (extended ? 1 : 0);
  if (!interactive_stage.empty()) {
    stream << ":" << interactive_stage;
    if (!interactive_desktop.empty()) {
      stream << ":" << interactive_desktop;
    }
  }
  return stream.str();
}

std::string BuildSecureInputHelperMouseCommand(
    int x, int y, int wheel, int flag, int wheel_units,
    bool has_wheel_units, const std::string& interactive_stage,
    const std::string& interactive_desktop) {
  std::ostringstream stream;
  stream << kCrossDeskSecureInputMouseCommandPrefix << x << ":" << y << ":"
         << wheel << ":" << flag;
  if (has_wheel_units) stream << ":wheel_units=" << wheel_units;
  if (!interactive_stage.empty()) {
    stream << ":" << interactive_stage;
    if (!interactive_desktop.empty()) {
      stream << ":" << interactive_desktop;
    }
  }
  return stream.str();
}

bool ParseSecureDesktopKeyboardIpcCommand(const std::string& command,
                                          int* key_code_out, bool* is_down_out,
                                          uint32_t* scan_code_out,
                                          bool* extended_out) {
  if (key_code_out == nullptr || is_down_out == nullptr ||
      scan_code_out == nullptr || extended_out == nullptr) {
    return false;
  }

  *scan_code_out = 0;
  *extended_out = false;

  if (command.rfind(kSecureDesktopKeyboardIpcCommandPrefix, 0) != 0) {
    return false;
  }

  const size_t key_begin = sizeof(kSecureDesktopKeyboardIpcCommandPrefix) - 1;
  const size_t separator = command.find(':', key_begin);
  if (separator == std::string::npos) {
    return false;
  }

  try {
    *key_code_out = std::stoi(command.substr(key_begin, separator - key_begin));
  } catch (...) {
    return false;
  }

  const size_t scan_separator = command.find(':', separator + 1);
  const std::string state =
      scan_separator == std::string::npos
          ? command.substr(separator + 1)
          : command.substr(separator + 1, scan_separator - separator - 1);
  if (state == "1" || state == "down") {
    *is_down_out = true;
  } else if (state == "0" || state == "up") {
    *is_down_out = false;
  } else {
    return false;
  }

  if (scan_separator == std::string::npos) {
    return true;
  }

  const size_t extended_separator = command.find(':', scan_separator + 1);
  const std::string scan_code_str =
      extended_separator == std::string::npos
          ? command.substr(scan_separator + 1)
          : command.substr(scan_separator + 1,
                           extended_separator - scan_separator - 1);
  try {
    *scan_code_out = static_cast<uint32_t>(std::stoul(scan_code_str));
  } catch (...) {
    return false;
  }

  if (extended_separator == std::string::npos) {
    return true;
  }

  const std::string extended_str = command.substr(extended_separator + 1);
  if (extended_str == "1" || extended_str == "true") {
    *extended_out = true;
    return true;
  }
  if (extended_str == "0" || extended_str == "false") {
    *extended_out = false;
    return true;
  }
  return false;
}

bool ParseSecureDesktopMouseIpcCommand(const std::string& command,
                                       SecureDesktopMouseRequest* request_out) {
  if (request_out == nullptr) {
    return false;
  }

  if (command.rfind(kSecureDesktopMouseIpcCommandPrefix, 0) != 0) {
    return false;
  }

  const size_t x_begin = sizeof(kSecureDesktopMouseIpcCommandPrefix) - 1;
  size_t separator = command.find(':', x_begin);
  if (separator == std::string::npos) {
    return false;
  }

  try {
    request_out->x = std::stoi(command.substr(x_begin, separator - x_begin));
  } catch (...) {
    return false;
  }

  const size_t y_begin = separator + 1;
  separator = command.find(':', y_begin);
  if (separator == std::string::npos) {
    return false;
  }

  try {
    request_out->y = std::stoi(command.substr(y_begin, separator - y_begin));
  } catch (...) {
    return false;
  }

  const size_t wheel_begin = separator + 1;
  separator = command.find(':', wheel_begin);
  if (separator == std::string::npos) {
    return false;
  }

  try {
    request_out->wheel =
        std::stoi(command.substr(wheel_begin, separator - wheel_begin));
    const size_t flag_begin = separator + 1;
    const size_t extension_separator = command.find(':', flag_begin);
    request_out->flag = std::stoi(
        extension_separator == std::string::npos
            ? command.substr(flag_begin)
            : command.substr(flag_begin, extension_separator - flag_begin));
    request_out->has_wheel_units = false;
    if (extension_separator != std::string::npos) {
      constexpr char kWheelUnitsPrefix[] = "wheel_units=";
      const std::string extension = command.substr(extension_separator + 1);
      if (extension.rfind(kWheelUnitsPrefix, 0) != 0) return false;
      request_out->wheel_units =
          std::stoi(extension.substr(sizeof(kWheelUnitsPrefix) - 1));
      request_out->has_wheel_units = true;
    }
  } catch (...) {
    return false;
  }

  return true;
}

bool CreateSessionSystemToken(DWORD session_id, HANDLE* token_out,
                              DWORD* error_code_out = nullptr) {
  if (token_out == nullptr) {
    return false;
  }

  *token_out = nullptr;
  if (error_code_out != nullptr) {
    *error_code_out = 0;
  }

  HANDLE process_token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(),
                        TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_QUERY |
                            TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID,
                        &process_token)) {
    if (error_code_out != nullptr) {
      *error_code_out = GetLastError();
    }
    return false;
  }

  HANDLE primary_token = nullptr;
  BOOL duplicated = DuplicateTokenEx(
      process_token,
      TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_QUERY |
          TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID,
      nullptr, SecurityImpersonation, TokenPrimary, &primary_token);
  CloseHandle(process_token);
  if (!duplicated) {
    if (error_code_out != nullptr) {
      *error_code_out = GetLastError();
    }
    return false;
  }

  if (!SetTokenInformation(primary_token, TokenSessionId, &session_id,
                           sizeof(session_id))) {
    if (error_code_out != nullptr) {
      *error_code_out = GetLastError();
    }
    CloseHandle(primary_token);
    return false;
  }

  *token_out = primary_token;
  return true;
}

DWORD StartSessionSystemProcess(DWORD session_id,
                                const std::filesystem::path& executable,
                                std::wstring& command, PROCESS_INFORMATION* process) {
  pipe_deadline_detail::Handle token(nullptr);
  DWORD error = 0;
  if (!CreateSessionSystemToken(session_id, &token.value, &error)) return error;
  ScopedEnvironmentBlock environment;
  if (!CreateEnvironmentBlock(&environment.environment, token.value, FALSE))
    return GetLastError();
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  wchar_t desktop[] = L"winsta0\\default";
  startup.lpDesktop = desktop;
  if (!CreateProcessAsUserW(token.value, executable.c_str(), command.data(),
          nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
          environment.environment, executable.parent_path().c_str(), &startup, process))
    return GetLastError();
  CloseHandle(process->hThread);
  return ERROR_SUCCESS;
}

// Only the canonical StringFromGUID2 form may be part of a helper command.
// The app owns the server end of this unique, local-only pipe.
bool IsMttVddChannel(const std::string& channel) {
  if (channel.size() != 38 || channel.front() != '{' || channel.back() != '}')
    return false;
  for (size_t i = 1; i < 37; ++i) {
    const bool separator = i == 9 || i == 14 || i == 19 || i == 24;
    if (separator ? channel[i] != '-' : !std::isxdigit(static_cast<unsigned char>(channel[i])))
      return false;
  }
  return true;
}

std::string LaunchMttVddHelper(DWORD session_id, DWORD client_pid,
                               const std::string& channel) {
  if (!IsMttVddChannel(channel))
    return BuildErrorJson("invalid_mttvdd_channel", ERROR_INVALID_PARAMETER);
  if (!session_id || session_id == 0xFFFFFFFF ||
      session_id != WTSGetActiveConsoleSessionId())
    return BuildErrorJson("service_session_mismatch", ERROR_ACCESS_DENIED);
  const std::filesystem::path service(GetCurrentExecutablePathW());
  if (!IsLocalSystemProcess() || !input_service::ProtectedServicePair(service))
    return BuildErrorJson("untrusted_mttvdd_installation", ERROR_ACCESS_DENIED);
  const auto helper = service.parent_path() / input_service::kSessionHelper;
  std::wstring command = QuoteWindowsArgument(helper.wstring()) + L" " +
      Utf8ToWide(kMttVddHelperArgument) + L" " + Utf8ToWide(channel) + L" " +
      std::to_wstring(client_pid);
  // Run the pinned-package SetupCopyOEMInfW, settings update and SwDeviceCreate
  // on the helper's connection. PnP must never block input on the service pipe.
  PROCESS_INFORMATION process{};
  const DWORD error = StartSessionSystemProcess(session_id, helper, command, &process);
  if (error) return BuildErrorJson("mttvdd_launch_failed", error);
  CloseHandle(process.hProcess);
  return Json{{"ok", true}, {"helper_pid", process.dwProcessId}}.dump();
}

const char* SessionEventToString(DWORD event_type) {
  switch (event_type) {
    case WTS_CONSOLE_CONNECT:
      return "console-connect";
    case WTS_CONSOLE_DISCONNECT:
      return "console-disconnect";
    case WTS_REMOTE_CONNECT:
      return "remote-connect";
    case WTS_REMOTE_DISCONNECT:
      return "remote-disconnect";
    case WTS_SESSION_LOGON:
      return "session-logon";
    case WTS_SESSION_LOGOFF:
      return "session-logoff";
    case WTS_SESSION_LOCK:
      return "session-lock";
    case WTS_SESSION_UNLOCK:
      return "session-unlock";
    default:
      return "unknown";
  }
}

const char* DetermineInteractiveStage(bool lock_app_visible,
                                      bool credential_ui_visible,
                                      bool secure_desktop_active) {
  if (credential_ui_visible) {
    return "credential-ui";
  }
  if (lock_app_visible) {
    return "lock-screen";
  }
  if (secure_desktop_active) {
    return "secure-desktop";
  }
  return "user-desktop";
}

bool IsCredentialUiVisible(bool prelogin, bool session_locked,
                           bool logon_ui_running, bool consent_ui_visible,
                           bool input_desktop_available,
                           bool secure_desktop_active) {
  return consent_ui_visible ||
         ((prelogin || session_locked || secure_desktop_active) &&
          (logon_ui_running || !input_desktop_available));
}

std::wstring SecureInputHelperDesktopForStage(
    const std::string& interactive_stage,
    const std::string& interactive_desktop) {
  if (!interactive_desktop.empty()) {
    std::wstring interactive_desktop_w = Utf8ToWide(interactive_desktop);
    if (!interactive_desktop_w.empty()) {
      return L"winsta0\\" + interactive_desktop_w;
    }
  }
  if (interactive_stage == "credential-ui" ||
      interactive_stage == "secure-desktop") {
    return L"winsta0\\Winlogon";
  }
  return L"winsta0\\default";
}

bool GetSessionUserName(DWORD session_id, std::wstring* username_out) {
  if (username_out == nullptr) {
    return false;
  }

  username_out->clear();
  LPWSTR username = nullptr;
  DWORD bytes = 0;
  if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, session_id,
                                   WTSUserName, &username, &bytes)) {
    return false;
  }

  if (username != nullptr) {
    *username_out = username;
    WTSFreeMemory(username);
    return true;
  }

  return false;
}

bool QuerySessionLockState(DWORD session_id, bool* session_locked_out) {
  if (session_locked_out == nullptr) {
    return false;
  }

  *session_locked_out = false;
  PWTSINFOEXW session_info = nullptr;
  DWORD bytes = 0;
  if (!WTSQuerySessionInformationW(
          WTS_CURRENT_SERVER_HANDLE, session_id, WTSSessionInfoEx,
          reinterpret_cast<LPWSTR*>(&session_info), &bytes)) {
    return false;
  }

  bool success = false;
  if (session_info != nullptr && bytes >= sizeof(WTSINFOEXW) &&
      session_info->Level == 1) {
    const LONG session_flags = session_info->Data.WTSInfoExLevel1.SessionFlags;
    if (session_flags == WTS_SESSIONSTATE_LOCK) {
      *session_locked_out = true;
      success = true;
    } else if (session_flags == WTS_SESSIONSTATE_UNLOCK) {
      *session_locked_out = false;
      success = true;
    }
  }

  if (session_info != nullptr) {
    WTSFreeMemory(session_info);
  }
  return success;
}

bool IsProcessRunningInSession(const wchar_t* executable_name,
                               DWORD session_id) {
  if (executable_name == nullptr || executable_name[0] == L'\0') {
    return false;
  }

  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) {
    return false;
  }

  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  bool found = false;
  if (Process32FirstW(snapshot, &entry)) {
    do {
      if (_wcsicmp(entry.szExeFile, executable_name) != 0) {
        continue;
      }

      DWORD process_session_id = 0xFFFFFFFF;
      if (ProcessIdToSessionId(entry.th32ProcessID, &process_session_id) &&
          process_session_id == session_id) {
        found = true;
        break;
      }
    } while (Process32NextW(snapshot, &entry));
  }

  CloseHandle(snapshot);
  return found;
}

bool IsLogonUiRunningInSession(DWORD session_id) {
  return IsProcessRunningInSession(L"LogonUI.exe", session_id);
}

bool IsConsentUiRunningInSession(DWORD session_id) {
  return IsProcessRunningInSession(L"Consent.exe", session_id);
}

InputDesktopInfo GetInputDesktopInfo() {
  InputDesktopInfo info;
  HDESK desktop = OpenInputDesktop(0, FALSE, GENERIC_READ);
  if (desktop == nullptr) {
    info.error_code = GetLastError();
    return info;
  }

  DWORD bytes_needed = 0;
  GetUserObjectInformationW(desktop, UOI_NAME, nullptr, 0, &bytes_needed);
  if (bytes_needed == 0) {
    info.error_code = GetLastError();
    CloseDesktop(desktop);
    return info;
  }

  std::wstring desktop_name(bytes_needed / sizeof(wchar_t), L'\0');
  if (!GetUserObjectInformationW(desktop, UOI_NAME, desktop_name.data(),
                                 bytes_needed, &bytes_needed)) {
    info.error_code = GetLastError();
    CloseDesktop(desktop);
    return info;
  }

  CloseDesktop(desktop);
  while (!desktop_name.empty() && desktop_name.back() == L'\0') {
    desktop_name.pop_back();
  }
  info.available = true;
  info.name = WideToUtf8(desktop_name);
  return info;
}

std::wstring Utf8ToWide(const std::string& value) {
  if (value.empty()) {
    return {};
  }

  int size_needed =
      MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, nullptr, 0);
  if (size_needed <= 1) {
    return {};
  }

  std::wstring result(static_cast<size_t>(size_needed), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, result.data(),
                      size_needed);
  result.pop_back();
  return result;
}

std::string WideToUtf8(const std::wstring& value) {
  if (value.empty()) {
    return {};
  }

  int size_needed = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, nullptr,
                                        0, nullptr, nullptr);
  if (size_needed <= 1) {
    return {};
  }

  std::string result(static_cast<size_t>(size_needed), '\0');
  WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, result.data(), size_needed,
                      nullptr, nullptr);
  result.pop_back();
  return result;
}

bool QuerySoftwareSasGeneration(DWORD* value_out, bool* existed_out) {
  if (value_out == nullptr || existed_out == nullptr) {
    return false;
  }

  *value_out = 0;
  *existed_out = false;
  HKEY key = nullptr;
  constexpr wchar_t kPolicyKey[] =
      L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\System";
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kPolicyKey, 0,
                    KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
    return false;
  }

  DWORD value = 0;
  DWORD value_size = sizeof(value);
  DWORD type = REG_DWORD;
  LONG result = RegQueryValueExW(key, L"SoftwareSASGeneration", nullptr, &type,
                                 reinterpret_cast<LPBYTE>(&value), &value_size);
  if (result == ERROR_SUCCESS && type == REG_DWORD) {
    *value_out = value;
    *existed_out = true;
  }

  RegCloseKey(key);
  return true;
}

bool SetSoftwareSasGeneration(DWORD value) {
  HKEY key = nullptr;
  constexpr wchar_t kPolicyKey[] =
      L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\System";
  DWORD disposition = 0;
  LONG result = RegCreateKeyExW(HKEY_LOCAL_MACHINE, kPolicyKey, 0, nullptr, 0,
                                KEY_SET_VALUE, nullptr, &key, &disposition);
  if (result != ERROR_SUCCESS) {
    return false;
  }

  result = RegSetValueExW(key, L"SoftwareSASGeneration", 0, REG_DWORD,
                          reinterpret_cast<const BYTE*>(&value), sizeof(value));
  RegCloseKey(key);
  return result == ERROR_SUCCESS;
}

bool RestoreSoftwareSasGeneration(DWORD original_value, bool existed_before) {
  HKEY key = nullptr;
  constexpr wchar_t kPolicyKey[] =
      L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\System";
  LONG result =
      RegOpenKeyExW(HKEY_LOCAL_MACHINE, kPolicyKey, 0, KEY_SET_VALUE, &key);
  if (result != ERROR_SUCCESS) {
    return false;
  }

  if (!existed_before) {
    result = RegDeleteValueW(key, L"SoftwareSASGeneration");
    RegCloseKey(key);
    return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND;
  }

  result = RegSetValueExW(key, L"SoftwareSASGeneration", 0, REG_DWORD,
                          reinterpret_cast<const BYTE*>(&original_value),
                          sizeof(original_value));
  RegCloseKey(key);
  return result == ERROR_SUCCESS;
}

SasResult SendSasNow() {
  SasResult result;
  HMODULE sas_module = LoadLibraryW(L"sas.dll");
  if (sas_module == nullptr) {
    result.error = "sas_dll_unavailable";
    result.error_code = GetLastError();
    return result;
  }

  auto* send_sas =
      reinterpret_cast<SendSasFunction>(GetProcAddress(sas_module, "SendSAS"));
  if (send_sas == nullptr) {
    result.error = "send_sas_proc_missing";
    result.error_code = GetLastError();
    FreeLibrary(sas_module);
    return result;
  }

  DWORD original_value = 0;
  bool existed_before = false;
  bool queried = QuerySoftwareSasGeneration(&original_value, &existed_before);
  bool mutated_policy = false;
  if (queried) {
    if (!existed_before || (original_value != 1 && original_value != 3)) {
      if (!SetSoftwareSasGeneration(1)) {
        result.error = "set_software_sas_generation_failed";
        result.error_code = GetLastError();
        FreeLibrary(sas_module);
        return result;
      }
      mutated_policy = true;
    }
  }

  send_sas(FALSE);

  if (mutated_policy) {
    RestoreSoftwareSasGeneration(original_value, existed_before);
  }

  FreeLibrary(sas_module);
  result.success = true;
  return result;
}

struct PipeSecurityAttributes {
  PipeSecurityAttributes() = default;
  ~PipeSecurityAttributes() {
    if (security_descriptor_ != nullptr) {
      LocalFree(security_descriptor_);
    }
  }

  bool Initialize() {
    constexpr wchar_t kPipeSddl[] = L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;AU)";
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            kPipeSddl, SDDL_REVISION_1, &security_descriptor_, nullptr)) {
      return false;
    }

    attributes_.nLength = sizeof(attributes_);
    attributes_.lpSecurityDescriptor = security_descriptor_;
    attributes_.bInheritHandle = FALSE;
    return true;
  }

  SECURITY_ATTRIBUTES* get() { return &attributes_; }

 private:
  SECURITY_ATTRIBUTES attributes_{};
  PSECURITY_DESCRIPTOR security_descriptor_ = nullptr;
};

struct KernelObjectSecurityAttributes {
  KernelObjectSecurityAttributes() = default;
  ~KernelObjectSecurityAttributes() {
    if (security_descriptor_ != nullptr) {
      LocalFree(security_descriptor_);
    }
  }

  bool Initialize() {
    constexpr wchar_t kObjectSddl[] = L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;AU)";
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            kObjectSddl, SDDL_REVISION_1, &security_descriptor_, nullptr)) {
      return false;
    }

    attributes_.nLength = sizeof(attributes_);
    attributes_.lpSecurityDescriptor = security_descriptor_;
    attributes_.bInheritHandle = FALSE;
    return true;
  }

  SECURITY_ATTRIBUTES* get() { return &attributes_; }

 private:
  SECURITY_ATTRIBUTES attributes_{};
  PSECURITY_DESCRIPTOR security_descriptor_ = nullptr;
};

}  // namespace

CrossDeskServiceHost* CrossDeskServiceHost::instance_ = nullptr;

struct ServiceKeyboard {
  std::mutex mutex;
  virtual_keyboard::Device device;
  // The client that holds keys down, to release them when it is gone.
  HANDLE owner = nullptr;
  DWORD owner_pid = 0;
};

CrossDeskServiceHost::CrossDeskServiceHost()
    : keyboard_(std::make_unique<ServiceKeyboard>()) {
  InitializeServiceLogger();
}

CrossDeskServiceHost::~CrossDeskServiceHost() { ShutdownRuntime(); }

void WINAPI CrossDeskServiceHost::ServiceMain([[maybe_unused]] DWORD argc,
                                              [[maybe_unused]] LPWSTR* argv) {
  if (instance_ != nullptr) {
    instance_->RunServiceLoop(true);
  }
}

BOOL WINAPI CrossDeskServiceHost::ConsoleControlHandler(DWORD control_type) {
  if (instance_ == nullptr) {
    return FALSE;
  }

  switch (control_type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_SHUTDOWN_EVENT:
      instance_->RequestStop();
      return TRUE;
    default:
      return FALSE;
  }
}

DWORD WINAPI CrossDeskServiceHost::ServiceControlHandler(
    DWORD control, DWORD event_type, LPVOID event_data,
    [[maybe_unused]] LPVOID context) {
  if (instance_ == nullptr) {
    return ERROR_CALL_NOT_IMPLEMENTED;
  }

  switch (control) {
    case SERVICE_CONTROL_INTERROGATE:
      instance_->ReportServiceStatus(instance_->service_status_.dwCurrentState,
                                     NO_ERROR, 0);
      return NO_ERROR;
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
      instance_->ReportServiceStatus(SERVICE_STOP_PENDING, NO_ERROR, 20000);
      instance_->RequestStop();
      return NO_ERROR;
    case SERVICE_CONTROL_SESSIONCHANGE: {
      DWORD session_id = 0xFFFFFFFF;
      if (event_data != nullptr) {
        auto* session = reinterpret_cast<WTSSESSION_NOTIFICATION*>(event_data);
        session_id = session->dwSessionId;
      }
      instance_->RecordSessionEvent(event_type, session_id);
      return NO_ERROR;
    }
    default:
      return ERROR_CALL_NOT_IMPLEMENTED;
  }
}

int CrossDeskServiceHost::RunAsService() {
  instance_ = this;

  SERVICE_TABLE_ENTRYW service_table[] = {
      {const_cast<LPWSTR>(kCrossDeskServiceName),
       &CrossDeskServiceHost::ServiceMain},
      {nullptr, nullptr}};

  if (!StartServiceCtrlDispatcherW(service_table)) {
    DWORD error = GetLastError();
    LOG_ERROR("StartServiceCtrlDispatcherW failed, error={}", error);
    return static_cast<int>(error);
  }

  return 0;
}

int CrossDeskServiceHost::RunInConsole() {
  instance_ = this;
  return RunServiceLoop(false);
}

int CrossDeskServiceHost::InitializeRuntime() {
  if (IsUnattendedEnabled() && !PrepareUnattendedDirectoryForService())
    LOG_ERROR("Cannot prepare the protected machine identity directory");
  stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (stop_event_ == nullptr) {
    DWORD error = GetLastError();
    LOG_ERROR("CreateEventW failed, error={}", error);
    return static_cast<int>(error);
  }

  GUID lifetime_id{};
  wchar_t lifetime_guid[40]{};
  if (FAILED(CoCreateGuid(&lifetime_id)) ||
      !StringFromGUID2(lifetime_id, lifetime_guid, 40))
    return ERROR_GEN_FAILURE;
  lifetime_mutex_name_ =
      L"Global\\CrossDeskServiceLifetime-" + std::wstring(lifetime_guid);
  PSECURITY_DESCRIPTOR lifetime_descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x00100000;;;AU)", SDDL_REVISION_1,
          &lifetime_descriptor, nullptr))
    return static_cast<int>(GetLastError());
  SECURITY_ATTRIBUTES lifetime_attributes{sizeof(SECURITY_ATTRIBUTES),
                                          lifetime_descriptor, FALSE};
  // Owned by this service-main thread until every child has been stopped.
  lifetime_mutex_ =
      CreateMutexW(&lifetime_attributes, TRUE, lifetime_mutex_name_.c_str());
  const DWORD lifetime_error = GetLastError();
  LocalFree(lifetime_descriptor);
  if (!lifetime_mutex_ || lifetime_error == ERROR_ALREADY_EXISTS)
    return ERROR_INVALID_HANDLE;

  started_at_tick_ = GetTickCount64();
  session_state_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!session_state_event_) return static_cast<int>(GetLastError());
  if (!console_mode_) {
    client_process_monitor_event_ = CreateEventW(nullptr, FALSE, TRUE, nullptr);
    if (!client_process_monitor_event_) return static_cast<int>(GetLastError());
  }
  last_sas_tick_ = 0;
  active_session_id_ = WTSGetActiveConsoleSessionId();
  // A service started inside an existing RDP login may not receive its earlier
  // remote-connect notification. Seed currently identifiable RDP sessions.
  PWTS_SESSION_INFOW sessions = nullptr;
  DWORD session_count = 0;
  if (WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &sessions, &session_count)) {
    for (DWORD index = 0; index < session_count; ++index) {
      LPWSTR protocol = nullptr;
      DWORD bytes = 0;
      if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, sessions[index].SessionId,
                                     WTSClientProtocolType, &protocol, &bytes)) {
        if (protocol && bytes >= sizeof(USHORT) &&
            *reinterpret_cast<USHORT*>(protocol) == 2)
          rdp_sessions_.insert(sessions[index].SessionId);
        WTSFreeMemory(protocol);
      }
    }
    WTSFreeMemory(sessions);
  }
  process_session_id_ = 0xFFFFFFFF;
  input_desktop_error_code_ = 0;
  session_helper_process_id_ = 0;
  session_helper_session_id_ = 0xFFFFFFFF;
  session_helper_exit_code_ = 0;
  session_helper_last_error_code_ = 0;
  session_helper_status_error_code_ = 0;
  session_helper_report_session_id_ = 0xFFFFFFFF;
  session_helper_report_process_id_ = 0;
  session_helper_report_input_desktop_error_code_ = 0;
  secure_input_helper_process_id_ = 0;
  secure_input_helper_session_id_ = 0xFFFFFFFF;
  secure_input_helper_exit_code_ = 0;
  secure_input_helper_last_error_code_ = 0;
  session_locked_ = false;
  logon_ui_visible_ = false;
  consent_ui_visible_ = false;
  prelogin_ = false;
  secure_desktop_active_ = false;
  input_desktop_available_ = false;
  session_helper_running_ = false;
  session_helper_status_ok_ = false;
  session_helper_report_input_desktop_available_ = false;
  session_helper_report_lock_app_visible_ = false;
  session_helper_report_logon_ui_visible_ = false;
  session_helper_report_consent_ui_visible_ = false;
  session_helper_report_secure_desktop_active_ = false;
  session_helper_report_credential_ui_visible_ = false;
  session_helper_report_unlock_ui_visible_ = false;
  secure_input_helper_running_ = false;
  sas_secure_desktop_seen_ = false;
  last_sas_error_code_ = 0;
  last_sas_success_ = false;
  session_helper_started_at_tick_ = 0;
  session_helper_report_state_age_ms_ = 0;
  session_helper_report_uptime_ms_ = 0;
  secure_input_helper_started_at_tick_ = 0;
  user_desktop_input_until_tick_ = 0;
  sas_secure_desktop_until_tick_ = 0;
  session_helper_process_handle_ = nullptr;
  session_helper_stop_event_ = nullptr;
  secure_input_helper_process_handle_ = nullptr;
  secure_input_helper_stop_event_ = nullptr;
  input_desktop_name_.clear();
  last_sas_error_.clear();
  session_helper_last_error_.clear();
  session_helper_status_error_.clear();
  session_helper_report_input_desktop_.clear();
  session_helper_report_interactive_stage_.clear();
  secure_input_helper_last_error_.clear();
  secure_input_helper_interactive_stage_.clear();
  secure_input_helper_interactive_desktop_.clear();
  last_session_event_type_ = 0;
  last_session_event_session_id_ = active_session_id_;
  RefreshSessionState();
  EnsureSessionHelper();
  const std::filesystem::path service(GetCurrentExecutablePathW());
  // The driver package is trusted like the service beside it. A service that
  // runs from anywhere else leaves the keyboard alone.
  if (!console_mode_ && IsLocalSystemProcess() &&
      input_service::ProtectedServicePair(service)) {
    keyboard_install_thread_ = std::thread(
        [this, package = service.parent_path() / virtual_keyboard::kPackageDirectory] {
          // Windows cannot replace a keyboard that is open, and typing has
          // to wait for the new one.
          std::lock_guard<std::mutex> lock(keyboard_->mutex);
          keyboard_->device.Close();
          const DWORD error = virtual_keyboard::Install(package);
          if (error == ERROR_SUCCESS) {
            LOG_INFO("Virtual keyboard is ready");
          } else {
            LOG_WARN("Virtual keyboard is unavailable, error={}", error);
          }
        });
  }
  session_state_thread_ = std::thread(&CrossDeskServiceHost::SessionStateLoop, this);
  ipc_thread_ = std::thread(&CrossDeskServiceHost::IpcServerLoop, this);
  if (!console_mode_) {
    client_process_monitor_thread_ =
        std::thread(&CrossDeskServiceHost::ClientProcessMonitorLoop, this);
  }
  LOG_INFO("CrossDesk service runtime initialized, session_id={}",
           active_session_id_);
  return 0;
}

void CrossDeskServiceHost::ShutdownRuntime() {
  if (stop_event_ != nullptr) {
    SetEvent(stop_event_);
  }

  if (client_process_monitor_thread_.joinable()) {
    client_process_monitor_thread_.join();
  }
  StopUnattendedHost();
  if (ipc_thread_.joinable()) {
    ipc_thread_.join();
  }
  if (session_state_thread_.joinable()) session_state_thread_.join();
  if (keyboard_install_thread_.joinable()) keyboard_install_thread_.join();
  if (keyboard_->owner) {
    keyboard_->device.Write({});
    CloseHandle(keyboard_->owner);
    keyboard_->owner = nullptr;
  }
  keyboard_->device.Close();
  // The authenticated GUI handoff command also signals the monitor event.
  if (client_process_monitor_event_) {
    CloseHandle(client_process_monitor_event_);
    client_process_monitor_event_ = nullptr;
  }
  StopSecureInputHelper();
  StopSessionHelper();
  if (session_state_event_) {
    CloseHandle(session_state_event_);
    session_state_event_ = nullptr;
  }
  if (lifetime_mutex_) {
    ReleaseMutex(lifetime_mutex_);
    CloseHandle(lifetime_mutex_);
    lifetime_mutex_ = nullptr;
  }

  if (stop_event_ != nullptr) {
    CloseHandle(stop_event_);
    stop_event_ = nullptr;
  }
}

void CrossDeskServiceHost::RequestStop() {
  if (stop_event_ != nullptr) {
    SetEvent(stop_event_);
  }
}

void CrossDeskServiceHost::ClientProcessMonitorLoop() {
  uint64_t logoff_generation = unattended_logoff_generation_.load();
  // The initial signal covers an already-created sign-in session. WTS wakes
  // this monitor independently of the capture/helper state thread thereafter.
  HANDLE events[] = {stop_event_, client_process_monitor_event_};
  DWORD delay = kCrossDeskClientMonitorIntervalMs;
  for (;;) {
    const DWORD wait = WaitForMultipleObjects(2, events, FALSE, delay);
    if (wait != WAIT_TIMEOUT && wait != WAIT_OBJECT_0 + 1) return;
    delay = kCrossDeskClientMonitorIntervalMs;
    const bool enabled = IsUnattendedEnabled();
    const uint64_t generation = unattended_logoff_generation_.load();
    if (generation != logoff_generation) {
      logoff_generation = generation;
      StopUnattendedHost();
      // Windows may destroy/recreate Default during logoff, even when the
      // numeric console session ID does not change. Rebind on the next tick.
      continue;
    }
    if (unattended_process_ &&
        WaitForSingleObject(unattended_process_, 0) != WAIT_TIMEOUT) {
      StopUnattendedHost();
    }
    const DWORD console_session = WTSGetActiveConsoleSessionId();
    const bool configured = SharedHostIdentity::Configured();
    bool gui_claims_signaling = false;
    const bool gui_present = configured && SharedHostIdentity::GuiPresent(&gui_claims_signaling);
    const auto action = UnattendedAction(configured &&
        ShouldRunMachineHost(enabled, gui_present, gui_claims_signaling),
        console_session, unattended_process_ != nullptr, unattended_session_);
    if (action == UnattendedProcessAction::stop) {
      StopUnattendedHost();
      // A replacement console may have arrived while the old host drained.
      delay = 0;
    } else if (action == UnattendedProcessAction::start &&
               !LaunchUnattendedHost(console_session)) {
      // Boot can precede creation of WinSta0. Session events interrupt backoff.
      delay = 4000;
    }
    // The SCM owns relay lifetime. An idle relay must survive boot and GUI
    // exits. Only an explicit unattended preference arms the separate host.
  }
}

bool CrossDeskServiceHost::LaunchUnattendedHost(DWORD session_id) {
  if (!IsLocalSystemProcess() || !PrepareUnattendedDirectory(false)) {
    LOG_ERROR("Unattended host requires SYSTEM and a private machine profile");
    return false;
  }
  const auto directory = std::filesystem::path(GetCurrentExecutablePathW()).parent_path();
  auto executable = directory / L"farlink_app.exe";
  if (GetFileAttributesW(executable.c_str()) == INVALID_FILE_ATTRIBUTES &&
      GetLastError() == ERROR_FILE_NOT_FOUND)
    executable = directory / L"Farlink.exe";
  if (!platform::SameWindowsPath(directory, platform::InstalledFarlinkDirectory()) ||
      !input_service::detail::ProtectedObject(directory, true) ||
      !input_service::detail::ProtectedObject(executable, false)) {
    LOG_ERROR("Unattended host requires a protected installed executable");
    return false;
  }
  GUID nonce{};
  wchar_t guid[40]{};
  if (FAILED(CoCreateGuid(&nonce)) || !StringFromGUID2(nonce, guid, 40))
    return false;
  const std::wstring event_name =
      L"Global\\FarlinkUnattendedStop-" + std::wstring(guid);
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"D:P(A;;GA;;;SY)", SDDL_REVISION_1, &descriptor, nullptr))
    return false;
  SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), descriptor,
                                 FALSE};
  HANDLE event = CreateEventW(&attributes, TRUE, FALSE, event_name.c_str());
  const DWORD event_error = GetLastError();
  LocalFree(descriptor);
  if (!event || event_error == ERROR_ALREADY_EXISTS) {
    if (event) CloseHandle(event);
    return false;
  }
  PROCESS_INFORMATION process{};
  std::wstring command = QuoteWindowsArgument(executable.wstring()) +
                         L" --unattended-host " +
                         QuoteWindowsArgument(event_name) + L" " +
                         QuoteWindowsArgument(lifetime_mutex_name_);
  const DWORD error = StartSessionSystemProcess(session_id, executable, command, &process);
  if (error) {
    CloseHandle(event);
    LOG_WARN("Unattended host launch failed: session={}, error={}", session_id,
             error);
    return false;
  }
  unattended_process_ = process.hProcess;
  unattended_stop_event_ = event;
  unattended_session_ = session_id;
  LOG_INFO("Unattended host started: session={}, pid={}", session_id,
           process.dwProcessId);
  return true;
}

void CrossDeskServiceHost::StopUnattendedHost() {
  if (unattended_stop_event_) SetEvent(unattended_stop_event_);
  if (unattended_process_) WaitForSingleObject(unattended_process_, 5000);
  if (unattended_process_ &&
      WaitForSingleObject(unattended_process_, 0) == WAIT_TIMEOUT)
    TerminateProcess(unattended_process_, ERROR_PROCESS_ABORTED);
  if (unattended_process_) {
    // Do not start another instance until the previous identity has exited.
    WaitForSingleObject(unattended_process_, INFINITE);
    CloseHandle(unattended_process_);
  }
  if (unattended_stop_event_) CloseHandle(unattended_stop_event_);
  unattended_process_ = unattended_stop_event_ = nullptr;
  unattended_session_ = 0xFFFFFFFF;
}

void CrossDeskServiceHost::ReportServiceStatus(DWORD current_state,
                                               DWORD win32_exit_code,
                                               DWORD wait_hint) {
  if (status_handle_ == nullptr) {
    return;
  }

  service_status_.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
  service_status_.dwCurrentState = current_state;
  service_status_.dwWin32ExitCode = win32_exit_code;
  service_status_.dwWaitHint = wait_hint;
  service_status_.dwControlsAccepted =
      current_state == SERVICE_RUNNING
          ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN |
             SERVICE_ACCEPT_SESSIONCHANGE)
          : 0;
  SetServiceStatus(status_handle_, &service_status_);
}

int CrossDeskServiceHost::RunServiceLoop(bool as_service) {
  console_mode_ = !as_service;

  if (as_service) {
    status_handle_ = RegisterServiceCtrlHandlerExW(
        kCrossDeskServiceName, &CrossDeskServiceHost::ServiceControlHandler,
        this);
    if (status_handle_ == nullptr) {
      DWORD error = GetLastError();
      LOG_ERROR("RegisterServiceCtrlHandlerExW failed, error={}", error);
      return static_cast<int>(error);
    }
    ReportServiceStatus(SERVICE_START_PENDING, NO_ERROR, 3000);
  }

  int init_error = InitializeRuntime();
  if (init_error != 0) {
    if (as_service) {
      ReportServiceStatus(SERVICE_STOPPED, static_cast<DWORD>(init_error), 0);
    }
    return init_error;
  }

  if (as_service) {
    ReportServiceStatus(SERVICE_RUNNING, NO_ERROR, 0);
  }

  if (console_mode_) {
    SetConsoleCtrlHandler(&CrossDeskServiceHost::ConsoleControlHandler, TRUE);
    std::cout << "CrossDesk service running in console mode. Press "
                 "Ctrl+C to stop."
              << std::endl;
  }

  WaitForSingleObject(stop_event_, INFINITE);

  if (as_service) {
    ReportServiceStatus(SERVICE_STOP_PENDING, NO_ERROR, 20000);
  }

  ShutdownRuntime();

  if (console_mode_) {
    SetConsoleCtrlHandler(&CrossDeskServiceHost::ConsoleControlHandler, FALSE);
  }

  if (as_service) {
    ReportServiceStatus(SERVICE_STOPPED, NO_ERROR, 0);
  }

  return 0;
}

void CrossDeskServiceHost::IpcServerLoop() {
  PipeSecurityAttributes security_attributes;
  SECURITY_ATTRIBUTES* pipe_attributes = nullptr;
  if (security_attributes.Initialize()) {
    pipe_attributes = security_attributes.get();
  } else {
    LOG_WARN("Pipe security initialization failed, error={}", GetLastError());
  }

  HANDLE pipe = INVALID_HANDLE_VALUE;
  pipe_deadline_detail::Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
  if (!event.value) {
    LOG_ERROR("CreateEventW for pipe failed, error={}", GetLastError());
    return;
  }
  while (stop_event_ != nullptr &&
         WaitForSingleObject(stop_event_, 0) != WAIT_OBJECT_0) {
    // Keep the name registered between requests. Recreating the only instance
    // made high-rate mouse clients observe FILE_NOT_FOUND and sleep on retries.
    if (pipe == INVALID_HANDLE_VALUE) {
      pipe = CreateNamedPipeW(
          kCrossDeskServicePipeName, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
              FILE_FLAG_FIRST_PIPE_INSTANCE,
          PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT |
              PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0,
          pipe_attributes);
    }
    if (pipe == INVALID_HANDLE_VALUE) {
      DWORD error = GetLastError();
      LOG_ERROR("CreateNamedPipeW failed, error={}", error);
      WaitForSingleObject(stop_event_, 1000);
      continue;
    }

    OVERLAPPED overlapped{};
    overlapped.hEvent = event.value;
    ResetEvent(event.value);

    BOOL connected = ConnectNamedPipe(pipe, &overlapped);
    DWORD connect_error = connected ? ERROR_SUCCESS : GetLastError();
    if (connected) {
      SetEvent(overlapped.hEvent);
    }
    if (!connected && connect_error == ERROR_PIPE_CONNECTED) {
      SetEvent(overlapped.hEvent);
      connected = TRUE;
    }

    if (!connected && connect_error != ERROR_IO_PENDING) {
      LOG_WARN("ConnectNamedPipe failed, error={}", connect_error);
      CloseHandle(pipe);
      pipe = INVALID_HANDLE_VALUE;
      continue;
    }

    if (!connected) {
      HANDLE wait_handles[] = {stop_event_, overlapped.hEvent};
      DWORD wait_result =
          WaitForMultipleObjects(2, wait_handles, FALSE, INFINITE);
      if (wait_result != WAIT_OBJECT_0 + 1) {
        CancelIoEx(pipe, &overlapped);
        DWORD ignored = 0;
        GetOverlappedResult(pipe, &overlapped, &ignored, TRUE);
        break;
      }
    }

    char buffer[kSecureInputCommandBufferBytes] = {0};
    DWORD bytes_read = 0;
    DWORD transfer_error = ERROR_SUCCESS;
    if (pipe_deadline_detail::Transfer(
            pipe, overlapped.hEvent, false, buffer, sizeof(buffer) - 1,
            GetTickCount64() + 1000, &bytes_read, &transfer_error) &&
        bytes_read > 0) {
      ULONG client_session_id = 0xFFFFFFFF;
      // Obtain identity from Windows, never from caller-supplied JSON. A GUI
      // left in an RDP session must not control a different console session.
      const std::string response =
          GetNamedPipeClientSessionId(pipe, &client_session_id)
              ? HandleIpcCommand(std::string(buffer, buffer + bytes_read),
                                  client_session_id, pipe)
              : BuildErrorJson("client_session_query_failed", GetLastError());
      DWORD bytes_written = 0;
      if (pipe_deadline_detail::Transfer(
              pipe, overlapped.hEvent, true, const_cast<char*>(response.data()),
              static_cast<DWORD>(response.size()), GetTickCount64() + 1000,
              &bytes_written, &transfer_error)) {
        FlushFileBuffers(pipe);
      }
    }

    DisconnectNamedPipe(pipe);
  }
  if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
}

void CrossDeskServiceHost::RefreshSessionState() {
  // WTS/process enumeration can be slow. Never hold the snapshot lock while
  // querying Windows: status and input requests only need the last sample.
  const ULONGLONG probe_started = GetTickCount64();
  uint64_t generation = 0;
  {
    std::lock_guard lock(state_mutex_);
    generation = session_state_generation_;
  }
  const DWORD session = WTSGetActiveConsoleSessionId();
  DWORD process_session = 0xFFFFFFFF;
  ProcessIdToSessionId(GetCurrentProcessId(), &process_session);
  const bool logon_ui = IsLogonUiRunningInSession(session);
  const bool consent_ui = IsConsentUiRunningInSession(session);
  const InputDesktopInfo desktop = GetInputDesktopInfo();
  std::wstring username;
  const bool prelogin = !GetSessionUserName(session, &username) || username.empty();
  bool locked = false;
  const bool lock_known = QuerySessionLockState(session, &locked);

  std::lock_guard<std::mutex> lock(state_mutex_);
  if (generation != session_state_generation_ ||
      session != WTSGetActiveConsoleSessionId()) return;
  const DWORD previous_session_id = active_session_id_;
  active_session_id_ = session;
  if (active_session_id_ != previous_session_id) {
    last_session_transition_tick_ = probe_started;
    session_lock_state_known_ = false;
    ResetSessionHelperReportedStateLocked("session_changed", 0);
    sas_secure_desktop_until_tick_ = 0;
    sas_secure_desktop_seen_ = false;
    user_desktop_input_until_tick_ = 0;
  }
  process_session_id_ = process_session;
  logon_ui_visible_ = logon_ui;
  consent_ui_visible_ = consent_ui;
  input_desktop_available_ = desktop.available;
  input_desktop_error_code_ = desktop.error_code;
  input_desktop_name_ = desktop.name;
  secure_desktop_active_ =
      _stricmp(input_desktop_name_.c_str(), "Winlogon") == 0;

  session_username_ = WideToUtf8(username);
  prelogin_ = prelogin;
  if (lock_known) {
    if (session_lock_state_known_ && session_locked_ != locked) {
      last_session_transition_tick_ = probe_started;
      ResetSessionHelperReportedStateLocked("lock_state_changed", 0);
    }
    session_locked_ = locked;
    session_lock_state_known_ = true;
  } else if (last_session_event_session_id_ == session &&
             last_session_event_type_ == WTS_SESSION_LOCK) {
    session_locked_ = true;
    session_lock_state_known_ = true;
  } else if (last_session_event_session_id_ == session &&
             (last_session_event_type_ == WTS_SESSION_UNLOCK ||
              last_session_event_type_ == WTS_SESSION_LOGON)) {
    session_locked_ = false;
    session_lock_state_known_ = true;
  } else {
    session_lock_state_known_ = false;
    session_locked_ =
        (logon_ui_visible_ || secure_desktop_active_) && !prelogin_;
  }
}

void CrossDeskServiceHost::ResetSessionHelperReportedStateLocked(
    const char* error, DWORD error_code) {
  session_helper_status_ok_ = false;
  session_helper_status_error_ = error != nullptr ? error : "";
  session_helper_status_error_code_ = error_code;
  session_helper_report_session_id_ = 0xFFFFFFFF;
  session_helper_report_process_id_ = 0;
  session_helper_report_session_locked_ = false;
  session_helper_report_input_desktop_available_ = false;
  session_helper_report_input_desktop_error_code_ = 0;
  session_helper_report_input_desktop_.clear();
  session_helper_report_lock_app_visible_ = false;
  session_helper_report_logon_ui_visible_ = false;
  session_helper_report_consent_ui_visible_ = false;
  session_helper_report_secure_desktop_active_ = false;
  session_helper_report_credential_ui_visible_ = false;
  session_helper_report_unlock_ui_visible_ = false;
  session_helper_report_interactive_stage_.clear();
  session_helper_report_state_age_ms_ = 0;
  session_helper_report_uptime_ms_ = 0;
}

bool CrossDeskServiceHost::GetEffectiveSessionLockedLocked() const {
  return session_lock_state_known_ || !session_helper_status_ok_
             ? session_locked_ : session_helper_report_session_locked_;
}

bool CrossDeskServiceHost::IsHelperReportingLockScreenLocked() const {
  return session_helper_report_lock_app_visible_ ||
         session_helper_report_interactive_stage_ == "lock-screen";
}

bool CrossDeskServiceHost::HasSecureInputUiLocked() const {
  const bool service_host_credential_ui_visible =
      !session_helper_status_ok_ &&
      IsCredentialUiVisible(prelogin_, session_locked_, logon_ui_visible_,
                            consent_ui_visible_,
                            input_desktop_available_,
                            secure_desktop_active_);
  return IsSasSecureDesktopGraceActiveLocked() || prelogin_ ||
         secure_desktop_active_ || service_host_credential_ui_visible ||
         session_helper_report_consent_ui_visible_ ||
         session_helper_report_credential_ui_visible_ ||
         session_helper_report_secure_desktop_active_ ||
         session_helper_report_unlock_ui_visible_ ||
         session_helper_report_interactive_stage_ == "credential-ui" ||
         session_helper_report_interactive_stage_ == "secure-desktop";
}

void CrossDeskServiceHost::UpdateSasSecureDesktopGraceLocked(
    const std::string& observed_stage) {
  if (sas_secure_desktop_until_tick_ == 0) {
    sas_secure_desktop_seen_ = false;
    return;
  }

  if (observed_stage == "credential-ui" || observed_stage == "secure-desktop" ||
      observed_stage == "lock-screen") {
    sas_secure_desktop_seen_ = true;
    return;
  }

  if (sas_secure_desktop_seen_ && observed_stage == "user-desktop") {
    sas_secure_desktop_until_tick_ = 0;
    sas_secure_desktop_seen_ = false;
  }
}

bool CrossDeskServiceHost::IsSasSecureDesktopGraceActiveLocked() const {
  return last_sas_success_ && sas_secure_desktop_until_tick_ != 0 &&
         GetTickCount64() < sas_secure_desktop_until_tick_;
}

bool CrossDeskServiceHost::ShouldKeepSecureInputHelperLocked(
    DWORD target_session_id) const {
  if (target_session_id == 0xFFFFFFFF) {
    return false;
  }

  return HasSecureInputUiLocked() || GetEffectiveSessionLockedLocked() ||
         GetTickCount64() < user_desktop_input_until_tick_;
}

std::string CrossDeskServiceHost::ResolveInteractiveStageLocked() const {
  // Session 0's input desktop cannot describe a console that has no user
  // helper yet. Pre-login must always use the SYSTEM secure-desktop path.
  if (prelogin_) return "credential-ui";
  if (IsSasSecureDesktopGraceActiveLocked() &&
      (session_helper_report_interactive_stage_.empty() ||
       session_helper_report_interactive_stage_ == "user-desktop")) {
    return "secure-desktop";
  }

  if (!session_helper_report_interactive_stage_.empty()) {
    return session_helper_report_interactive_stage_;
  }

  // A lock notification can precede LockApp's first helper sample. The SYSTEM
  // helper binds the actual input desktop on each operation.
  if (GetEffectiveSessionLockedLocked()) return "secure-desktop";

  const bool service_host_credential_ui_visible =
      IsCredentialUiVisible(prelogin_, session_locked_, logon_ui_visible_,
                            consent_ui_visible_,
                            input_desktop_available_,
                            secure_desktop_active_);
  return DetermineInteractiveStage(
      IsHelperReportingLockScreenLocked(),
      session_helper_report_credential_ui_visible_ ||
          service_host_credential_ui_visible,
      session_helper_report_secure_desktop_active_ || secure_desktop_active_);
}

std::string CrossDeskServiceHost::ResolveInteractiveDesktopLocked(
    const std::string& interactive_stage) const {
  if (prelogin_) return "Winlogon";
  if (session_helper_status_ok_ &&
      session_helper_report_input_desktop_available_ &&
      !session_helper_report_input_desktop_.empty() &&
      (IsSecureDesktopInteractionRequired(interactive_stage) ||
       session_helper_report_consent_ui_visible_)) {
    return session_helper_report_input_desktop_;
  }

  if (interactive_stage == "lock-screen") {
    return "Default";
  }

  if (interactive_stage == "user-desktop") {
    return "Default";
  }

  if (input_desktop_available_ && !input_desktop_name_.empty() &&
      (interactive_stage == "credential-ui" || consent_ui_visible_)) {
    return input_desktop_name_;
  }

  if (interactive_stage == "credential-ui" ||
      interactive_stage == "secure-desktop") {
    return "Winlogon";
  }

  return "";
}

std::wstring CrossDeskServiceHost::GetSessionHelperPath() const {
  std::wstring current_executable = GetCurrentExecutablePathW();
  if (current_executable.empty()) {
    return L"";
  }

  return (std::filesystem::path(current_executable).parent_path() /
          L"farlink_session_helper.exe")
      .wstring();
}

std::wstring CrossDeskServiceHost::GetSessionHelperStopEventName(
    DWORD session_id) const {
  return L"Global\\FarlinkSessionHelperStop-" + std::to_wstring(session_id);
}

std::wstring CrossDeskServiceHost::GetSecureInputHelperPath() const {
  return GetSessionHelperPath();
}

std::wstring CrossDeskServiceHost::GetSecureInputHelperStopEventName(
    DWORD session_id) const {
  return L"Global\\FarlinkSecureInputHelperStop-" +
         std::to_wstring(session_id);
}

void CrossDeskServiceHost::ReapSessionHelper() {
  HANDLE process_handle = nullptr;
  HANDLE stop_event_handle = nullptr;
  DWORD exit_code = 0;

  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (session_helper_process_handle_ == nullptr) {
      return;
    }

    DWORD wait_result = WaitForSingleObject(session_helper_process_handle_, 0);
    if (wait_result != WAIT_OBJECT_0) {
      session_helper_running_ = true;
      return;
    }

    GetExitCodeProcess(session_helper_process_handle_, &exit_code);
    process_handle = session_helper_process_handle_;
    stop_event_handle = session_helper_stop_event_;
    session_helper_process_handle_ = nullptr;
    session_helper_stop_event_ = nullptr;
    session_helper_running_ = false;
    session_helper_process_id_ = 0;
    session_helper_exit_code_ = exit_code;
    session_helper_started_at_tick_ = 0;
  }

  if (process_handle != nullptr) {
    CloseHandle(process_handle);
  }
  if (stop_event_handle != nullptr) {
    CloseHandle(stop_event_handle);
  }
}

void CrossDeskServiceHost::ReapSecureInputHelper() {
  HANDLE process_handle = nullptr;
  HANDLE stop_event_handle = nullptr;
  DWORD exit_code = 0;

  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (secure_input_helper_process_handle_ == nullptr) {
      return;
    }

    DWORD wait_result =
        WaitForSingleObject(secure_input_helper_process_handle_, 0);
    if (wait_result != WAIT_OBJECT_0) {
      secure_input_helper_running_ = true;
      return;
    }

    GetExitCodeProcess(secure_input_helper_process_handle_, &exit_code);
    process_handle = secure_input_helper_process_handle_;
    stop_event_handle = secure_input_helper_stop_event_;
    secure_input_helper_process_handle_ = nullptr;
    secure_input_helper_stop_event_ = nullptr;
    secure_input_helper_running_ = false;
    secure_input_helper_process_id_ = 0;
    secure_input_helper_exit_code_ = exit_code;
    secure_input_helper_started_at_tick_ = 0;
    secure_input_helper_interactive_stage_.clear();
    secure_input_helper_interactive_desktop_.clear();
  }

  if (process_handle != nullptr) {
    CloseHandle(process_handle);
  }
  if (stop_event_handle != nullptr) {
    CloseHandle(stop_event_handle);
  }
}

void CrossDeskServiceHost::StopSessionHelper() {
  HANDLE process_handle = nullptr;
  HANDLE stop_event_handle = nullptr;

  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    process_handle = session_helper_process_handle_;
    stop_event_handle = session_helper_stop_event_;
    session_helper_process_handle_ = nullptr;
    session_helper_stop_event_ = nullptr;
    session_helper_running_ = false;
    session_helper_process_id_ = 0;
    session_helper_started_at_tick_ = 0;
    ResetSessionHelperReportedStateLocked(nullptr, 0);
  }

  if (stop_event_handle != nullptr) {
    SetEvent(stop_event_handle);
  }

  if (process_handle != nullptr) {
    if (WaitForSingleObject(process_handle, 3000) == WAIT_TIMEOUT) {
      TerminateProcess(process_handle, ERROR_PROCESS_ABORTED);
      WaitForSingleObject(process_handle, 1000);
    }
  }

  if (process_handle != nullptr) {
    CloseHandle(process_handle);
  }
  if (stop_event_handle != nullptr) {
    CloseHandle(stop_event_handle);
  }
}

void CrossDeskServiceHost::StopSecureInputHelper() {
  HANDLE process_handle = nullptr;
  HANDLE stop_event_handle = nullptr;

  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    process_handle = secure_input_helper_process_handle_;
    stop_event_handle = secure_input_helper_stop_event_;
    secure_input_helper_process_handle_ = nullptr;
    secure_input_helper_stop_event_ = nullptr;
    secure_input_helper_running_ = false;
    secure_input_helper_process_id_ = 0;
    secure_input_helper_started_at_tick_ = 0;
    secure_input_helper_interactive_stage_.clear();
    secure_input_helper_interactive_desktop_.clear();
  }

  if (stop_event_handle != nullptr) {
    SetEvent(stop_event_handle);
  }

  if (process_handle != nullptr) {
    if (WaitForSingleObject(process_handle, 3000) == WAIT_TIMEOUT) {
      TerminateProcess(process_handle, ERROR_PROCESS_ABORTED);
      WaitForSingleObject(process_handle, 1000);
    }
  }

  if (process_handle != nullptr) {
    CloseHandle(process_handle);
  }
  if (stop_event_handle != nullptr) {
    CloseHandle(stop_event_handle);
  }
}

bool CrossDeskServiceHost::LaunchSessionHelper(DWORD session_id) {
  std::wstring helper_path = GetSessionHelperPath();
  if (helper_path.empty() || !std::filesystem::exists(helper_path)) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    session_helper_last_error_ = "helper_binary_missing";
    session_helper_last_error_code_ = ERROR_FILE_NOT_FOUND;
    return false;
  }

  std::wstring stop_event_name = GetSessionHelperStopEventName(session_id);
  KernelObjectSecurityAttributes event_security;
  SECURITY_ATTRIBUTES* event_attributes = nullptr;
  if (event_security.Initialize()) {
    event_attributes = event_security.get();
  }

  HANDLE stop_event_handle =
      CreateEventW(event_attributes, TRUE, FALSE, stop_event_name.c_str());
  if (stop_event_handle == nullptr) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    session_helper_last_error_ = "create_helper_stop_event_failed";
    session_helper_last_error_code_ = GetLastError();
    return false;
  }

  std::wstring command_line =
      QuoteWindowsArgument(helper_path) + L" --session-helper --session-id " +
      std::to_wstring(session_id) + L" --stop-event " +
      QuoteWindowsArgument(stop_event_name) + L" --service-lifetime " +
      QuoteWindowsArgument(lifetime_mutex_name_);
  std::wstring mutable_command_line = command_line;

  STARTUPINFOW startup_info{};
  startup_info.cb = sizeof(startup_info);
  startup_info.lpDesktop = const_cast<LPWSTR>(L"winsta0\\default");
  PROCESS_INFORMATION process_info{};
  BOOL created = FALSE;

  if (console_mode_ && process_session_id_ == session_id) {
    created = CreateProcessW(helper_path.c_str(), mutable_command_line.data(),
                             nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                             nullptr, &startup_info, &process_info);
  } else {
    HANDLE user_token = nullptr;
    HANDLE primary_token = nullptr;
    ScopedEnvironmentBlock environment_block;

    if (!WTSQueryUserToken(session_id, &user_token)) {
      DWORD error = GetLastError();
      CloseHandle(stop_event_handle);
      std::lock_guard<std::mutex> lock(state_mutex_);
      session_helper_last_error_ = "wts_query_user_token_failed";
      session_helper_last_error_code_ = error;
      return false;
    }

    BOOL duplicated = DuplicateTokenEx(
        user_token,
        TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_QUERY |
            TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_SESSIONID,
        nullptr, SecurityImpersonation, TokenPrimary, &primary_token);
    CloseHandle(user_token);
    if (!duplicated) {
      DWORD error = GetLastError();
      CloseHandle(stop_event_handle);
      std::lock_guard<std::mutex> lock(state_mutex_);
      session_helper_last_error_ = "duplicate_token_failed";
      session_helper_last_error_code_ = error;
      return false;
    }

    CreateEnvironmentBlock(&environment_block.environment, primary_token,
                           FALSE);
    created = CreateProcessAsUserW(
        primary_token, helper_path.c_str(), mutable_command_line.data(),
        nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
        environment_block.environment, nullptr, &startup_info, &process_info);
    DWORD error = created ? ERROR_SUCCESS : GetLastError();
    CloseHandle(primary_token);
    if (!created) {
      CloseHandle(stop_event_handle);
      std::lock_guard<std::mutex> lock(state_mutex_);
      session_helper_last_error_ = "create_process_as_user_failed";
      session_helper_last_error_code_ = error;
      return false;
    }
  }

  if (!created) {
    CloseHandle(stop_event_handle);
    LOG_ERROR("Could not launch a supervised session helper, session={}",
              session_id);
    return false;
  }

  CloseHandle(process_info.hThread);
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    session_helper_process_handle_ = process_info.hProcess;
    session_helper_stop_event_ = stop_event_handle;
    session_helper_process_id_ = process_info.dwProcessId;
    session_helper_session_id_ = session_id;
    session_helper_exit_code_ = STILL_ACTIVE;
    session_helper_last_error_code_ = 0;
    session_helper_last_error_.clear();
    session_helper_running_ = true;
    session_helper_started_at_tick_ = GetTickCount64();
  }

  LOG_INFO("Session helper started: session_id={}, pid={}", session_id,
           process_info.dwProcessId);
  return true;
}

bool CrossDeskServiceHost::LaunchSecureInputHelper(
    DWORD session_id, const std::string& interactive_stage,
    const std::string& interactive_desktop) {
  std::wstring helper_path = GetSecureInputHelperPath();
  if (helper_path.empty() || !std::filesystem::exists(helper_path)) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    secure_input_helper_last_error_ = "secure_input_helper_binary_missing";
    secure_input_helper_last_error_code_ = ERROR_FILE_NOT_FOUND;
    return false;
  }

  std::wstring stop_event_name = GetSecureInputHelperStopEventName(session_id);
  KernelObjectSecurityAttributes event_security;
  SECURITY_ATTRIBUTES* event_attributes = nullptr;
  if (event_security.Initialize()) {
    event_attributes = event_security.get();
  }

  HANDLE stop_event_handle =
      CreateEventW(event_attributes, TRUE, FALSE, stop_event_name.c_str());
  if (stop_event_handle == nullptr) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    secure_input_helper_last_error_ =
        "create_secure_input_helper_stop_event_failed";
    secure_input_helper_last_error_code_ = GetLastError();
    return false;
  }

  std::wstring command_line =
      QuoteWindowsArgument(helper_path) +
      L" --secure-input-helper --session-id " + std::to_wstring(session_id) +
      L" --stop-event " + QuoteWindowsArgument(stop_event_name) +
      L" --service-lifetime " + QuoteWindowsArgument(lifetime_mutex_name_);
  std::wstring mutable_command_line = command_line;

  STARTUPINFOW startup_info{};
  startup_info.cb = sizeof(startup_info);
  std::wstring secure_input_helper_desktop =
      SecureInputHelperDesktopForStage(interactive_stage, interactive_desktop);
  startup_info.lpDesktop =
      const_cast<LPWSTR>(secure_input_helper_desktop.c_str());
  PROCESS_INFORMATION process_info{};
  BOOL created = FALSE;

  if (console_mode_ && process_session_id_ == session_id) {
    created = CreateProcessW(helper_path.c_str(), mutable_command_line.data(),
                             nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                             nullptr, &startup_info, &process_info);
  } else {
    HANDLE primary_token = nullptr;
    ScopedEnvironmentBlock environment_block;
    DWORD error = 0;
    if (!CreateSessionSystemToken(session_id, &primary_token, &error)) {
      CloseHandle(stop_event_handle);
      std::lock_guard<std::mutex> lock(state_mutex_);
      secure_input_helper_last_error_ = "create_session_system_token_failed";
      secure_input_helper_last_error_code_ = error;
      return false;
    }

    CreateEnvironmentBlock(&environment_block.environment, primary_token,
                           FALSE);
    created = CreateProcessAsUserW(
        primary_token, helper_path.c_str(), mutable_command_line.data(),
        nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
        environment_block.environment, nullptr, &startup_info, &process_info);
    error = created ? ERROR_SUCCESS : GetLastError();
    CloseHandle(primary_token);
    if (!created) {
      CloseHandle(stop_event_handle);
      std::lock_guard<std::mutex> lock(state_mutex_);
      secure_input_helper_last_error_ = "create_secure_input_helper_failed";
      secure_input_helper_last_error_code_ = error;
      return false;
    }
  }

  if (!created) {
    CloseHandle(stop_event_handle);
    LOG_ERROR("Could not launch a supervised session helper, session={}",
              session_id);
    return false;
  }

  CloseHandle(process_info.hThread);
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    secure_input_helper_process_handle_ = process_info.hProcess;
    secure_input_helper_stop_event_ = stop_event_handle;
    secure_input_helper_process_id_ = process_info.dwProcessId;
    secure_input_helper_session_id_ = session_id;
    secure_input_helper_exit_code_ = STILL_ACTIVE;
    secure_input_helper_last_error_code_ = 0;
    secure_input_helper_last_error_.clear();
    secure_input_helper_running_ = true;
    secure_input_helper_started_at_tick_ = GetTickCount64();
    secure_input_helper_interactive_stage_ = interactive_stage;
    secure_input_helper_interactive_desktop_ = interactive_desktop;
  }

  LOG_INFO(
      "Secure input helper started: session_id={}, pid={}, stage='{}', "
      "interactive_desktop='{}', desktop='{}'",
      session_id, process_info.dwProcessId, interactive_stage,
      interactive_desktop, WideToUtf8(secure_input_helper_desktop));
  return true;
}

void CrossDeskServiceHost::EnsureSessionHelper() {
  ReapSessionHelper();

  DWORD target_session_id = 0xFFFFFFFF;
  bool has_active_user = false;
  bool already_running = false;

  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    target_session_id = active_session_id_;
    has_active_user = !prelogin_;
    already_running = session_helper_running_ &&
                      session_helper_session_id_ == target_session_id;
  }

  if (already_running) {
    return;
  }

  if (target_session_id == 0xFFFFFFFF || !has_active_user) {
    StopSessionHelper();
    std::lock_guard<std::mutex> lock(state_mutex_);
    session_helper_last_error_ = target_session_id == 0xFFFFFFFF
                                     ? "no_active_console_session"
                                     : "no_active_user_session";
    session_helper_last_error_code_ = 0;
    return;
  }

  StopSessionHelper();
  LaunchSessionHelper(target_session_id);
}

void CrossDeskServiceHost::RefreshSessionHelperReportedState() {
  DWORD target_session_id = 0xFFFFFFFF;
  DWORD helper_pid = 0;
  uint64_t generation = 0;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    target_session_id = session_helper_session_id_;
    if (session_helper_running_) helper_pid = session_helper_process_id_;
    generation = session_state_generation_;
  }

  if (!helper_pid || target_session_id == 0xFFFFFFFF) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (generation != session_state_generation_) return;
    ResetSessionHelperReportedStateLocked("helper_not_running", 0);
    return;
  }

  std::string response = QueryNamedPipeMessage(
      GetCrossDeskSessionHelperPipeName(target_session_id),
      kCrossDeskSessionHelperStatusCommand, 300, helper_pid);
  Json json = Json::parse(response, nullptr, false);
  if (json.is_discarded()) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (generation != session_state_generation_) return;
    ResetSessionHelperReportedStateLocked("invalid_helper_status_json", 0);
    return;
  }

  if (!json.value("ok", false)) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (generation != session_state_generation_) return;
    const std::string error =
        json.value("error", std::string("helper_status_failed"));
    ResetSessionHelperReportedStateLocked(
        error.c_str(), json.value("code", static_cast<DWORD>(0)));
    return;
  }

  std::lock_guard<std::mutex> lock(state_mutex_);
  if (generation != session_state_generation_) return;
  if (target_session_id != active_session_id_ ||
      target_session_id != session_helper_session_id_ ||
      json.value("session_id", static_cast<DWORD>(0xFFFFFFFF)) !=
          target_session_id ||
      json.value("process_id", 0u) != session_helper_process_id_) {
    ResetSessionHelperReportedStateLocked("helper_session_mismatch", 0);
    return;
  }
  if (!IsCurrentDesktopSample(
          json.value("sample_started_tick", uint64_t{0}),
          last_session_transition_tick_, session_lock_state_known_,
          session_locked_, json.value("session_locked", false))) {
    if (session_helper_status_error_ != "stale_helper_state") {
      LOG_DEBUG("Ignoring stale helper desktop sample: sample_tick={}, "
                "transition_tick={}, helper_locked={}, session_locked={}",
                json.value("sample_started_tick", uint64_t{0}),
                last_session_transition_tick_, json.value("session_locked", false),
                session_locked_);
    }
    ResetSessionHelperReportedStateLocked("stale_helper_state", 0);
    return;
  }
  session_helper_status_ok_ = true;
  session_helper_status_error_.clear();
  session_helper_status_error_code_ = 0;
  session_helper_report_session_id_ =
      json.value("session_id", static_cast<DWORD>(0xFFFFFFFF));
  session_helper_report_process_id_ = json.value("process_id", 0u);
  session_helper_report_session_locked_ = json.value("session_locked", false);
  session_helper_report_input_desktop_available_ =
      json.value("input_desktop_available", false);
  session_helper_report_input_desktop_error_code_ =
      json.value("input_desktop_error_code", 0u);
  session_helper_report_input_desktop_ =
      json.value("input_desktop", std::string());
  session_helper_report_lock_app_visible_ =
      json.value("lock_app_visible", false);
  session_helper_report_logon_ui_visible_ =
      json.value("logon_ui_visible", false);
  session_helper_report_consent_ui_visible_ =
      json.value("consent_ui_visible", false);
  session_helper_report_secure_desktop_active_ =
      json.value("secure_desktop_active", false);
  session_helper_report_credential_ui_visible_ =
      json.value("credential_ui_visible", false);
  session_helper_report_unlock_ui_visible_ =
      json.value("unlock_ui_visible", false);
  session_helper_report_interactive_stage_ =
      json.value("interactive_stage", std::string());
  session_helper_report_state_age_ms_ = json.value("state_age_ms", 0ull);
  session_helper_report_uptime_ms_ = json.value("uptime_ms", 0ull);
  UpdateSasSecureDesktopGraceLocked(session_helper_report_interactive_stage_);
}

void CrossDeskServiceHost::RecordSessionEvent(DWORD event_type,
                                              DWORD session_id) {
  if (event_type == WTS_SESSION_LOGOFF) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if (session_id == active_session_id_) ++unattended_logoff_generation_;
  }
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    last_session_event_type_ = event_type;
    if (event_type == WTS_REMOTE_CONNECT || event_type == WTS_REMOTE_DISCONNECT)
      rdp_sessions_.insert(session_id);
    else if (event_type == WTS_CONSOLE_CONNECT || event_type == WTS_SESSION_LOGOFF)
      rdp_sessions_.erase(session_id);
    ++session_state_generation_;
    last_session_event_session_id_ = session_id;
    const DWORD previous_session_id = active_session_id_;
    active_session_id_ = WTSGetActiveConsoleSessionId();
    if (active_session_id_ != previous_session_id) {
      ResetSessionHelperReportedStateLocked("session_changed", 0);
      sas_secure_desktop_until_tick_ = 0;
      sas_secure_desktop_seen_ = false;
      user_desktop_input_until_tick_ = 0;
    }
    if (session_id == active_session_id_) {
      if (event_type == WTS_SESSION_LOGOFF) {
        user_desktop_input_until_tick_ = 0;
      }
      // Do not let an older helper sample override a session notification.
      ResetSessionHelperReportedStateLocked("session_event", 0);
      last_session_transition_tick_ = GetTickCount64();
      if (event_type == WTS_SESSION_LOCK) {
        session_locked_ = true;
        session_lock_state_known_ = true;
      }
      if (event_type == WTS_SESSION_UNLOCK || event_type == WTS_SESSION_LOGON) {
        session_locked_ = false;
        session_lock_state_known_ = true;
        sas_secure_desktop_until_tick_ = 0;
        sas_secure_desktop_seen_ = false;
      }
    }
  }

  LOG_INFO("Session event: type={}, session_id={}, active_session_id={}",
           SessionEventToString(event_type), session_id, WTSGetActiveConsoleSessionId());
  WakeSessionState();
  if (client_process_monitor_event_) SetEvent(client_process_monitor_event_);
}

std::string CrossDeskServiceHost::HandleIpcCommand(const std::string& command,
                                                 DWORD client_session_id,
                                                 HANDLE client_pipe) {
  // Ping and status remain available to diagnostic tools. An authenticated
  // user's session ID alone does not authorize privileged input. Only the
  // installed GUI and the service CLI in this protected directory can send it.
  if (command != "ping" && command != "status" && command != kRdpHandoffCommand) {
    static const auto directory = std::filesystem::path(GetCurrentExecutablePathW()).parent_path();
    ULONG pid = 0;
    const bool provision = command.rfind(kProvisionMttVddPrefix, 0) == 0;
    if (!GetNamedPipeClientProcessId(client_pipe, &pid) ||
        !input_service::IsSiblingClient(pid, directory, !provision))
      return BuildErrorJson("service_client_denied", ERROR_ACCESS_DENIED);
    if (provision) {
      if (console_mode_) return BuildErrorJson("service_required", ERROR_ACCESS_DENIED);
      return LaunchMttVddHelper(client_session_id, pid,
                               command.substr(sizeof(kProvisionMttVddPrefix) - 1));
    }
    if (command == kGpuClassHighCommand || command == kGpuClassRealtimeCommand) {
      const bool realtime = command == kGpuClassRealtimeCommand;
      const HANDLE process = OpenProcess(
          PROCESS_SET_INFORMATION | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
      const bool raised = process && SetGpuSchedulingClass(process, realtime);
      const DWORD error = raised ? ERROR_SUCCESS : GetLastError();
      if (process) CloseHandle(process);
      LOG_INFO("GPU scheduling class for pid {}: {}, raised={}", pid,
               realtime ? "realtime" : "high", raised);
      return raised ? "{\"ok\":true}" : BuildErrorJson("gpu_class_failed", error);
    }
    if (command == "gui-signaling-changed" && client_process_monitor_event_) {
      SetEvent(client_process_monitor_event_);
      return "{\"ok\":true}";
    }
    if (command == "ping-input") return "{\"ok\":true,\"reply\":\"pong\"}";
    if (command.rfind(kPadPrefix, 0) == 0) {
      bool locked = true;
      if (console_mode_ || client_session_id == 0xFFFFFFFF ||
          client_session_id != WTSGetActiveConsoleSessionId() ||
          !QuerySessionLockState(client_session_id, &locked) || locked)
        return BuildErrorJson("touchpad_session_denied", ERROR_ACCESS_DENIED);
      {
        std::lock_guard guard(state_mutex_);
        if (GetEffectiveSessionLockedLocked() || HasSecureInputUiLocked())
          return BuildErrorJson("touchpad_desktop_denied", ERROR_ACCESS_DENIED);
      }
      static trackpad::ServiceDevice touchpad;
      const auto payload = command.substr(sizeof(kPadPrefix)-1);
      const bool probe = payload == "probe";
      std::array<uint8_t, PAD_BYTES> report{};
      if (!probe) {
        if (payload.size() != report.size()*2)
          return BuildErrorJson("invalid_touchpad_frame", ERROR_INVALID_PARAMETER);
        for (size_t i=0; i<payload.size(); ++i) {
          const char c = payload[i];
          const int digit = c >= '0' && c <= '9' ? c-'0' : c >= 'a' && c <= 'f' ? c-'a'+10 : -1;
          if (digit < 0) return BuildErrorJson("invalid_touchpad_frame", ERROR_INVALID_PARAMETER);
          report[i/2] = static_cast<uint8_t>(report[i/2]*16 + digit);
        }
      }
      return touchpad.Send(pid, probe ? nullptr : report.data()) ? "{\"ok\":true}" :
          BuildErrorJson("precision_touchpad_unavailable", ERROR_DEVICE_NOT_CONNECTED);
    }
    if (command.rfind(kVirtualKeyboardPrefix, 0) == 0)
      return WriteVirtualKeyboard(client_session_id, pid,
                                  command.substr(sizeof(kVirtualKeyboardPrefix) - 1));
  }
  // Password text is case/whitespace sensitive. Parse before normalizing the
  // legacy command verbs, and never accept the caller's desktop selection.
  if (command.rfind(kSecureTextInputCommandPrefix, 0) == 0) {
    SecureTextInputRequest request;
    if (!ParseSecureTextInputCommand(command, request))
      return BuildErrorJson("invalid_text_input");
    return SendSecureDesktopTextInput(client_session_id, request.text);
  }
  std::string normalized = ToLower(Trim(command));
  if (normalized == kRdpHandoffCommand) {
    bool observed_rdp = false;
    {
      std::lock_guard<std::mutex> lock(state_mutex_);
      observed_rdp = rdp_sessions_.count(client_session_id) != 0;
    }
    const auto result = HandoffDisconnectedRdpSession(client_pipe, client_session_id,
                                                     observed_rdp);
    if (result.error) {
      LOG_WARN("RDP handoff refused: session_id={}, error={}, code={}",
               client_session_id, result.error, result.error_code);
      return BuildErrorJson(result.error, result.error_code);
    }
    LOG_INFO("RDP handoff accepted: session_id={}, already_console={}",
             client_session_id, result.already_console);
    WakeSessionState();
    return Json{{"ok", true}, {"rdp_handoff", result.already_console ?
                  "already_console" : "requested"}, {"session_id", client_session_id}}.dump();
  }
  if (normalized == "ping") {
    return "{\"ok\":true,\"reply\":\"pong\"}";
  }
  if (normalized == "status") {
    return BuildStatusResponse(client_session_id);
  }
  if (normalized == "sas") {
    return SendSecureAttentionSequence(client_session_id);
  }
  int key_code = 0;
  bool is_down = false;
  uint32_t scan_code = 0;
  bool extended = false;
  if (ParseSecureDesktopKeyboardIpcCommand(normalized, &key_code, &is_down,
                                           &scan_code, &extended)) {
    return SendSecureDesktopKeyboardInput(client_session_id, key_code, is_down,
                                           scan_code, extended);
  }
  SecureDesktopMouseRequest mouse_request;
  if (ParseSecureDesktopMouseIpcCommand(normalized, &mouse_request)) {
    return SendSecureDesktopMouseInput(
        client_session_id, mouse_request.x, mouse_request.y,
        mouse_request.wheel, mouse_request.flag, mouse_request.wheel_units,
        mouse_request.has_wheel_units);
  }
  return BuildErrorJson("unknown_command");
}

std::string CrossDeskServiceHost::WriteVirtualKeyboard(
    DWORD client_session_id, DWORD client_pid, const std::string& hex) {
  virtual_keyboard::State state{};
  if (hex.size() != state.size() * 2)
    return BuildErrorJson("invalid_virtual_keyboard_state", ERROR_INVALID_PARAMETER);
  for (size_t index = 0; index < state.size(); ++index) {
    const auto digit = [&](size_t offset) {
      const char c = hex[index * 2 + offset];
      return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    };
    if (digit(0) < 0 || digit(1) < 0)
      return BuildErrorJson("invalid_virtual_keyboard_state", ERROR_INVALID_PARAMETER);
    state[index] = static_cast<uint8_t>(digit(0) * 16 + digit(1));
  }
  // The keyboard types at the console, so only a client there may use it.
  if (client_session_id == 0xFFFFFFFF ||
      client_session_id != WTSGetActiveConsoleSessionId())
    return BuildErrorJson("service_session_mismatch", ERROR_ACCESS_DENIED);
  std::unique_lock<std::mutex> lock(keyboard_->mutex, std::try_to_lock);
  if (!lock.owns_lock()) return BuildErrorJson("virtual_keyboard_busy", ERROR_BUSY);
  const DWORD error = keyboard_->device.Write(state);
  if (error != ERROR_SUCCESS)
    return BuildErrorJson("virtual_keyboard_unavailable", error);
  const bool held = state != virtual_keyboard::State{};
  if (keyboard_->owner && (!held || keyboard_->owner_pid != client_pid)) {
    CloseHandle(keyboard_->owner);
    keyboard_->owner = nullptr;
  }
  if (held && !keyboard_->owner) {
    keyboard_->owner = OpenProcess(SYNCHRONIZE, FALSE, client_pid);
    keyboard_->owner_pid = client_pid;
  }
  return "{\"ok\":true}";
}

void CrossDeskServiceHost::ReleaseAbandonedVirtualKeys() {
  std::unique_lock<std::mutex> lock(keyboard_->mutex, std::try_to_lock);
  if (!lock.owns_lock() || !keyboard_->owner ||
      WaitForSingleObject(keyboard_->owner, 0) == WAIT_TIMEOUT)
    return;
  LOG_WARN("Releasing virtual keyboard keys of an exited client");
  keyboard_->device.Write({});
  CloseHandle(keyboard_->owner);
  keyboard_->owner = nullptr;
}

void CrossDeskServiceHost::WakeSessionState() {
  if (session_state_event_) SetEvent(session_state_event_);
}

void CrossDeskServiceHost::SessionStateLoop() {
  HANDLE events[] = {stop_event_, session_state_event_};
  while (WaitForSingleObject(stop_event_, 0) != WAIT_OBJECT_0) {
    RefreshInteractiveState();
    ReleaseAbandonedVirtualKeys();
    if (WaitForMultipleObjects(2, events, FALSE, 250) == WAIT_OBJECT_0) break;
  }
}

void CrossDeskServiceHost::RefreshInteractiveState() {
  ReapSecureInputHelper();
  ReapSessionHelper();
  RefreshSessionState();
  EnsureSessionHelper();
  RefreshSessionHelperReportedState();
  bool keep_secure_input_helper = false;
  bool launch_secure_input_helper = false;
  DWORD secure_input_target_session_id = 0xFFFFFFFF;
  std::string secure_input_interactive_stage;
  std::string secure_input_interactive_desktop;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    secure_input_target_session_id = active_session_id_;
    secure_input_interactive_stage = ResolveInteractiveStageLocked();
    secure_input_interactive_desktop =
        ResolveInteractiveDesktopLocked(secure_input_interactive_stage);
    keep_secure_input_helper =
        ShouldKeepSecureInputHelperLocked(secure_input_target_session_id);
    launch_secure_input_helper =
        keep_secure_input_helper &&
        (!secure_input_helper_running_ ||
         secure_input_helper_session_id_ != secure_input_target_session_id);
  }

  if (keep_secure_input_helper) {
    if (launch_secure_input_helper) {
      StopSecureInputHelper();
      LaunchSecureInputHelper(secure_input_target_session_id,
                              secure_input_interactive_stage,
                              secure_input_interactive_desktop);
    }
  } else {
    StopSecureInputHelper();
  }
}

std::string CrossDeskServiceHost::BuildStatusResponse(DWORD client_session_id) {
  std::lock_guard<std::mutex> lock(state_mutex_);
  if (client_session_id == 0xFFFFFFFF ||
      active_session_id_ != client_session_id ||
      client_session_id != WTSGetActiveConsoleSessionId()) {
    return BuildErrorJson("service_session_mismatch");
  }
  std::string username_utf8 = EscapeJsonString(session_username_);
  std::string input_desktop = EscapeJsonString(input_desktop_name_);
  std::string last_sas_error = EscapeJsonString(last_sas_error_);
  std::string session_helper_last_error =
      EscapeJsonString(session_helper_last_error_);
  std::string session_helper_status_error =
      EscapeJsonString(session_helper_status_error_);
  std::string session_helper_path =
      EscapeJsonString(WideToUtf8(GetSessionHelperPath()));
  std::string secure_input_helper_path =
      EscapeJsonString(WideToUtf8(GetSecureInputHelperPath()));
  std::string helper_input_desktop =
      EscapeJsonString(session_helper_report_input_desktop_);
  std::string secure_input_helper_last_error =
      EscapeJsonString(secure_input_helper_last_error_);
  std::string secure_input_helper_interactive_stage =
      EscapeJsonString(secure_input_helper_interactive_stage_);
  std::string secure_input_helper_interactive_desktop =
      EscapeJsonString(secure_input_helper_interactive_desktop_);
  bool interactive_state_ready = session_helper_status_ok_;
  const bool sas_secure_desktop_grace_active =
      IsSasSecureDesktopGraceActiveLocked();
  const char* interactive_state_source =
      interactive_state_ready ? "session-helper" : "service-host";
  const bool effective_session_locked = GetEffectiveSessionLockedLocked();
  const bool interactive_lock_screen_visible =
      interactive_state_ready
          ? (effective_session_locked && IsHelperReportingLockScreenLocked())
          : false;
  const bool service_host_credential_ui_visible =
      IsCredentialUiVisible(prelogin_, session_locked_, logon_ui_visible_,
                            consent_ui_visible_,
                            input_desktop_available_,
                            secure_desktop_active_);
  bool credential_ui_visible =
      interactive_state_ready ? session_helper_report_credential_ui_visible_
                              : service_host_credential_ui_visible;
  bool unlock_ui_visible = interactive_state_ready
                               ? session_helper_report_unlock_ui_visible_
                               : (credential_ui_visible ||
                                  secure_desktop_active_);
  unlock_ui_visible = unlock_ui_visible || sas_secure_desktop_grace_active;
  bool interactive_secure_desktop_active =
      interactive_state_ready ? session_helper_report_secure_desktop_active_
                              : secure_desktop_active_;
  interactive_secure_desktop_active =
      interactive_secure_desktop_active || sas_secure_desktop_grace_active;
  bool interactive_logon_ui_visible =
      credential_ui_visible;
  bool interactive_session_locked = effective_session_locked ||
                                    interactive_lock_screen_visible ||
                                    unlock_ui_visible ||
                                    sas_secure_desktop_grace_active;
  std::string interactive_input_desktop = EscapeJsonString(
      interactive_state_ready ? session_helper_report_input_desktop_
                              : input_desktop_name_);
  std::string raw_interactive_stage = ResolveInteractiveStageLocked();
  std::string interactive_stage = EscapeJsonString(raw_interactive_stage);
  std::ostringstream stream;
  stream << "{\"ok\":true,\"service\":\"CrossDeskService\""
         << ",\"active_session_id\":" << active_session_id_
         << ",\"process_session_id\":" << process_session_id_
         << ",\"session_locked\":" << (session_locked_ ? "true" : "false")
         << ",\"interactive_state_ready\":"
         << (interactive_state_ready ? "true" : "false")
         << ",\"interactive_state_source\":\"" << interactive_state_source
         << "\""
         << ",\"interactive_session_locked\":"
         << (interactive_session_locked ? "true" : "false")
         << ",\"interactive_stage\":\"" << interactive_stage << "\""
         << ",\"interactive_input_desktop\":\"" << interactive_input_desktop
         << "\""
         << ",\"interactive_lock_screen_visible\":"
         << (interactive_lock_screen_visible ? "true" : "false")
         << ",\"interactive_logon_ui_visible\":"
         << (interactive_logon_ui_visible ? "true" : "false")
         << ",\"interactive_secure_desktop_active\":"
         << (interactive_secure_desktop_active ? "true" : "false")
         << ",\"sas_secure_desktop_grace_active\":"
         << (sas_secure_desktop_grace_active ? "true" : "false")
         << ",\"unlock_ui_visible\":" << (unlock_ui_visible ? "true" : "false")
         << ",\"credential_ui_visible\":"
         << (credential_ui_visible ? "true" : "false")
         << ",\"consent_ui_visible\":"
         << (consent_ui_visible_ ? "true" : "false")
         << ",\"password_box_visible\":"
         << (credential_ui_visible ? "true" : "false")
         << ",\"logon_ui_visible\":" << (logon_ui_visible_ ? "true" : "false")
         << ",\"secure_desktop_active\":"
         << (secure_desktop_active_ ? "true" : "false")
         << ",\"input_desktop_available\":"
         << (input_desktop_available_ ? "true" : "false")
         << ",\"input_desktop_error_code\":" << input_desktop_error_code_
         << ",\"input_desktop\":\"" << input_desktop << "\""
         << ",\"prelogin\":" << (prelogin_ ? "true" : "false")
         << ",\"session_user\":\"" << username_utf8 << "\""
         << ",\"session_helper_path\":\"" << session_helper_path << "\""
         << ",\"session_helper_running\":"
         << (session_helper_running_ ? "true" : "false")
         << ",\"session_helper_pid\":" << session_helper_process_id_
         << ",\"session_helper_session_id\":" << session_helper_session_id_
         << ",\"session_helper_exit_code\":" << session_helper_exit_code_
         << ",\"session_helper_last_error\":\"" << session_helper_last_error
         << "\""
         << ",\"session_helper_last_error_code\":"
         << session_helper_last_error_code_ << ",\"session_helper_status_ok\":"
         << (session_helper_status_ok_ ? "true" : "false")
         << ",\"session_helper_status_error\":\"" << session_helper_status_error
         << "\""
         << ",\"session_helper_status_error_code\":"
         << session_helper_status_error_code_
         << ",\"session_helper_report_session_id\":"
         << session_helper_report_session_id_
         << ",\"session_helper_report_process_id\":"
         << session_helper_report_process_id_
         << ",\"session_helper_report_session_locked\":"
         << (session_helper_report_session_locked_ ? "true" : "false")
         << ",\"session_helper_report_input_desktop_available\":"
         << (session_helper_report_input_desktop_available_ ? "true" : "false")
         << ",\"session_helper_report_input_desktop_error_code\":"
         << session_helper_report_input_desktop_error_code_
         << ",\"session_helper_report_input_desktop\":\""
         << helper_input_desktop << "\""
         << ",\"session_helper_report_lock_app_visible\":"
         << (session_helper_report_lock_app_visible_ ? "true" : "false")
         << ",\"session_helper_report_logon_ui_visible\":"
         << (session_helper_report_logon_ui_visible_ ? "true" : "false")
         << ",\"session_helper_report_consent_ui_visible\":"
         << (session_helper_report_consent_ui_visible_ ? "true" : "false")
         << ",\"session_helper_report_secure_desktop_active\":"
         << (session_helper_report_secure_desktop_active_ ? "true" : "false")
         << ",\"session_helper_report_credential_ui_visible\":"
         << (session_helper_report_credential_ui_visible_ ? "true" : "false")
         << ",\"session_helper_report_unlock_ui_visible\":"
         << (session_helper_report_unlock_ui_visible_ ? "true" : "false")
         << ",\"session_helper_report_interactive_stage\":\""
         << EscapeJsonString(session_helper_report_interactive_stage_) << "\""
         << ",\"session_helper_report_state_age_ms\":"
         << session_helper_report_state_age_ms_
         << ",\"session_helper_report_uptime_ms\":"
         << session_helper_report_uptime_ms_ << ",\"session_helper_uptime_ms\":"
         << (session_helper_started_at_tick_ >= started_at_tick_
                 ? (GetTickCount64() - session_helper_started_at_tick_)
                 : 0)
         << ",\"secure_input_helper_path\":\"" << secure_input_helper_path
         << "\""
         << ",\"secure_input_helper_running\":"
         << (secure_input_helper_running_ ? "true" : "false")
         << ",\"secure_input_helper_pid\":" << secure_input_helper_process_id_
         << ",\"secure_input_helper_session_id\":"
         << secure_input_helper_session_id_
         << ",\"secure_input_helper_exit_code\":"
         << secure_input_helper_exit_code_
         << ",\"secure_input_helper_last_error\":\""
         << secure_input_helper_last_error << "\""
         << ",\"secure_input_helper_last_error_code\":"
         << secure_input_helper_last_error_code_
         << ",\"secure_input_helper_stage\":\""
         << secure_input_helper_interactive_stage << "\""
         << ",\"secure_input_helper_desktop\":\""
         << secure_input_helper_interactive_desktop << "\""
         << ",\"secure_input_helper_uptime_ms\":"
         << (secure_input_helper_started_at_tick_ >= started_at_tick_
                 ? (GetTickCount64() - secure_input_helper_started_at_tick_)
                 : 0)
         << ",\"last_sas_success\":" << (last_sas_success_ ? "true" : "false")
         << ",\"last_sas_error\":\"" << last_sas_error << "\""
         << ",\"last_sas_error_code\":" << last_sas_error_code_
         << ",\"last_sas_uptime_ms\":"
         << (last_sas_tick_ >= started_at_tick_
                 ? (last_sas_tick_ - started_at_tick_)
                 : 0)
         << ",\"last_session_event\":\""
         << SessionEventToString(last_session_event_type_) << "\""
         << ",\"last_session_event_id\":" << last_session_event_type_
         << ",\"last_session_id\":" << last_session_event_session_id_
         << ",\"uptime_ms\":"
         << (GetTickCount64() >= started_at_tick_
                 ? (GetTickCount64() - started_at_tick_)
                 : 0)
         << "}";
  return stream.str();
}

std::string CrossDeskServiceHost::SendSecureAttentionSequence(
    DWORD client_session_id) {
  if (client_session_id == 0xFFFFFFFF ||
      client_session_id != WTSGetActiveConsoleSessionId()) {
    return BuildErrorJson("service_session_mismatch");
  }
  LOG_INFO("Received SAS request for session_id={}", client_session_id);
  SasResult result = SendSasNow();
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    const ULONGLONG now = GetTickCount64();
    last_sas_tick_ = now;
    last_sas_success_ = result.success;
    last_sas_error_code_ = result.error_code;
    last_sas_error_ = result.error;
    sas_secure_desktop_until_tick_ =
        result.success ? now + kSasSecureDesktopGraceMs : 0;
    sas_secure_desktop_seen_ = false;
  }

  if (!result.success) {
    return BuildErrorJson(result.error.c_str(), result.error_code);
  }
  WakeSessionState();
  return "{\"ok\":true,\"sent\":\"sas\"}";
}

std::string CrossDeskServiceHost::ResolveSecureInputTarget(
    DWORD client_session_id, SecureInputTarget& target) {
  // Reap a crashed or terminated helper immediately so callers get a fast
  // retry signal and SessionStateLoop respawns it instead of stalling on a
  // dead pipe for 1000ms.
  ReapSecureInputHelper();
  bool helper_running = false;
  bool can_inject = false;
  {
    std::lock_guard<std::mutex> lock(state_mutex_);
    target.session_id = active_session_id_;
    if (target.session_id == 0xFFFFFFFF) {
      return BuildErrorJson("no_active_console_session");
    }
    if (target.session_id != client_session_id ||
        client_session_id != WTSGetActiveConsoleSessionId()) {
      return BuildErrorJson("service_session_mismatch");
    }
    target.stage = ResolveInteractiveStageLocked();
    target.desktop = ResolveInteractiveDesktopLocked(target.stage);
    helper_running = secure_input_helper_running_ &&
                     secure_input_helper_session_id_ == target.session_id;
    target.helper_pid = secure_input_helper_process_id_;
    can_inject = GetEffectiveSessionLockedLocked() || HasSecureInputUiLocked();
    if (target.stage == "user-desktop") {
      // Ordinary GUI input can be blocked by an elevated foreground window.
      // Only a Windows-validated client in the active console session may
      // start/retain this helper; do not misreport the desktop as UAC/locked.
      user_desktop_input_until_tick_ =
          GetTickCount64() + kUserDesktopInputIdleMs;
      can_inject = true;
    }
  }

  if (!can_inject) {
    WakeSessionState();
    return BuildErrorJson("secure_input_not_active");
  }

  if (!helper_running || !target.helper_pid) {
    WakeSessionState();
    return BuildErrorJson("secure_input_helper_not_ready", ERROR_NOT_READY);
  }
  return {};
}

std::string CrossDeskServiceHost::QuerySecureInputHelper(
    const SecureInputTarget& target, const std::string& command) {
  const auto response = QueryNamedPipeMessage(
      GetCrossDeskSecureInputHelperPipeName(target.session_id), command, 1000,
      target.helper_pid);
  const auto json = Json::parse(response, nullptr, false);
  if (json.is_object() && json.value("error", "") == "pipe_unavailable") {
    ReapSecureInputHelper();
    WakeSessionState();
    // The helper process can exist before its pipe. A failed connection never
    // wrote the command, so the caller may retry within its original deadline.
    // A read/write timeout is ambiguous and must never trigger a replay.
    if (json.value("code", DWORD{0}) == ERROR_FILE_NOT_FOUND)
      return BuildErrorJson("secure_input_helper_not_ready", ERROR_NOT_READY);
  }
  return response;
}

std::string CrossDeskServiceHost::SendSecureDesktopKeyboardInput(
    DWORD client_session_id, int key_code, bool is_down,
    uint32_t scan_code, bool extended) {
  SecureInputTarget target;
  const auto error = ResolveSecureInputTarget(client_session_id, target);
  if (!error.empty()) return error;

  return QuerySecureInputHelper(target, BuildSecureInputHelperKeyboardCommand(
      key_code, is_down, scan_code, extended, target.stage, target.desktop));
}

std::string CrossDeskServiceHost::SendSecureDesktopMouseInput(
    DWORD client_session_id, int x, int y, int wheel, int flag,
    int wheel_units, bool has_wheel_units) {
  SecureInputTarget target;
  const auto error = ResolveSecureInputTarget(client_session_id, target);
  if (!error.empty()) return error;

  return QuerySecureInputHelper(target, BuildSecureInputHelperMouseCommand(
      x, y, wheel, flag, wheel_units, has_wheel_units, target.stage, target.desktop));
}

std::string CrossDeskServiceHost::SendSecureDesktopTextInput(
    DWORD client_session_id, const std::string& text) {
  SecureInputTarget target;
  const auto error = ResolveSecureInputTarget(client_session_id, target);
  if (!error.empty()) return error;
  return QuerySecureInputHelper(target,
      BuildSecureTextInputCommand(text, target.stage, target.desktop));
}

ServiceRegistrationState QueryCrossDeskServiceRegistration(
    const std::wstring& binary_path, DWORD* error_code, DWORD* start_type) {
  if (error_code) *error_code = ERROR_SUCCESS;
  if (start_type) *start_type = SERVICE_DEMAND_START;
  const auto failed = [error_code](DWORD error) {
    if (error_code) *error_code = error;
    return ServiceRegistrationState::query_failed;
  };
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!manager) return failed(GetLastError());
  SC_HANDLE service =
      OpenServiceW(manager, kCrossDeskServiceName, SERVICE_QUERY_CONFIG);
  const DWORD open_error = service ? ERROR_SUCCESS : GetLastError();
  CloseServiceHandle(manager);
  if (!service) {
    return open_error == ERROR_SERVICE_DOES_NOT_EXIST
               ? ServiceRegistrationState::not_installed
               : failed(open_error);
  }

  // QueryServiceConfig documents an 8 KiB maximum. A single query also avoids
  // a size-query race with an installer changing the registration.
  alignas(QUERY_SERVICE_CONFIGW) BYTE buffer[8192]{};
  auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer);
  DWORD needed = 0;
  const bool queried = QueryServiceConfigW(service, config, sizeof(buffer),
                                           &needed) != FALSE;
  const DWORD query_error = queried ? ERROR_SUCCESS : GetLastError();
  CloseServiceHandle(service);
  if (!queried) return failed(query_error);
  if (start_type) *start_type = config->dwStartType;

  if (!config->lpBinaryPathName || binary_path.empty() ||
      config->dwStartType == SERVICE_DISABLED) {
    return ServiceRegistrationState::repair_required;
  }
  const DWORD expanded_size =
      ExpandEnvironmentStringsW(config->lpBinaryPathName, nullptr, 0);
  if (!expanded_size) return failed(GetLastError());
  std::vector<wchar_t> expanded(expanded_size);
  const DWORD expanded_length = ExpandEnvironmentStringsW(
      config->lpBinaryPathName, expanded.data(), expanded_size);
  if (!expanded_length) return failed(GetLastError());
  if (expanded_length > expanded_size) return failed(ERROR_INSUFFICIENT_BUFFER);
  const std::wstring command(expanded.data());
  const auto first = command.find_first_not_of(L" \t");
  if (first == std::wstring::npos)
    return ServiceRegistrationState::repair_required;
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(command.c_str() + first, &argc);
  if (!argv) return failed(GetLastError());
  const bool valid_command = argc == 2 && std::wstring(argv[1]) == L"--service";
  const std::filesystem::path registered = argc > 0 ? argv[0] : L"";
  LocalFree(argv);
  const std::filesystem::path expected(binary_path);
  const auto registered_path = registered.lexically_normal().make_preferred().wstring();
  const auto expected_path = expected.lexically_normal().make_preferred().wstring();
  if (!valid_command ||
      CompareStringOrdinal(registered_path.c_str(), -1, expected_path.c_str(),
                           -1, TRUE) != CSTR_EQUAL) {
    return ServiceRegistrationState::repair_required;
  }
  std::error_code error;
  if (!std::filesystem::is_regular_file(expected, error) ||
      !std::filesystem::is_regular_file(
          expected.parent_path() / L"farlink_session_helper.exe", error)) {
    return ServiceRegistrationState::repair_required;
  }
  return ServiceRegistrationState::current;
}

bool InstallCrossDeskService(const std::wstring& binary_path) {
  // Apply the same rule to installer, GUI repair and all legacy CLI modes.
  if (!input_service::ProtectedServicePair(binary_path)) {
    LOG_ERROR("Refusing service registration outside a protected Farlink installation");
    return false;
  }
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
  if (manager == nullptr) {
    LOG_ERROR("OpenSCManagerW failed, error={}", GetLastError());
    return false;
  }

  std::wstring service_command = L"\"" + binary_path + L"\" --service";
  const DWORD start_type =
      IsUnattendedEnabled() ? SERVICE_AUTO_START : SERVICE_DEMAND_START;
  SC_HANDLE service = CreateServiceW(
      manager, kCrossDeskServiceName, kCrossDeskServiceDisplayName,
      SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, start_type,
      SERVICE_ERROR_NORMAL, service_command.c_str(), nullptr, nullptr, nullptr,
      nullptr, nullptr);

  if (service == nullptr) {
    DWORD error = GetLastError();
    if (error != ERROR_SERVICE_EXISTS) {
      LOG_ERROR("CreateServiceW failed, error={}", error);
      CloseServiceHandle(manager);
      return false;
    }

    service = OpenServiceW(manager, kCrossDeskServiceName,
                           SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS |
                               SERVICE_START | READ_CONTROL | WRITE_DAC);
    if (service == nullptr) {
      LOG_ERROR("OpenServiceW failed, error={}", GetLastError());
      CloseServiceHandle(manager);
      return false;
    }

    if (!ChangeServiceConfigW(service, SERVICE_WIN32_OWN_PROCESS, start_type,
                              SERVICE_NO_CHANGE, service_command.c_str(),
                              nullptr, nullptr, nullptr, L"LocalSystem", L"",
                              kCrossDeskServiceDisplayName)) {
      LOG_ERROR("ChangeServiceConfigW failed, error={}", GetLastError());
      CloseServiceHandle(service);
      CloseServiceHandle(manager);
      return false;
    }
  }

  if (!GrantCrossDeskServiceStartAccessToAuthenticatedUsers(service)) {
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return false;
  }

  SC_ACTION actions[] = {{SC_ACTION_RESTART, 5000},
                         {SC_ACTION_RESTART, 15000},
                         {SC_ACTION_RESTART, 60000}};
  SERVICE_FAILURE_ACTIONSW recovery{};
  recovery.dwResetPeriod = 86400;
  recovery.cActions = static_cast<DWORD>(sizeof(actions) / sizeof(actions[0]));
  recovery.lpsaActions = actions;
  if (!ChangeServiceConfig2W(service, SERVICE_CONFIG_FAILURE_ACTIONS,
                             &recovery)) {
    LOG_ERROR("Could not configure service recovery, error={}", GetLastError());
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return false;
  }

  CloseServiceHandle(service);
  CloseServiceHandle(manager);
  return true;
}

bool SetCrossDeskServiceAutoStart(bool enabled) {
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!manager) return false;
  SC_HANDLE service =
      OpenServiceW(manager, kCrossDeskServiceName, SERVICE_CHANGE_CONFIG);
  const DWORD open_error = service ? ERROR_SUCCESS : GetLastError();
  CloseServiceHandle(manager);
  if (!service) return !enabled && open_error == ERROR_SERVICE_DOES_NOT_EXIST;
  bool changed = ChangeServiceConfigW(service, SERVICE_NO_CHANGE,
      enabled ? SERVICE_AUTO_START : SERVICE_DEMAND_START, SERVICE_NO_CHANGE,
      nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) != FALSE;
  if (enabled && changed) {
    SERVICE_DELAYED_AUTO_START_INFO delay{FALSE};
    changed = ChangeServiceConfig2W(service, SERVICE_CONFIG_DELAYED_AUTO_START_INFO,
                                   &delay) != FALSE;
  }
  CloseServiceHandle(service);
  return changed;
}

bool IsCrossDeskServiceInstalled() {
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (manager == nullptr) {
    LOG_ERROR("OpenSCManagerW failed, error={}", GetLastError());
    return false;
  }

  SC_HANDLE service =
      OpenServiceW(manager, kCrossDeskServiceName, SERVICE_QUERY_STATUS);
  if (service == nullptr) {
    DWORD error = GetLastError();
    CloseServiceHandle(manager);
    if (error == ERROR_SERVICE_DOES_NOT_EXIST) {
      return false;
    }
    if (error == ERROR_ACCESS_DENIED) {
      return true;
    }
    LOG_ERROR("OpenServiceW failed, error={}", error);
    return false;
  }

  CloseServiceHandle(service);
  CloseServiceHandle(manager);
  return true;
}

bool RepairCrossDeskService(const std::wstring& binary_path) {
  const std::filesystem::path service_path(binary_path);
  std::error_code error;
  if (!std::filesystem::is_regular_file(service_path, error) ||
      !std::filesystem::is_regular_file(
          service_path.parent_path() / L"farlink_session_helper.exe", error)) {
    LOG_ERROR("Service repair failed: service binaries missing");
    return false;
  }
  // Updating ImagePath does not replace an already running process. Keep the
  // existing service identity and unattended profile, then restart it so the
  // service and its helpers all come from the current directory.
  if (!InstallCrossDeskService(binary_path) || !StopCrossDeskService() ||
      !StartCrossDeskService()) {
    return false;
  }
  const ULONGLONG deadline = GetTickCount64() + 10000;
  while (GetTickCount64() < deadline) {
    const auto response = Json::parse(QueryCrossDeskService("ping-input", 500),
                                      nullptr, false);
    if (response.is_object() && response.value("ok", false) &&
        response.value("reply", std::string{}) == "pong") {
      return QueryCrossDeskServiceRegistration(binary_path) ==
             ServiceRegistrationState::current;
    }
    Sleep(100);
  }
  LOG_ERROR("Service repair failed: service did not become ready");
  return false;
}

bool StartCrossDeskService() {
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (manager == nullptr) {
    LOG_ERROR("OpenSCManagerW failed, error={}", GetLastError());
    return false;
  }

  SC_HANDLE service =
      OpenServiceW(manager, kCrossDeskServiceName, SERVICE_START);
  if (service == nullptr) {
    DWORD error = GetLastError();
    if (error != ERROR_SERVICE_DOES_NOT_EXIST) {
      LOG_ERROR("OpenServiceW failed, error={}", error);
    }
    CloseServiceHandle(manager);
    return false;
  }

  bool success = StartServiceW(service, 0, nullptr) != FALSE;
  DWORD error = success ? ERROR_SUCCESS : GetLastError();
  if (!success && error != ERROR_SERVICE_ALREADY_RUNNING) {
    LOG_ERROR("StartServiceW failed, error={}", error);
  }

  CloseServiceHandle(service);
  CloseServiceHandle(manager);
  return success || error == ERROR_SERVICE_ALREADY_RUNNING;
}

bool StopCrossDeskService(DWORD timeout_ms) {
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (manager == nullptr) {
    LOG_ERROR("OpenSCManagerW failed, error={}", GetLastError());
    return false;
  }

  SC_HANDLE service = OpenServiceW(manager, kCrossDeskServiceName,
                                   SERVICE_STOP | SERVICE_QUERY_STATUS);
  if (service == nullptr) {
    DWORD error = GetLastError();
    CloseServiceHandle(manager);
    if (error == ERROR_SERVICE_DOES_NOT_EXIST) {
      return true;
    }
    LOG_ERROR("OpenServiceW failed, error={}", error);
    return false;
  }

  SERVICE_STATUS_PROCESS status{};
  DWORD bytes_needed = 0;
  QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
                       reinterpret_cast<LPBYTE>(&status), sizeof(status),
                       &bytes_needed);

  if (status.dwCurrentState != SERVICE_STOPPED &&
      status.dwCurrentState != SERVICE_STOP_PENDING) {
    SERVICE_STATUS service_status{};
    if (!ControlService(service, SERVICE_CONTROL_STOP, &service_status)) {
      DWORD error = GetLastError();
      if (error != ERROR_SERVICE_NOT_ACTIVE) {
        LOG_ERROR("ControlService failed, error={}", error);
        CloseServiceHandle(service);
        CloseServiceHandle(manager);
        return false;
      }
    }
  }

  DWORD deadline = GetTickCount() + timeout_ms;
  while (GetTickCount() < deadline) {
    if (!QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
                              reinterpret_cast<LPBYTE>(&status), sizeof(status),
                              &bytes_needed)) {
      LOG_ERROR("QueryServiceStatusEx failed, error={}", GetLastError());
      CloseServiceHandle(service);
      CloseServiceHandle(manager);
      return false;
    }

    if (status.dwCurrentState == SERVICE_STOPPED) {
      CloseServiceHandle(service);
      CloseServiceHandle(manager);
      return true;
    }
    Sleep(200);
  }

  CloseServiceHandle(service);
  CloseServiceHandle(manager);
  return false;
}

bool UninstallCrossDeskService() {
  if (!SetUnattendedEnabled(false)) return false;
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
  if (manager == nullptr) {
    LOG_ERROR("OpenSCManagerW failed, error={}", GetLastError());
    return false;
  }

  SC_HANDLE service =
      OpenServiceW(manager, kCrossDeskServiceName,
                   DELETE | SERVICE_STOP | SERVICE_QUERY_STATUS);
  if (service == nullptr) {
    DWORD error = GetLastError();
    CloseServiceHandle(manager);
    if (error == ERROR_SERVICE_DOES_NOT_EXIST) {
      return true;
    }
    LOG_ERROR("OpenServiceW failed, error={}", error);
    return false;
  }

  if (!StopCrossDeskService()) {
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
    return false;
  }

  bool success = DeleteService(service) != FALSE;
  if (!success) {
    LOG_ERROR("DeleteService failed, error={}", GetLastError());
  }

  CloseServiceHandle(service);
  CloseServiceHandle(manager);
  return success;
}

std::string QueryCrossDeskService(const std::string& command,
                                  DWORD timeout_ms) {
  // Never hand a text commit to a pipe impersonating a missing service.
  const DWORD pid = input_service::RunningServicePid();
  if (!pid) return BuildErrorJson("pipe_unavailable", ERROR_FILE_NOT_FOUND);
  return QueryNamedPipeMessage(kCrossDeskServicePipeName, command, timeout_ms, pid);
}

bool IsCrossDeskServiceAvailable() {
  // Select the service route even during SCM startup. A busy pipe or an
  // authorization failure must never trigger a second, interactive launch.
  const auto root = platform::InstalledFarlinkDirectory();
  if (!platform::SameWindowsPath(
          std::filesystem::path(GetCurrentExecutablePathW()).parent_path(), root)) return false;
  return QueryCrossDeskServiceRegistration((root / input_service::kServiceExecutable).wstring()) ==
         ServiceRegistrationState::current;
}

namespace {
struct MttVddLaunch {
  std::string channel;
  DWORD pid = 0;
};
thread_local MttVddLaunch mttvdd_launch;
}  // namespace

bool ProvisionMttVddViaService(const std::string& driver_dir,
                               const std::string& settings_xml,
                               int width, int height, int refresh_hz,
                               std::string* error) {
  mttvdd_launch = {};
  if (error) error->clear();
  const auto package = platform::InstalledFarlinkDirectory() / L"usbmmidd_v2" / L"mttvdd";
  if (driver_dir.find('\0') != std::string::npos ||
      !platform::SameWindowsPath(Utf8ToWide(driver_dir), package) ||
      !IsMttVddChannel(settings_xml) || width < 2 || width > 16384 ||
      height < 2 || height > 16384 || refresh_hz < 1 || refresh_hz > 1000) {
    if (error) *error = "invalid_mttvdd_request";
    return false;
  }
  DWORD pid = input_service::RunningServicePid();
  if (!pid) {
    const auto service = platform::InstalledFarlinkDirectory() / input_service::kServiceExecutable;
    if (!input_service::ProtectedServicePair(service) ||
        QueryCrossDeskServiceRegistration(service.wstring()) != ServiceRegistrationState::current ||
        !StartCrossDeskService()) {
      if (error) *error = "mttvdd_service_start_failed";
      return false;
    }
    const auto deadline = GetTickCount64() + 5000;
    while (!(pid = input_service::RunningServicePid()) && GetTickCount64() < deadline)
      Sleep(50);
    if (!pid) {
      if (error) *error = "mttvdd_service_start_timeout";
      return false;
    }
  }
  const auto reply = Json::parse(QueryNamedPipeMessage(kCrossDeskServicePipeName,
      kProvisionMttVddPrefix + settings_xml, 10000, pid), nullptr, false);
  if (!reply.is_object() || !reply.value("ok", false) || !reply.value("helper_pid", 0u)) {
    if (error) *error = reply.is_object() ? reply.value("error", "mttvdd_launch_failed")
                                         : "invalid_service_response";
    return false;
  }
  mttvdd_launch = {settings_xml, reply.at("helper_pid").get<DWORD>()};
  return true;
}

bool RaiseGpuSchedulingClass(const LUID& adapter, unsigned vendor_id) {
  const bool realtime = !(vendor_id == 0x10de && HardwareGpuScheduling(adapter));
  // An elevated portable run holds the privilege itself.
  bool raised = SetGpuSchedulingClass(GetCurrentProcess(), realtime);
  if (!raised) {
    if (const DWORD pid = input_service::RunningServicePid()) {
      const auto reply = Json::parse(QueryNamedPipeMessage(kCrossDeskServicePipeName,
          realtime ? kGpuClassRealtimeCommand : kGpuClassHighCommand, 1000, pid), nullptr, false);
      raised = reply.is_object() && reply.value("ok", false);
    }
  }
  LOG_INFO("GPU scheduling class {}: {}", realtime ? "realtime" : "high",
           raised ? "raised" : "unavailable, capture may slow down under GPU load");
  return raised;
}

DWORD ProvisionedMttVddHelperPid(const std::string& channel) {
  return channel == mttvdd_launch.channel ? mttvdd_launch.pid : 0;
}

namespace {
constexpr ULONGLONG kMissingServicePipeCooldownMs = 2000;
std::atomic<ULONGLONG> g_service_pipe_missing_until_tick{0};

enum class InputRequest { mouse, key, text };

void LogKeyboardRelayFailure(InputRequest request, const std::string& error,
                             DWORD code) {
  if (request == InputRequest::mouse) return;
  static thread_local ULONGLONG last_failure[2]{};
  auto& last = last_failure[request == InputRequest::text];
  const auto now = GetTickCount64();
  if (last && now - last < 2000) return;
  last = now;

  // Only fixed protocol reasons may reach the GUI log. A failed pipe read
  // can follow insertion and the helper doesn't report partial text counts.
  const char* reason = "invalid_response";
  for (const char* known : {"pipe_unavailable", "pipe_connect_failed",
       "pipe_server_mismatch", "pipe_write_failed", "pipe_read_failed",
       "service_client_denied", "client_session_query_failed",
       "service_session_mismatch", "no_active_console_session",
       "secure_input_helper_not_ready", "secure_input_not_active",
       "helper_client_denied", "switch_interactive_desktop_failed",
       "invalid_keyboard_input", "invalid_text_input", "send_input_failed",
       "unknown_command"}) {
    if (error == known) {
      reason = known;
      break;
    }
  }
  LOG_WARN("{} input failed: route=service reason={} code={} foreground_elevated={}",
           request == InputRequest::text ? "Text" : "Keyboard", reason, code,
           ForegroundElevationForInputLog());
}

std::string QueryDesktopInput(const std::string& command, DWORD timeout_ms,
                              InputRequest request = InputRequest::mouse) {
  // A transient missing pipe on a mouse move must not discard key edges or a
  // text commit after the service is back. Only throttle high-rate mouse IPC.
  if (request == InputRequest::mouse && IsCurrentSessionUserDesktopActive()) {
    const ULONGLONG cooldown_until =
        g_service_pipe_missing_until_tick.load(std::memory_order_relaxed);
    if (cooldown_until != 0 && GetTickCount64() < cooldown_until) {
      // Avoid stalling the remote input worker on every UIPI-rejected event
      // when the Windows service is not installed or running. Re-probe after
      // the cooldown so starting the service recovers automatically.
      return BuildErrorJson("pipe_unavailable", ERROR_FILE_NOT_FOUND);
    }
  }
  const ULONGLONG deadline = GetTickCount64() + timeout_ms;
  for (;;) {
    const auto now = GetTickCount64();
    if (now >= deadline) {
      LogKeyboardRelayFailure(request, "secure_input_helper_not_ready", ERROR_NOT_READY);
      return BuildErrorJson("secure_input_helper_not_ready", ERROR_NOT_READY);
    }
    const std::string response = QueryCrossDeskService(
        command, static_cast<DWORD>(deadline - now));
    const auto json = Json::parse(response, nullptr, false);
    if (!json.is_object()) {
      LogKeyboardRelayFailure(request, "invalid_response", ERROR_INVALID_DATA);
      return response;
    }
    if (json.value("ok", false)) {
      g_service_pipe_missing_until_tick.store(0, std::memory_order_relaxed);
      return response;
    }
    const std::string error = json.value("error", "");
    const DWORD code = json.value("code", DWORD{0});
    const bool missing = error == "pipe_unavailable" && code == ERROR_FILE_NOT_FOUND;
    g_service_pipe_missing_until_tick.store(
        missing ? GetTickCount64() + kMissingServicePipeCooldownMs : 0,
        std::memory_order_relaxed);
    // Retry only explicit pre-injection rejections during helper startup.
    // Never replay an uncertain timeout or a partially injected mouse action.
    // The SYSTEM helper may now be starting for an elevated application on
    // Default too. Old services still reject that with secure_input_not_active;
    // preserve their ordinary-desktop return instead of retrying indefinitely.
    const auto remaining = pipe_deadline_detail::Remaining(deadline);
    if (!remaining || !IsDesktopInputSetupPending(error) ||
        (error == "secure_input_not_active" &&
         IsCurrentSessionUserDesktopActive())) {
      LogKeyboardRelayFailure(request, error, code);
      return response;
    }
    Sleep((std::min)(DWORD{10}, remaining));
  }
}
}  // namespace

std::string SendCrossDeskSecureDesktopKeyInput(int key_code, bool is_down,
                                               uint32_t scan_code,
                                               bool extended,
                                               DWORD timeout_ms) {
  return QueryDesktopInput(BuildSecureDesktopKeyboardIpcCommand(
                               key_code, is_down, scan_code, extended),
                           timeout_ms, InputRequest::key);
}

bool PrecisionTouchpadReady() {
  const auto result = Json::parse(QueryCrossDeskService(std::string(kPadPrefix)+"probe", 250),
                                  nullptr, false);
  return result.is_object() && result.value("ok", false);
}

bool WritePrecisionTouchpad(const std::array<uint8_t, PAD_BYTES>& report) {
  if (!ValidPadReport(report.data())) return false;
  static constexpr char digits[] = "0123456789abcdef";
  std::string command = kPadPrefix;
  for (uint8_t byte : report) {
    command += digits[byte >> 4];
    command += digits[byte & 15];
  }
  const auto result = Json::parse(QueryCrossDeskService(command, 100), nullptr, false);
  return result.is_object() && result.value("ok", false);
}

bool SendVirtualKeyboardState(const std::array<uint8_t, 8>& state,
                              DWORD timeout_ms) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string command = kVirtualKeyboardPrefix;
  for (const uint8_t byte : state) {
    command += digits[byte >> 4];
    command += digits[byte & 15];
  }
  const auto json = Json::parse(QueryCrossDeskService(command, timeout_ms),
                                nullptr, false);
  return json.is_object() && json.value("ok", false);
}

std::string SendCrossDeskSecureDesktopMouseInput(int x, int y, int wheel,
                                                 int flag, DWORD timeout_ms) {
  return QueryDesktopInput(
      BuildSecureDesktopMouseIpcCommand(x, y, wheel, flag), timeout_ms);
}

std::string SendCrossDeskSecureDesktopMouseInputWithWheelUnits(
    int x, int y, int wheel, int flag, int wheel_units, DWORD timeout_ms) {
  return QueryDesktopInput(BuildSecureDesktopMouseIpcCommandWithWheelUnits(
                               x, y, wheel, flag, wheel_units),
                           timeout_ms);
}

std::string SendCrossDeskSecureDesktopTextInput(const std::string& text,
                                                DWORD timeout_ms) {
  return QueryDesktopInput(BuildSecureTextInputCommand(text), timeout_ms,
                           InputRequest::text);
}

}  // namespace crossdesk

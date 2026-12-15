#include "platform/autostart_backend.h"

#include <windows.h>
#include <sddl.h>
#include <taskschd.h>
#include <wrl/client.h>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "autostart_task.h"
#include "executable_path.h"
#include "rd_log.h"
#include "service/input_service_security.h"

namespace crossdesk::platform {
namespace {

using Microsoft::WRL::ComPtr;
using Bstr = std::unique_ptr<OLECHAR, decltype(&SysFreeString)>;

constexpr wchar_t kRunKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
// Login launches are marked so the GUI can tell them from a manual start and
// decide whether to stay in the tray. The scheduled task already passes it.
constexpr wchar_t kAutostartArgument[] = L"--autostart";
constexpr wchar_t kNonElevatedTrayArguments[] = L"--autostart --no-auto-elevate";

Bstr MakeBstr(const std::wstring& value) {
  return Bstr(SysAllocString(value.c_str()), SysFreeString);
}

std::wstring FromUtf8(const std::string& value) {
  if (value.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                       value.c_str(), -1, nullptr, 0);
  if (size <= 0) return {};
  std::wstring result(size, L'\0');
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.c_str(), -1,
                           result.data(), size))
    return {};
  result.pop_back();
  return result;
}

std::wstring CurrentUserSid() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
  DWORD size = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &size);
  std::vector<BYTE> data(size);
  const bool read =
      GetTokenInformation(token, TokenUser, data.data(), size, &size) != FALSE;
  CloseHandle(token);
  if (!read) return {};
  LPWSTR sid = nullptr;
  if (!ConvertSidToStringSidW(
          reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid, &sid))
    return {};
  const std::wstring result(sid);
  LocalFree(sid);
  return result;
}

bool Check(HRESULT result, const char* operation) {
  if (SUCCEEDED(result)) return true;
  LOG_ERROR("Windows autostart {} failed: HRESULT=0x{:08x}", operation,
            static_cast<unsigned long>(result));
  return false;
}

class ComApartment {
 public:
  ComApartment() : result_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
  ~ComApartment() {
    if (SUCCEEDED(result_)) CoUninitialize();
  }
  bool ready() const {
    // Settings can run on a UI thread that already uses a different apartment.
    return result_ == RPC_E_CHANGED_MODE || Check(result_, "initialize COM");
  }

 private:
  HRESULT result_;
};

class TaskScheduler {
 private:
  // COM interfaces must be released before the apartment is uninitialized.
  ComApartment apartment_;
  ComPtr<ITaskService> service_;

 public:
  ComPtr<ITaskFolder> folder;

  bool Open() {
    if (!apartment_.ready()) return false;
    if (!Check(
            CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                             IID_PPV_ARGS(service_.GetAddressOf())),
            "create scheduler"))
      return false;
    const VARIANT empty{};
    if (!Check(service_->Connect(empty, empty, empty, empty), "connect"))
      return false;
    auto root = MakeBstr(L"\\");
    return root && Check(service_->GetFolder(root.get(), folder.GetAddressOf()),
                         "open task folder");
  }
};

LONG ReadRunEntry(const std::wstring& app_name, std::wstring* command) {
  DWORD size = 0;
  LONG result = RegGetValueW(HKEY_CURRENT_USER, kRunKey, app_name.c_str(),
                             RRF_RT_REG_SZ, nullptr, nullptr, &size);
  if (result != ERROR_SUCCESS) return result;
  std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 1, L'\0');
  result = RegGetValueW(HKEY_CURRENT_USER, kRunKey, app_name.c_str(),
                        RRF_RT_REG_SZ, nullptr, buffer.data(), &size);
  if (result == ERROR_SUCCESS) *command = buffer.data();
  return result;
}

bool RemoveRunEntry(const std::wstring& app_name) {
  const LONG result =
      RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, app_name.c_str());
  if (result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND ||
      result == ERROR_PATH_NOT_FOUND)
    return true;
  LOG_ERROR("Windows autostart remove Run entry failed: error={}", result);
  return false;
}

// Reads the value shape this application writes: "<executable>" with an
// optional trailing --autostart marker. Anything else belongs to another
// program and must never be migrated or removed as this installation's entry.
bool ParseRunCommand(const std::wstring& command, std::wstring* executable,
                     bool* marked) {
  if (command.size() < 2 || command.front() != L'"') return false;
  const auto closing = command.find(L'"', 1);
  if (closing == std::wstring::npos) return false;
  const std::wstring suffix = command.substr(closing + 1);
  if (!suffix.empty() && suffix != std::wstring(L" ") + kAutostartArgument)
    return false;
  *executable = command.substr(1, closing - 1);
  *marked = !suffix.empty();
  return true;
}

bool EnableRunEntry(const std::wstring& app_name, const std::wstring& executable) {
  HKEY key = nullptr;
  const LONG opened = RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0,
                                      KEY_SET_VALUE, nullptr, &key, nullptr);
  if (opened != ERROR_SUCCESS) {
    LOG_ERROR("Windows autostart open Run key failed: error={}", opened);
    return false;
  }
  const std::wstring command = L"\"" + executable + L"\" " + kAutostartArgument;
  const LONG result = RegSetValueExW(
      key, app_name.c_str(), 0, REG_SZ,
      reinterpret_cast<const BYTE*>(command.c_str()),
      static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
  if (result != ERROR_SUCCESS)
    LOG_ERROR("Windows autostart set Run entry failed: error={}", result);
  return result == ERROR_SUCCESS;
}

bool RegisterLogonTask(const std::wstring& app_name,
                       const std::filesystem::path& executable,
                       bool elevated = true, bool enabled = true) {
  const auto sid = CurrentUserSid();
  if (sid.empty()) return false;
  TaskScheduler scheduler;
  if (!scheduler.Open()) return false;
  auto name = MakeBstr(AutostartTaskName(app_name, sid));
  auto xml = MakeBstr(BuildAutostartTaskXml(
      sid, executable.wstring(), executable.parent_path().wstring(),
      elevated ? kAutostartArgument : kNonElevatedTrayArguments, elevated));
  auto user = MakeBstr(sid);
  if (!name || !xml || !user) return false;
  VARIANT user_id{};
  user_id.vt = VT_BSTR;
  user_id.bstrVal = user.get();  // Borrowed for this synchronous call.
  const VARIANT empty{};
  ComPtr<IRegisteredTask> task;
  const LONG flags = TASK_CREATE_OR_UPDATE | (enabled ? 0 : TASK_DISABLE);
  return Check(scheduler.folder->RegisterTask(
                   name.get(), xml.get(), flags, user_id, empty,
                   TASK_LOGON_INTERACTIVE_TOKEN, empty, task.GetAddressOf()),
               "register logon task");
}

bool RemoveLogonTask(const std::wstring& app_name) {
  const auto sid = CurrentUserSid();
  if (sid.empty()) return false;
  TaskScheduler scheduler;
  if (!scheduler.Open()) return false;
  auto name = MakeBstr(AutostartTaskName(app_name, sid));
  if (!name) return false;
  const HRESULT result = scheduler.folder->DeleteTask(name.get(), 0);
  return result == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
         result == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND) ||
         Check(result, "delete logon task");
}

// Only a single executable action belonging to this installation is eligible
// for migration or uninstall.
bool ReadInstalledAction(IRegisteredTask* task, const std::wstring& executable,
                         ComPtr<ITaskDefinition>& definition,
                         ComPtr<IExecAction>& exec) {
  ComPtr<IActionCollection> actions;
  ComPtr<IAction> action;
  LONG count = 0;
  if (!Check(task->get_Definition(definition.GetAddressOf()), "read task definition") ||
      !Check(definition->get_Actions(actions.GetAddressOf()), "read task actions") ||
      !Check(actions->get_Count(&count), "count task actions")) return false;
  if (count != 1) return true;
  if (!Check(actions->get_Item(1, action.GetAddressOf()), "read task action")) return false;
  const HRESULT result = action.As(&exec);
  if (result == E_NOINTERFACE) return true;
  if (!Check(result, "read executable action")) return false;
  BSTR raw_path = nullptr;
  if (!Check(exec->get_Path(&raw_path), "read task executable")) return false;
  Bstr path(raw_path, SysFreeString);
  if (!path || _wcsicmp(path.get(), executable.c_str()) != 0) exec.Reset();
  return true;
}

bool MigrateLogonTask(const std::wstring& app_name, const std::wstring& executable) {
  const auto sid = CurrentUserSid();
  TaskScheduler scheduler;
  if (sid.empty() || !scheduler.Open()) return false;
  auto name = MakeBstr(AutostartTaskName(app_name, sid));
  ComPtr<IRegisteredTask> task;
  if (!name) return false;
  const HRESULT result = scheduler.folder->GetTask(name.get(), task.GetAddressOf());
  if (result == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
      result == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) return true;
  if (!Check(result, "read logon task")) return false;
  ComPtr<ITaskDefinition> definition;
  ComPtr<IExecAction> exec;
  if (!ReadInstalledAction(task.Get(), executable, definition, exec)) return false;
  if (!exec) return true;
  BSTR raw_args = nullptr;
  if (!Check(exec->get_Arguments(&raw_args), "read logon arguments")) return false;
  Bstr args(raw_args, SysFreeString);
  if (args && *args.get()) return true;  // Already marked or customized.
  auto marker = MakeBstr(kAutostartArgument);
  if (!marker || !Check(exec->put_Arguments(marker.get()), "set logon arguments")) return false;
  const VARIANT empty{};
  ComPtr<IRegisteredTask> updated;
  return Check(scheduler.folder->RegisterTaskDefinition(
                   name.get(), definition.Get(), TASK_UPDATE | TASK_IGNORE_REGISTRATION_TRIGGERS,
                   empty, empty, TASK_LOGON_INTERACTIVE_TOKEN, empty, updated.GetAddressOf()),
               "update logon arguments");
}

// Recognises a Run value that belongs to this executable: the quoted form with
// an optional --autostart marker, or the bare executable path written by older
// builds. `marked` is false for the legacy bare form. Quoted commands with
// unknown arguments and other executables are rejected so they are never
// rewritten.
bool IsOwnRunCommand(const std::wstring& command, const std::wstring& path,
                     bool* marked) {
  std::wstring installed;
  if (ParseRunCommand(command, &installed, marked))
    return _wcsicmp(installed.c_str(), path.c_str()) == 0;
  std::wstring legacy = command;
  if (legacy.size() >= 2 && legacy.front() == L'"' && legacy.back() == L'"')
    legacy = legacy.substr(1, legacy.size() - 2);
  *marked = false;
  return _wcsicmp(legacy.c_str(), path.c_str()) == 0;
}

}  // namespace

std::string GetAutostartExecutablePath() {
  return std::filesystem::path(CurrentExecutablePath()).u8string();
}

namespace {
constexpr wchar_t kFlutterRunEntry[] = L"Farlink Flutter";

std::wstring FlutterExecutable() {
  // The service-owned host loads the same core before any user has signed in.
  wchar_t host_mode[2]{};
  if (GetEnvironmentVariableW(L"FARLINK_UNATTENDED_HOST", host_mode, 2) == 1 &&
      host_mode[0] == L'1') return {};
  const auto executable = CurrentExecutablePath();
  return _wcsicmp(std::filesystem::path(executable).filename().c_str(), L"farlink_app.exe") == 0
      ? executable : std::wstring{};
}

// Only a protected installation may supersede the old per-user install. A
// portable Flutter copy must never claim another copy's login registration.
VisibleLoginItem LegacyFlutterLogin(const std::wstring& executable) {
  std::wstring command;
  const LONG entry = ReadRunEntry(kFlutterRunEntry, &command);
  if (entry == ERROR_FILE_NOT_FOUND || entry == ERROR_PATH_NOT_FOUND)
    return VisibleLoginItem::absent;
  if (entry != ERROR_SUCCESS) return VisibleLoginItem::unavailable;
  bool marked = false;
  if (!IsOwnRunCommand(command, executable, &marked)) {
    const auto previous = FarlinkKnownFolder(FOLDERID_LocalAppData) / L"Programs" /
                          kMachineAppNameWide / L"farlink_app.exe";
    if (!SameWindowsPath(executable, InstalledFarlinkDirectory() / L"farlink_app.exe") ||
        !IsOwnRunCommand(command, previous.wstring(), &marked))
      return VisibleLoginItem::unavailable;
  }

  // Windows keeps the user's Startup Apps decision separate from the Run value.
  constexpr wchar_t kApproved[] =
      L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
  BYTE approval[12] = {};
  DWORD size = sizeof(approval);
  const LONG result = RegGetValueW(HKEY_CURRENT_USER, kApproved, kFlutterRunEntry,
      RRF_RT_REG_BINARY, nullptr, approval, &size);
  if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND)
    return VisibleLoginItem::enabled;
  if (result != ERROR_SUCCESS || size != sizeof(approval))
    return VisibleLoginItem::unavailable;
  if (approval[0] == 2 || approval[0] == 6) return VisibleLoginItem::enabled;
  return VisibleLoginItem::needs_approval;
}

VisibleLoginItem FlutterTaskState(const std::wstring& executable) {
  TaskScheduler scheduler;
  const auto sid = CurrentUserSid();
  if (sid.empty() || !scheduler.Open()) return VisibleLoginItem::unavailable;
  auto name = MakeBstr(AutostartTaskName(kFlutterRunEntry, sid));
  if (!name) return VisibleLoginItem::unavailable;
  ComPtr<IRegisteredTask> task;
  const HRESULT result = scheduler.folder->GetTask(name.get(), task.GetAddressOf());
  if (result == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
      result == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) return VisibleLoginItem::absent;
  ComPtr<ITaskDefinition> definition;
  ComPtr<IExecAction> exec;
  if (!Check(result, "read Flutter logon task") ||
      !ReadInstalledAction(task.Get(), executable, definition, exec) || !exec)
    return VisibleLoginItem::unavailable;
  BSTR raw_arguments = nullptr;
  if (FAILED(exec->get_Arguments(&raw_arguments))) return VisibleLoginItem::unavailable;
  Bstr arguments(raw_arguments, SysFreeString);
  VARIANT_BOOL enabled = VARIANT_FALSE;
  if (!arguments || (wcscmp(arguments.get(), kAutostartArgument) &&
                     wcscmp(arguments.get(), kNonElevatedTrayArguments)) ||
      FAILED(task->get_Enabled(&enabled))) return VisibleLoginItem::unavailable;
  return enabled == VARIANT_TRUE ? VisibleLoginItem::enabled : VisibleLoginItem::needs_approval;
}

VisibleLoginItem ConfigureFlutterLogin(const std::wstring& executable, bool enable) {
  if (executable.empty()) return VisibleLoginItem::unsupported;
  const auto task = FlutterTaskState(executable);
  if (task == VisibleLoginItem::unavailable) return task;
  const auto legacy = LegacyFlutterLogin(executable);
  if (legacy == VisibleLoginItem::unavailable) return legacy;
  if (!enable && legacy == VisibleLoginItem::absent) return task;

  // Preserve a disabled Startup Apps entry as a disabled task. Do not
  // delete the previous registration until Task Scheduler accepts its replacement.
  const bool active = legacy == VisibleLoginItem::enabled ||
                      (enable && legacy == VisibleLoginItem::absent);
  if (task == VisibleLoginItem::absent || (enable && task != VisibleLoginItem::enabled)) {
    const bool elevated = input_service::AdministratorProcess() &&
        SameWindowsPath(executable, InstalledFarlinkDirectory() / L"farlink_app.exe") &&
        input_service::ProtectedInstallDirectory(false);
    if (!RegisterLogonTask(kFlutterRunEntry, executable, elevated, active))
      return VisibleLoginItem::unavailable;
  }
  if (legacy != VisibleLoginItem::absent && !RemoveRunEntry(kFlutterRunEntry))
    return VisibleLoginItem::unavailable;
  if (task == VisibleLoginItem::enabled || (task != VisibleLoginItem::absent && !enable))
    return task;
  return active ? VisibleLoginItem::enabled : VisibleLoginItem::needs_approval;
}
}  // namespace

VisibleLoginItem GetVisibleLoginItem() {
  return ConfigureFlutterLogin(FlutterExecutable(), false);
}

bool SetVisibleLoginItem(bool enabled) {
  const auto executable = FlutterExecutable();
  if (enabled) return ConfigureFlutterLogin(executable, true) == VisibleLoginItem::enabled;
  if (executable.empty()) return false;
  const auto task = FlutterTaskState(executable);
  const auto legacy = LegacyFlutterLogin(executable);
  if (task == VisibleLoginItem::unavailable || legacy == VisibleLoginItem::unavailable)
    return false;
  return (legacy == VisibleLoginItem::absent || RemoveRunEntry(kFlutterRunEntry)) &&
         (task == VisibleLoginItem::absent || RemoveLogonTask(kFlutterRunEntry));
}

bool ConfigureInstalledFlutterLogin(bool enable) {
  const auto executable = SiblingExecutablePath(L"farlink_app.exe");
  std::error_code error;
  if (!std::filesystem::is_regular_file(executable, error)) return false;
  const auto state = ConfigureFlutterLogin(executable.wstring(), enable);
  return state == VisibleLoginItem::enabled || state == VisibleLoginItem::needs_approval ||
         (!enable && state == VisibleLoginItem::absent);
}

bool EnableAutostart(const std::string& app_name,
                     const std::string& executable_path) {
  const auto name = FromUtf8(app_name);
  const auto path = FromUtf8(executable_path);
  if (name.empty() || path.empty()) return false;
  const std::filesystem::path executable(path);
  std::error_code error;
  if (!executable.is_absolute() ||
      !std::filesystem::is_regular_file(executable, error))
    return false;
  if (!kAutostartRequiresElevation) return EnableRunEntry(name, path);
  // Do not remove the old entry unless registering its replacement succeeded.
  if (!RegisterLogonTask(name, executable)) return false;
  RemoveRunEntry(name);
  return true;
}

bool DisableAutostart(const std::string& app_name) {
  const auto name = FromUtf8(app_name);
  if (name.empty()) return false;
  // Portable builds must not modify an installed build's elevated task.
  if (kAutostartRequiresElevation && !RemoveLogonTask(name)) return false;
  return RemoveRunEntry(name);
}

bool IsAutostartEnabled(const std::string& app_name) {
  const auto app = FromUtf8(app_name);
  if (app.empty()) return false;
  if (!kAutostartRequiresElevation) {
    std::wstring command;
    return ReadRunEntry(app, &command) == ERROR_SUCCESS;
  }
  const auto sid = CurrentUserSid();
  if (sid.empty()) return false;
  TaskScheduler scheduler;
  if (!scheduler.Open()) return false;
  auto name = MakeBstr(AutostartTaskName(app, sid));
  if (!name) return false;
  ComPtr<IRegisteredTask> task;
  if (FAILED(scheduler.folder->GetTask(name.get(), task.GetAddressOf())))
    return false;
  VARIANT_BOOL enabled = VARIANT_FALSE;
  return SUCCEEDED(task->get_Enabled(&enabled)) && enabled == VARIANT_TRUE;
}

bool MigrateLegacyAutostart(const std::string& app_name) {
  std::wstring command;
  const auto name = FromUtf8(app_name);
  const auto executable = GetAutostartExecutablePath();
  if (name.empty() || executable.empty()) return false;
  const auto path = FromUtf8(executable);
  const LONG result = ReadRunEntry(name, &command);
  if (!kAutostartRequiresElevation) {
    // Portable and Debug builds start through the per-user Run key. Upgrade
    // their own unmarked entry in place so a login launch can be told from a
    // manual one; entries of other copies are left untouched.
    if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND)
      return true;
    if (result != ERROR_SUCCESS) return false;
    bool marked = false;
    if (!IsOwnRunCommand(command, path, &marked) || marked) return true;
    return EnableRunEntry(name, path);
  }
  if (result == ERROR_SUCCESS) {
    bool marked = false;
    if (IsOwnRunCommand(command, path, &marked))
      return EnableAutostart(app_name, executable);
  } else if (result != ERROR_FILE_NOT_FOUND && result != ERROR_PATH_NOT_FOUND) {
    return false;
  }
  return MigrateLogonTask(name, path);
}

namespace {

bool CollectInstalledAutostart(const std::wstring& name,
                              const std::wstring& executable,
                              TaskScheduler& scheduler,
                              std::vector<std::wstring>& matching_tasks,
                              bool& matching_run_entry) {
  matching_tasks.clear();
  matching_run_entry = false;
  if (name.empty() || executable.empty()) return false;
  if (!scheduler.Open()) return false;
  ComPtr<IRegisteredTaskCollection> tasks;
  if (!Check(scheduler.folder->GetTasks(TASK_ENUM_HIDDEN, tasks.GetAddressOf()),
             "enumerate logon tasks"))
    return false;
  LONG count = 0;
  if (!Check(tasks->get_Count(&count), "count logon tasks")) return false;
  const auto prefix = name + L" Autostart ";
  for (LONG index = 1; index <= count; ++index) {
    VARIANT item{};
    item.vt = VT_I4;
    item.lVal = index;
    ComPtr<IRegisteredTask> task;
    if (!Check(tasks->get_Item(item, task.GetAddressOf()), "read logon task"))
      return false;
    BSTR raw_name = nullptr;
    if (!Check(task->get_Name(&raw_name), "read task name")) return false;
    Bstr task_name(raw_name, SysFreeString);
    const std::wstring task_text(task_name.get() ? task_name.get() : L"");
    if (task_text.compare(0, prefix.size(), prefix) != 0) continue;
    ComPtr<ITaskDefinition> definition;
    ComPtr<IExecAction> exec;
    if (!ReadInstalledAction(task.Get(), executable, definition, exec)) return false;
    if (exec) matching_tasks.push_back(task_text);
  }
  std::wstring command;
  const LONG result = ReadRunEntry(name, &command);
  if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND)
    return true;
  if (result != ERROR_SUCCESS) return false;
  bool marked = false;
  matching_run_entry = IsOwnRunCommand(command, executable, &marked);
  return true;
}

}  // namespace

bool IsInstalledAutostartAbsent(const std::string& app_name) {
  TaskScheduler scheduler;
  std::vector<std::wstring> tasks;
  bool run_entry = false;
  return CollectInstalledAutostart(FromUtf8(app_name), CurrentExecutablePath(),
                                   scheduler, tasks, run_entry) && tasks.empty() && !run_entry;
}

namespace {
bool RemoveInstalledTasks(const std::wstring& name, const std::wstring& executable) {
  TaskScheduler scheduler;
  std::vector<std::wstring> tasks;
  bool run_entry = false;
  if (!CollectInstalledAutostart(name, executable, scheduler, tasks, run_entry)) return false;
  // Collect names first; deleting during enumeration can change its indices.
  for (const auto& task : tasks) {
    auto task_name = MakeBstr(task);
    if (!task_name || !Check(scheduler.folder->DeleteTask(task_name.get(), 0),
                             "remove installed logon task"))
      return false;
  }
  return !run_entry || RemoveRunEntry(name);
}
}  // namespace

bool RemoveInstalledAutostart(const std::string& app_name) {
  return RemoveInstalledTasks(FromUtf8(app_name), CurrentExecutablePath());
}

bool RemoveInstalledFlutterLogin() {
  return RemoveInstalledTasks(kFlutterRunEntry, SiblingExecutablePath(L"farlink_app.exe").wstring());
}

}  // namespace crossdesk::platform

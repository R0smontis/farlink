#include "windows_input_injector.h"

#include <condition_variable>
#include <future>
#include <mutex>
#include <optional>
#include <queue>
#include <thread>
#include <utility>
#include <vector>

#include "interactive_desktop.h"
#include "rd_log.h"

namespace crossdesk {
namespace {

struct InputResult {
  UINT sent;
  DWORD error;
  bool requires_worker = false;
  UINT requested = 0;
  bool send_input_attempted = false;
};

std::optional<DWORD> ProcessIntegrityLevel(HANDLE process) {
  HANDLE token = nullptr;
  if (!OpenProcessToken(process, TOKEN_QUERY, &token)) return std::nullopt;

  DWORD size = 0;
  GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &size);
  if (size == 0) {
    CloseHandle(token);
    return std::nullopt;
  }
  std::vector<unsigned char> buffer(size);
  const bool queried = GetTokenInformation(
      token, TokenIntegrityLevel, buffer.data(), size, &size) != FALSE;
  CloseHandle(token);
  if (!queried) return std::nullopt;

  const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(
      buffer.data());
  if (!IsValidSid(label->Label.Sid)) return std::nullopt;
  const UCHAR count = *GetSidSubAuthorityCount(label->Label.Sid);
  if (count == 0) return std::nullopt;
  return *GetSidSubAuthority(label->Label.Sid, count - 1);
}

std::optional<DWORD> ForegroundProcessIntegrity(DWORD* process_id) {
  *process_id = 0;
  const HWND foreground = GetForegroundWindow();
  if (!foreground) return std::nullopt;
  GetWindowThreadProcessId(foreground, process_id);
  if (*process_id == 0) return std::nullopt;

  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                               *process_id);
  if (!process) return std::nullopt;
  const auto integrity = ProcessIntegrityLevel(process);
  CloseHandle(process);
  return integrity;
}

// Check whether the current thread is already attached to the active Default
// input desktop. Avoiding SetThreadDesktop on the common path prevents
// injected overlays/hooks or restricted DESKTOP_JOURNALPLAYBACK ACLs from
// permanently breaking SendInput with ERROR_BUSY / ERROR_ACCESS_DENIED.
bool IsCurrentThreadOnActiveDefaultDesktop() {
  HDESK current = GetThreadDesktop(GetCurrentThreadId());
  if (!IsDesktopReceivingInput(current)) return false;
  if (_wcsicmp(GetDesktopNameW(current).c_str(), L"Default") != 0) return false;
  HDESK input = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (input == nullptr) return false;
  const bool active_default =
      IsDesktopReceivingInput(input) &&
      _wcsicmp(GetDesktopNameW(input).c_str(), L"Default") == 0;
  CloseDesktop(input);
  return active_default;
}

InputResult InjectOnUserDesktop(INPUT* inputs, UINT count) {
  if (!IsCurrentSessionUnlocked()) {
    return {0, ERROR_REQUIRES_INTERACTIVE_WINDOWSTATION};
  }
  ScopedInteractiveDesktop desktop;
  if (!IsCurrentThreadOnActiveDefaultDesktop()) {
    if (!desktop.Bind(L"")) {
      const DWORD error = GetLastError();
      // A library may have created a window/hook on an opted-in thread. This
      // failure occurs before SendInput, so retrying on the worker is safe.
      return {0, error != ERROR_SUCCESS ? error : ERROR_GEN_FAILURE,
              error == ERROR_BUSY};
    }
    if (!desktop.IsReceivingInput()) {
      return {0, ERROR_REQUIRES_INTERACTIVE_WINDOWSTATION};
    }
    // Lock screens and UAC still require the session-checked service path.
    if (_wcsicmp(desktop.name().c_str(), L"Default") != 0) {
      return {0, ERROR_ACCESS_DENIED};
    }
  }
  SetLastError(ERROR_SUCCESS);
  const UINT sent = SendInput(count, inputs, sizeof(INPUT));
  if (sent == count) return {sent, ERROR_SUCCESS, false, count, true};
  const DWORD error = GetLastError();
  return {sent, error != ERROR_SUCCESS ? error : ERROR_GEN_FAILURE, false,
          count, true};
}

class UserDesktopInputWorker {
 public:
  UserDesktopInputWorker() : thread_([this] { Run(); }) {}

  ~UserDesktopInputWorker() {
    StopWorker();
  }

  InputResult Send(INPUT* inputs, UINT count) {
    std::lock_guard<std::mutex> call_lock(call_mutex_);
    InputResult res = DispatchLocked(inputs, count);
    if (res.requires_worker && res.error == ERROR_BUSY) {
      // An injected hook or window poisoned this worker thread's desktop
      // binding. Respawn a clean thread once so input cannot stay permanently
      // stuck on ERROR_BUSY until process restart.
      RespawnWorkerLocked();
      res = DispatchLocked(inputs, count);
    }
    return res;
  }

 private:
  InputResult DispatchLocked(INPUT* inputs, UINT count) {
    std::packaged_task<InputResult()> task(
        [inputs, count] { return InjectOnUserDesktop(inputs, count); });
    auto result = task.get_future();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      pending_.push(std::move(task));
    }
    wake_.notify_one();
    return result.get();
  }

  void StopWorker() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    wake_.notify_one();
    if (thread_.joinable()) thread_.join();
  }

  void RespawnWorkerLocked() {
    StopWorker();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = false;
    }
    thread_ = std::thread([this] { Run(); });
  }

  void Run() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      wake_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
      if (pending_.empty()) return;
      auto task = std::move(pending_.front());
      pending_.pop();
      lock.unlock();
      task();
      lock.lock();
    }
  }

  std::mutex call_mutex_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::queue<std::packaged_task<InputResult()>> pending_;
  bool stopping_ = false;
  std::thread thread_;
};

}  // namespace

UINT SendInputOnUserDesktop(const INPUT& input) {
  INPUT copy = input;
  return SendInputOnUserDesktop(&copy, 1);
}

UINT SendInputOnUserDesktop(INPUT* inputs, UINT count) {
  if (!inputs || count == 0) {
    user_input_zero_insertions = false;
    SetLastError(ERROR_INVALID_PARAMETER);
    return 0;
  }
  InputResult result{0, ERROR_SUCCESS, true};
  if (ScopedUserDesktopInputThread::IsCurrent())
    result = InjectOnUserDesktop(inputs, count);
  if (result.requires_worker) {
    static UserDesktopInputWorker worker;
    result = worker.Send(inputs, count);
  }
  user_input_zero_insertions = result.send_input_attempted && !result.sent;
  const DWORD error = result.error;
  if (error != ERROR_SUCCESS && inputs[0].type == INPUT_KEYBOARD) {
    // A burst of mouse failures must not suppress a keyboard diagnostic.
    // Text commits contain at least one down/up pair. Never log the buffer.
    static thread_local ULONGLONG last_failure[2]{};
    auto& last = last_failure[count > 1];
    const auto now = GetTickCount64();
    if (!last || now - last >= 2000) {
      last = now;
      LOG_WARN("{} input failed: route=direct reason={} code={} sent={} "
               "expected={} foreground_elevated={}",
               count > 1 ? "Text" : "Keyboard",
               !result.send_input_attempted ? "desktop_unavailable" :
               result.sent ? "partial_send" : "zero_insertions",
               error, result.sent, count, ForegroundElevationForInputLog());
    }
  } else if (error != ERROR_SUCCESS) {
    // Include session identity even when Windows reports no useful SendInput
    // error (for example UIPI). Keep repeated mouse-move failures bounded.
    static std::mutex log_mutex;
    static ULONGLONG last_log_tick = 0;
    std::lock_guard<std::mutex> lock(log_mutex);
    const ULONGLONG now = GetTickCount64();
    if (last_log_tick == 0 || now - last_log_tick >= 2000) {
      DWORD session_id = 0xFFFFFFFF;
      ProcessIdToSessionId(GetCurrentProcessId(), &session_id);
      if (result.send_input_attempted) {
        DWORD foreground_pid = 0;
        const auto host_integrity = ProcessIntegrityLevel(GetCurrentProcess());
        const auto foreground_integrity =
            ForegroundProcessIntegrity(&foreground_pid);
        const bool higher_integrity_target =
            host_integrity && foreground_integrity &&
            *foreground_integrity > *host_integrity;
        LOG_WARN(
            "SendInput insertion incomplete: sent={}, requested={}, "
            "error={}, session_id={}, foreground_pid={}, host_integrity={}, "
            "foreground_integrity={}, higher_integrity_target={}, "
            "uipi_likely={}",
            result.sent, result.requested, error, session_id, foreground_pid,
            host_integrity.value_or(0xFFFFFFFF),
            foreground_integrity.value_or(0xFFFFFFFF), higher_integrity_target,
            higher_integrity_target && result.sent == 0);
      } else {
        LOG_WARN("User desktop input unavailable before SendInput: "
                 "session_id={}, error={}", session_id, error);
      }
      last_log_tick = now;
    }
  }
  SetLastError(error);
  return result.sent;
}

}  // namespace crossdesk

// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "gamepad_ipc.h"
#include "platform/windows/executable_path.h"
#include <new>

namespace crossdesk::pad {
// Windows HID/SDL startup and shutdown can block for multiple seconds, even
// with no pad plugged in. Keep SDL on a main thread of its own. Everything
// here except the empty Initialize and final Shutdown runs on the input pump.
class GamepadProcess {
  using Command = GamepadChannel::Command;
 public:
  GamepadProcess() = default;
  GamepadProcess(const GamepadProcess&) = delete;
  GamepadProcess& operator=(const GamepadProcess&) = delete;
  ~GamepadProcess() { Shutdown(); }
  bool Initialize() { return true; }

  template<class Active>
  bool Read(Snapshot& sample, Active active) {
    if (!process_) {
      if (GetTickCount64() < retry_at_) return false;
      if (!Launch()) return Failed();
    }
    // A focus change may have abandoned a pending poll. Always consume its
    // acknowledgement and discard its data before asking for a fresh sample.
    if (pending_ && !Finish(active)) return false;
    if (!active()) return false;
    if (!Submit(Command::Read) || !Finish(active)) return false;
    sample = channel_->sample;
    return true;
  }

  void Suspend() {
    if (process_ && !pending_) Submit(Command::Suspend);
  }

  // A short popup keeps the SDL lifetime intact. Once a controller stays
  // unfocused for a while the input worker also retires its idle process.
  void Idle() { Shutdown(); }

  void Shutdown() {
    if (pending_ && WaitForSingleObject(reply_, 40) == WAIT_OBJECT_0) pending_ = false;
    if (process_ && !pending_) {
      channel_->command = Command::Exit;
      if (SetEvent(request_)) WaitForSingleObject(process_, 100);
    }
    Close();
  }

 private:
  bool Submit(Command command) {
    channel_->command = command;
    if (!SetEvent(request_)) return Failed();
    deadline_ = GetTickCount64() + 15000;
    pending_ = true;
    return true;
  }

  template<class Active>
  bool Finish(Active active) {
    HANDLE handles[] = {reply_, process_};
    while (active()) {
      const auto wait = WaitForMultipleObjects(2, handles, FALSE, 8);
      if (wait == WAIT_OBJECT_0) {
        pending_ = false;
        return true;
      }
      if (wait != WAIT_TIMEOUT || GetTickCount64() >= deadline_) return Failed();
    }
    return false;
  }

  bool Failed() {
    Close();
    retry_at_ = GetTickCount64() + 5000;
    return false;
  }

  void Close() {
    // The job owns only this reader. Its last handle also closes if the UI
    // crashes, including when a device driver isn't answering requests.
    if (channel_) UnmapViewOfFile(channel_);
    channel_ = nullptr;
    for (auto* handle : {&job_, &process_, &request_, &reply_, &mapping_}) {
      if (*handle) CloseHandle(*handle);
      *handle = nullptr;
    }
    pending_ = false;
  }

  bool Launch() {
    const auto path = platform::SiblingExecutablePath(L"farlink_gamepad_reader.exe");
    if (path.empty()) return false;
    job_ = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job_ || !SetInformationJobObject(job_, JobObjectExtendedLimitInformation,
                                         &limits, sizeof(limits))) return false;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0,
                                  sizeof(GamepadChannel), nullptr);
    request_ = CreateEventW(&sa, FALSE, FALSE, nullptr);
    reply_ = CreateEventW(&sa, FALSE, FALSE, nullptr);
    if (!mapping_ || !request_ || !reply_) return false;
    auto* view = MapViewOfFile(mapping_, FILE_MAP_WRITE, 0, 0, sizeof(GamepadChannel));
    if (!view) return false;
    channel_ = new (view) GamepadChannel{};
    HANDLE handles[] = {mapping_, request_, reply_};
    std::wstring command = L"\"" + path.wstring() + L"\" --gamepad-reader";
    for (auto h : handles) command += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(h));
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<unsigned char> storage(bytes);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes)) return false;
    PROCESS_INFORMATION child{};
    const bool created = UpdateProcThreadAttribute(
        startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        handles, sizeof(handles), nullptr, nullptr) &&
        CreateProcessW(path.c_str(), command.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
            nullptr, path.parent_path().c_str(), &startup.StartupInfo, &child);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    for (auto h : handles) SetHandleInformation(h, HANDLE_FLAG_INHERIT, 0);
    if (!created) return false;
    process_ = child.hProcess;
    const bool ok = AssignProcessToJobObject(job_, process_) &&
                    ResumeThread(child.hThread) != DWORD(-1);
    if (!ok) TerminateProcess(process_, 1);
    CloseHandle(child.hThread);
    return ok;
  }

  HANDLE job_ = nullptr, process_ = nullptr, mapping_ = nullptr;
  HANDLE request_ = nullptr, reply_ = nullptr;
  GamepadChannel* channel_ = nullptr;
  ULONGLONG deadline_ = 0, retry_at_ = 0;
  bool pending_ = false;
};
}  // namespace crossdesk::pad

// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "features/input/gamepad_snapshot.h"
#include <charconv>
#include <cstring>

namespace crossdesk::pad {
// Single-request channel in a private, inherited mapping. Only the controller
// writes the command. Only the reader writes the snapshot. The two auto-reset
// events transfer ownership; there is no input queue to replay after a stall.
struct GamepadChannel {
  enum class Command : uint32_t { Read, Suspend, Exit };
  static constexpr uint32_t kVersion = 0x46475001;
  uint32_t version = kVersion;
  Command command = Command::Suspend;
  Snapshot sample{};
};

// This entry point runs on the reader process's main thread. It deliberately
// has no Flutter, session, network, account or remote-input code.
template<class Source>
int RunGamepadReader(int argc, char** argv) {
  if (argc != 5 || std::strcmp(argv[1], "--gamepad-reader") != 0) return 1;
  HANDLE handles[3]{};
  for (int i = 0; i < 3; ++i) {
    const char* arg = argv[i + 2];
    const auto* end = arg + std::strlen(arg);
    uintptr_t n = 0;
    const auto parsed = std::from_chars(arg, end, n);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !n) return 1;
    handles[i] = reinterpret_cast<HANDLE>(n);
    DWORD flags = 0;
    if (!GetHandleInformation(handles[i], &flags) || !(flags & HANDLE_FLAG_INHERIT)) return 1;
    SetHandleInformation(handles[i], HANDLE_FLAG_INHERIT, 0);
  }
  auto* channel = static_cast<GamepadChannel*>(
      MapViewOfFile(handles[0], FILE_MAP_WRITE, 0, 0, sizeof(GamepadChannel)));
  if (!channel || channel->version != GamepadChannel::kVersion) return 1;
  Source source;
  if (!source.Initialize()) return 1;
  bool reading = false;
  for (;;) {
    // Also close devices if focus was lost while a driver call was pending.
    const auto wait = WaitForSingleObject(handles[1], reading ? 250 : INFINITE);
    if (wait == WAIT_TIMEOUT) {
      source.Suspend();
      reading = false;
      continue;
    }
    if (wait != WAIT_OBJECT_0 || channel->command == GamepadChannel::Command::Exit) break;
    if (channel->command == GamepadChannel::Command::Suspend) {
      source.Suspend();
      reading = false;
    } else {
      reading = true;
      if (!source.Read(channel->sample, [] { return true; })) break;
    }
    if (!SetEvent(handles[2])) break;
  }
  source.Suspend();
  source.Shutdown();
  UnmapViewOfFile(channel);
  for (auto handle : handles) CloseHandle(handle);
  return 0;
}
}  // namespace crossdesk::pad

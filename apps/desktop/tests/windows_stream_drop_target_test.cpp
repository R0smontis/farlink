// SPDX-License-Identifier: GPL-3.0-only
#include <windows.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <chrono>
#include <filesystem>
#include <iostream>

#include "crossdesk_ui.h"
#include "platform/shell_file_drag.h"

namespace {
using Microsoft::WRL::ComPtr;
using namespace crossdesk::shell_drag;

bool Fail(const char* message) {
  std::cerr << message << '\n';
  return false;
}

bool DropAndRestore(HWND window, const std::filesystem::path& file) {
  const auto registered = [window] {
    return reinterpret_cast<IDropTarget*>(GetPropW(window, L"OleDropTargetInterface"));
  };
  auto* const original = registered();
  if (!original) return Fail("StreamWindow has no native Winit drop target");

  ComPtr<IShellItem> item;
  ComPtr<IDataObject> files;
  if (FAILED(SHCreateItemFromParsingName(file.c_str(), nullptr, IID_PPV_ARGS(&item))) ||
      FAILED(item->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&files))))
    return Fail("Could not create a shell file data object");

  // Hiding/re-entering control mode also reinstalls on the same live HWND.
  for (int pass = 0; pass < 2; ++pass) {
    int copies = 0;
    auto bridge = InstallDropTarget(window, {
        [](float, float) { return true; },
        [&](std::vector<std::string> paths, float, float, Operation op) {
          if (op != Operation::Copy || paths.size() != 1) return;
          const auto& path = paths.front();
          if (std::filesystem::equivalent(std::u8string(path.begin(), path.end()), file)) ++copies;
        }, false, []() -> bool { throw 1; }});
    auto* target = registered();
    if (!bridge || !target || target == original) return Fail("Bridge did not take over the stream target");
    DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
    POINTL point{};
    if (FAILED(target->DragEnter(files.Get(), MK_RBUTTON, point, &effect)) || effect != DROPEFFECT_COPY ||
        FAILED(target->Drop(files.Get(), MK_RBUTTON, point, &effect)) || effect != DROPEFFECT_COPY ||
        copies != 1 || !std::filesystem::exists(file))
      return Fail("Throwing move policy did not fall back to copy while retaining the source");
    bridge.reset();
    if (registered() != original) return Fail("Native Winit drop target was not restored");
  }
  return true;
}
}  // namespace

int main() {
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  wchar_t exe[MAX_PATH];
  const DWORD size = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (!size || size == MAX_PATH) return 1;
  auto stream = crossdesk::ui::StreamWindow::create();
  stream->show();
  using namespace std::chrono_literals;
  auto deadline = std::chrono::steady_clock::now() + 5s;
  int verified = 0;
  slint::Timer tick;
  tick.start(slint::TimerMode::Repeated, 16ms, [&] {
    // show() can queue native window creation until Winit resumes its event loop.
    const HWND window = stream->window().win32_hwnd();
    if (!window) {
      if (std::chrono::steady_clock::now() < deadline) return;
      Fail("Winit did not create the native stream window");
    } else if (DropAndRestore(window, exe)) {
      stream->hide();
      if (++verified == 1) {
        stream = crossdesk::ui::StreamWindow::create();
        stream->show();
        deadline = std::chrono::steady_clock::now() + 5s;
        return;
      }
    }
    tick.stop();
    slint::quit_event_loop();
  });
  slint::run_event_loop(slint::EventLoopMode::RunUntilQuit);
  if (verified != 2) return 1;
  std::cout << "Two native StreamWindows reopened; four file drops delivered and Winit targets restored\n";
  return 0;
}

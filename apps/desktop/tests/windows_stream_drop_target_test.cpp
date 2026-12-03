// SPDX-License-Identifier: GPL-3.0-only
#include <windows.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <filesystem>
#include <iostream>
#include <string_view>

#include "crossdesk_ui.h"
#include "platform/shell_file_drag.h"

namespace {
using Microsoft::WRL::ComPtr;
using namespace crossdesk::shell_drag;

bool Fail(const char* message) {
  std::cerr << message << '\n';
  return false;
}

bool OpenAndDrop(const std::filesystem::path& file) {
  auto stream = crossdesk::ui::StreamWindow::create();
  stream->show();
  const HWND window = static_cast<HWND>(stream->window().win32_hwnd());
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

  const auto utf8 = file.u8string();
  const std::string_view expected(reinterpret_cast<const char*>(utf8.data()), utf8.size());

  // Hiding/re-entering control mode also reinstalls on the same live HWND.
  for (int pass = 0; pass < 2; ++pass) {
    int copies = 0;
    auto bridge = InstallDropTarget(window, {
        [](float, float) { return true; },
        [&](std::vector<std::string> paths, float, float, Operation op) {
          if (op == Operation::Copy && paths.size() == 1 && paths.front() == expected) ++copies;
        }, false, [] { return false; }});
    auto* target = registered();
    if (!bridge || !target || target == original) return Fail("Bridge did not take over the stream target");
    DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
    POINTL point{};
    if (FAILED(target->DragEnter(files.Get(), MK_LBUTTON, point, &effect)) || effect != DROPEFFECT_COPY ||
        FAILED(target->Drop(files.Get(), 0, point, &effect)) || effect != DROPEFFECT_COPY || copies != 1)
      return Fail("Explorer file drop was not delivered exactly once as a copy");
    bridge.reset();
    if (registered() != original) return Fail("Native Winit drop target was not restored");
  }
  stream->hide();
  return true;
}
}  // namespace

int main() {
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  wchar_t exe[MAX_PATH];
  const DWORD size = GetModuleFileNameW(nullptr, exe, MAX_PATH);
  if (!size || size == MAX_PATH) return 1;
  if (!OpenAndDrop(exe) || !OpenAndDrop(exe)) return 1;
  std::cout << "Two native StreamWindows reopened; four file drops delivered and Winit targets restored\n";
  return 0;
}

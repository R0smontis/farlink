#pragma once

#include <Windows.h>
#include <ShlObj.h>

#include <filesystem>

#include "platform/machine_identity.h"

namespace crossdesk::platform {

inline std::filesystem::path FarlinkKnownFolder(REFKNOWNFOLDERID id) {
  PWSTR path = nullptr;
  if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &path)))
    return {};
  std::filesystem::path result(path);
  CoTaskMemFree(path);
  return result;
}

inline std::filesystem::path InstalledFarlinkDirectory() {
  auto path = FarlinkKnownFolder(FOLDERID_ProgramFiles);
  if (!path.empty()) path /= kMachineAppNameWide;
  return path;
}

inline bool SameWindowsPath(const std::filesystem::path& a,
                            const std::filesystem::path& b) {
  return !a.empty() && !b.empty() &&
         CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

}  // namespace crossdesk::platform

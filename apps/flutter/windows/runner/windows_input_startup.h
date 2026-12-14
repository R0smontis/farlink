#pragma once

#include <Windows.h>

#include <string>
#include <vector>

namespace farlink {

inline constexpr wchar_t kSingleInstanceMutex[] = L"Local\\FarlinkFlutterSingleInstanceMutex";

// Return false only after the user accepted a one-session GUI relaunch and
// Windows started the replacement. A service bootstrap leaves the GUI as-is.
bool PrepareWindowsInput(const std::wstring& executable, const wchar_t* arguments,
                         std::vector<std::string>& dart_arguments);

}  // namespace farlink

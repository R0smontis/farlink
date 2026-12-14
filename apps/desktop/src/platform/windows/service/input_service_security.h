#pragma once

#include <Windows.h>
#include <Aclapi.h>
#include <sddl.h>

#include <filesystem>

#include "installation_directory.h"
#include "service_host.h"

namespace crossdesk::input_service {

inline constexpr wchar_t kServiceExecutable[] = L"farlink_service.exe";
inline constexpr wchar_t kSessionHelper[] = L"farlink_session_helper.exe";

inline bool AdministratorProcess() {
  BYTE sid[SECURITY_MAX_SID_SIZE];
  DWORD size = sizeof(sid);
  BOOL member = FALSE;
  return CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid, &size) &&
         CheckTokenMembership(nullptr, sid, &member) && member;
}

namespace detail {
struct SecurityData {
  PSID installer = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  ~SecurityData() {
    if (descriptor) LocalFree(descriptor);
    if (installer) LocalFree(installer);
  }
};

// Only the system, Administrators and Windows Modules Installer may own or
// change code in the service search directory. Inherit-only creator ACEs do
// not grant access to the object itself. Reject unfamiliar allow ACE types.
inline bool ProtectedObject(const std::filesystem::path& path, bool directory) {
  const DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes == INVALID_FILE_ATTRIBUTES ||
      (attributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
      bool(attributes & FILE_ATTRIBUTE_DIRECTORY) != directory) return false;
  SecurityData security;
  if (!ConvertStringSidToSidW(
          L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464",
          &security.installer)) return false;
  PSID owner = nullptr;
  PACL dacl = nullptr;
  if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT,
          OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner,
          nullptr, &dacl, nullptr, &security.descriptor) != ERROR_SUCCESS ||
      !dacl) return false;
  const auto privileged = [&](PSID sid) {
    return sid && (IsWellKnownSid(sid, WinBuiltinAdministratorsSid) ||
                   IsWellKnownSid(sid, WinLocalSystemSid) ||
                   EqualSid(sid, security.installer));
  };
  if (!privileged(owner)) return false;
  constexpr DWORD writable = FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA |
      FILE_WRITE_ATTRIBUTES | FILE_DELETE_CHILD | WRITE_DAC | WRITE_OWNER |
      DELETE | GENERIC_WRITE | GENERIC_ALL;
  for (DWORD i = 0; i < dacl->AceCount; ++i) {
    void* raw = nullptr;
    if (!GetAce(dacl, i, &raw)) return false;
    const auto* header = static_cast<const ACE_HEADER*>(raw);
    if (header->AceFlags & INHERIT_ONLY_ACE ||
        header->AceType == ACCESS_DENIED_ACE_TYPE) continue;
    if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) return false;
    auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
    if ((ace->Mask & writable) && !privileged(&ace->SidStart)) return false;
  }
  return true;
}
}  // namespace detail

// Setup calls this before replacing any files. A pre-existing writable DLL,
// junction or legacy users-modify Flutter data directory is not a trusted base.
inline bool ProtectedInstallDirectory(bool allow_missing) {
  const auto root = platform::InstalledFarlinkDirectory();
  if (root.empty() || !detail::ProtectedObject(root.parent_path(), true))
    return false;
  if (GetFileAttributesW(root.c_str()) == INVALID_FILE_ATTRIBUTES)
    return allow_missing && GetLastError() == ERROR_FILE_NOT_FOUND;
  if (!detail::ProtectedObject(root, true)) return false;
  std::error_code error;
  // Validate the loadable Flutter bundle as well as the service DLL search
  // directory. Never recurse into a link or a user-controlled subtree.
  std::filesystem::recursive_directory_iterator entry(root, error), end;
  for (; !error && entry != end; entry.increment(error)) {
    const auto& path = entry->path();
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        !detail::ProtectedObject(path, (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0))
      return false;
  }
  return !error;
}

inline bool ProtectedServicePair(const std::filesystem::path& service) {
  const auto root = platform::InstalledFarlinkDirectory();
  return !root.empty() && platform::SameWindowsPath(service, root / kServiceExecutable) &&
         ProtectedInstallDirectory(false) &&
         detail::ProtectedObject(service, false) &&
         detail::ProtectedObject(root / kSessionHelper, false);
}

inline bool IsSiblingClient(DWORD pid, const std::filesystem::path& directory,
                            bool allow_service = false) {
  if (!pid || directory.empty()) return false;
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process) return false;
  wchar_t image[MAX_PATH]{};
  DWORD length = MAX_PATH;
  const bool queried = QueryFullProcessImageNameW(process, 0, image, &length) != FALSE;
  CloseHandle(process);
  if (!queried) return false;
  const std::filesystem::path client(image);
  if (!platform::SameWindowsPath(client.parent_path(), directory)) return false;
  const auto name = client.filename();
  return _wcsicmp(name.c_str(), L"farlink_app.exe") == 0 ||
         _wcsicmp(name.c_str(), L"farlink.exe") == 0 ||
         (allow_service && _wcsicmp(name.c_str(), kServiceExecutable) == 0);
}

inline DWORD RunningServicePid() {
  SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!manager) return 0;
  SC_HANDLE service = OpenServiceW(manager, kCrossDeskServiceName, SERVICE_QUERY_STATUS);
  CloseServiceHandle(manager);
  if (!service) return 0;
  SERVICE_STATUS_PROCESS status{};
  DWORD bytes = 0;
  const bool running = QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
      reinterpret_cast<LPBYTE>(&status), sizeof(status), &bytes) &&
      status.dwCurrentState == SERVICE_RUNNING;
  CloseServiceHandle(service);
  return running ? status.dwProcessId : 0;
}

}  // namespace crossdesk::input_service

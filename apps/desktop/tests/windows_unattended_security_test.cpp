#include <Windows.h>
#include <Aclapi.h>
#include <sddl.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>

#include "unattended_config.h"

namespace {
bool Check(bool condition, const char* message) {
  if (!condition) std::cerr << message << ", Win32=" << GetLastError() << '\n';
  return condition;
}
}  // namespace

int main() {
  using crossdesk::unattended_detail::PreparePrivateDirectory;
  if (!Check(crossdesk::IsAdministratorProcess(), "Run this test elevated"))
    return 1;
  const auto root =
      std::filesystem::temp_directory_path() /
      (L"crossdesk-unattended-test-" + std::to_wstring(GetCurrentProcessId()));
  struct Cleanup {
    std::filesystem::path path;
    ~Cleanup() {
      std::error_code error;
      std::filesystem::remove_all(path, error);
    }
  } cleanup{root};
  // Never reuse/remove a directory we did not create for this test.
  if (std::filesystem::exists(root)) {
    cleanup.path.clear();
    return 1;
  }
  if (!Check(PreparePrivateDirectory(root, true), "create private profile") ||
      !Check(PreparePrivateDirectory(root, true),
             "idempotent profile validation"))
    return 1;
  // The old GUI can leave a stale ownership marker during an update. Model
  // a reader that still denies replacement, without touching a real profile.
  using crossdesk::unattended_detail::MachineWriteFailure;
  using crossdesk::unattended_detail::OpenPrivateMachineFile;
  using crossdesk::unattended_detail::WritePrivateMachineFile;
  const auto marker = root / L"gui-owner.json";
  MachineWriteFailure failure;
  if (!Check(WritePrivateMachineFile(root, marker, "old", &failure), "seed old GUI marker"))
    return 1;
  HANDLE reader = OpenPrivateMachineFile(
      root, marker, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING);
  if (!Check(reader != INVALID_HANDLE_VALUE, "hold a non-delete-sharing reader")) return 1;
  const bool blocked = !WritePrivateMachineFile(root, marker, "new", &failure);
  CloseHandle(reader);
  if (!Check(blocked && failure.Retryable() && std::string_view(failure.stage) == "replace",
             "surface transient GUI marker contention")) return 1;
  std::cout << "Blocked marker replacement: " << failure.stage << ", Win32=" << failure.code << '\n';
  auto marker_contents = [&] {
    std::ifstream stream(marker);
    std::string contents;
    stream >> contents;
    return contents;
  };
  if (!Check(marker_contents() == "old", "retain existing marker after failure")) return 1;
  for (const auto& entry : std::filesystem::directory_iterator(root)) {
    if (!Check(entry.path() == marker, "remove failed staging file")) return 1;
  }
  if (!Check(WritePrivateMachineFile(root, marker, "new", &failure) &&
                 failure.code == ERROR_SUCCESS && !failure.Retryable() && marker_contents() == "new",
             "retry after reader releases marker"))
    return 1;
  const auto directory = root / L"directory";
  if (!Check(PreparePrivateDirectory(directory, true) &&
                 !WritePrivateMachineFile(root, directory, "invalid", &failure) &&
                 !failure.Retryable() && std::filesystem::is_directory(directory),
             "do not retry or replace a directory")) return 1;
  const auto alias = root / L"other-name.json";
  if (!Check(CreateHardLinkW(alias.c_str(), marker.c_str(), nullptr) != FALSE,
             "create marker hard link") ||
      !Check(!WritePrivateMachineFile(root, marker, "bad", &failure) &&
                 !failure.Retryable() && marker_contents() == "new",
             "do not replace or retry a multiply linked marker")) return 1;
  std::filesystem::remove(alias);
  const auto secret = root / L"credential.txt";
  {
    std::ofstream output(secret);
    output << "test credential";
  }

  HANDLE token = nullptr, restricted = nullptr;
  BYTE admin_sid[SECURITY_MAX_SID_SIZE];
  DWORD sid_size = sizeof(admin_sid);
  if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, admin_sid,
                          &sid_size) ||
      !OpenProcessToken(GetCurrentProcess(),
                        TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY |
                            TOKEN_IMPERSONATE,
                        &token))
    return 1;
  SID_AND_ATTRIBUTES disabled{admin_sid, 0};
  const bool restricted_ok =
      CreateRestrictedToken(token, DISABLE_MAX_PRIVILEGE, 1, &disabled, 0,
                            nullptr, 0, nullptr, &restricted) != FALSE;
  CloseHandle(token);
  if (!Check(restricted_ok, "create unprivileged token")) return 1;
  const bool impersonated = ImpersonateLoggedOnUser(restricted) != FALSE;
  bool denied = false;
  if (impersonated) {
    HANDLE file = CreateFileW(secret.c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, 0, nullptr);
    denied =
        file == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED;
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (!RevertToSelf()) std::terminate();
  }
  CloseHandle(restricted);
  if (!Check(impersonated && denied,
             "ordinary token must not read credentials"))
    return 1;

  const auto link = root / L"link";
  if (!Check(CreateSymbolicLinkW(link.c_str(), root.c_str(),
                                 SYMBOLIC_LINK_FLAG_DIRECTORY) != FALSE,
             "create directory link") ||
      !Check(!PreparePrivateDirectory(link, false),
             "reject directory reparse points") ||
      !Check(!WritePrivateMachineFile(root, link, "bad", &failure) && !failure.Retryable(),
             "do not replace or retry reparse points"))
    return 1;
  std::filesystem::remove(link);

  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
          L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;GR;;;WD)",
          SDDL_REVISION_1, &descriptor, nullptr))
    return 1;
  BOOL present = FALSE, defaulted = FALSE;
  PACL dacl = nullptr;
  GetSecurityDescriptorDacl(descriptor, &present, &dacl, &defaulted);
  const auto result = SetNamedSecurityInfoW(
      const_cast<wchar_t*>(root.c_str()), SE_FILE_OBJECT,
      DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr,
      nullptr, dacl, nullptr);
  LocalFree(descriptor);
  if (!Check(result == ERROR_SUCCESS, "make profile permissive") ||
      !Check(!PreparePrivateDirectory(root, false),
             "reject exposed credentials") ||
      !Check(!PreparePrivateDirectory(root, true),
             "never silently adopt an unsafe profile") ||
      !Check(!WritePrivateMachineFile(root, marker, "bad", &failure) &&
                 !failure.Retryable() && marker_contents() == "new",
             "do not replace or retry a marker in an unsafe profile"))
    return 1;
  std::cout << "Unattended profile ACL and reparse-point checks passed\n";
}

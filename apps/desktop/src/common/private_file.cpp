#include "private_file.h"

#include <openssl/rand.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>


#include <fstream>
#include <memory>
#include <stdexcept>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <Aclapi.h>
#include <sddl.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace crossdesk::private_file {
namespace {
void Require(bool ok, const char* error) {
  if (!ok) throw std::runtime_error(error);
}
constexpr size_t kMaxPrivateFileSize = 2 * 1024 * 1024;
#ifndef _WIN32
struct FileDescriptor {
  int value;
  ~FileDescriptor() {
    if (value >= 0) ::close(value);
  }
};
#endif

std::string RandomSuffix() {
  unsigned char bytes[16];
  Require(RAND_bytes(bytes, sizeof(bytes)) == 1, "Secure random source unavailable");
  constexpr char hex[] = "0123456789abcdef";
  std::string value;
  for (auto byte : bytes) { value += hex[byte >> 4]; value += hex[byte & 15]; }
  return value;
}
#ifdef _WIN32
std::vector<unsigned char> CurrentUser() {
  HANDLE token = nullptr;
  Require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token),
          "Cannot open user token");
  DWORD size = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &size);
  std::vector<unsigned char> data(size);
  bool ok = GetTokenInformation(token, TokenUser, data.data(), size, &size);
  CloseHandle(token);
  Require(ok, "Cannot read user token");
  return data;
}
PSECURITY_DESCRIPTOR PrivateSecurityDescriptor(bool directory) {
  auto user = CurrentUser();
  LPWSTR sid = nullptr;
  Require(ConvertSidToStringSidW(
              reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &sid),
          "Cannot read user SID");
  // An elevated token can default to Administrators as the owner even when
  // its DACL grants access only to TokenUser. Always set both explicitly.
  const auto acl = L"O:" + std::wstring(sid) + L"D:P(A;" +
                   (directory ? L"OICI" : L"") + L";FA;;;" + sid + L")";
  LocalFree(sid);
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  Require(ConvertStringSecurityDescriptorToSecurityDescriptorW(
              acl.c_str(), SDDL_REVISION_1, &descriptor, nullptr),
          "Cannot protect private file");
  return descriptor;
}
#endif
}  // namespace

void Write(const std::filesystem::path& path, const std::string& text) {
  Require(text.size() <= kMaxPrivateFileSize, "private file too large");
  const auto temporary = path.parent_path() / (".write-" + RandomSuffix());
#ifdef _WIN32
  auto descriptor = PrivateSecurityDescriptor(false);
  SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
  HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, &security,
                            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  LocalFree(descriptor);
  Require(file != INVALID_HANDLE_VALUE, "Cannot create private file");
  DWORD written = 0;
  bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()),
                      &written, nullptr) &&
            written == text.size() && FlushFileBuffers(file);
  CloseHandle(file);
  if (!ok || !MoveFileExW(temporary.c_str(), path.c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DeleteFileW(temporary.c_str());
    throw std::runtime_error("Cannot persist private file");
  }
#else
  int fd =
      open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  Require(fd >= 0, "Cannot create private file");
  size_t offset = 0;
  while (offset < text.size()) {
    const auto count = write(fd, text.data() + offset, text.size() - offset);
    if (count <= 0) break;
    offset += static_cast<size_t>(count);
  }
  bool ok = offset == text.size() && fsync(fd) == 0;
  close(fd);
  if (!ok || rename(temporary.c_str(), path.c_str()) != 0) {
    unlink(temporary.c_str());
    throw std::runtime_error("Cannot persist private file");
  }
  const int directory = open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  const bool durable = directory >= 0 && fsync(directory) == 0;
  if (directory >= 0) close(directory);
  Require(durable, "Cannot persist private directory entry");
#endif
}
namespace {
#ifdef _WIN32
using FileHandle = std::unique_ptr<void, decltype(&CloseHandle)>;
FileHandle OpenPrivatePath(const std::filesystem::path& path, DWORD access) {
  // Keep the object open without FILE_SHARE_DELETE so validation and legacy
  // owner repair cannot operate on a replacement at the same path.
  HANDLE file = CreateFileW(
      path.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
      OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
      nullptr);
  Require(file != INVALID_HANDLE_VALUE, "Cannot open private path");
  return {file, CloseHandle};
}
void CheckPrivateWindowsPath(const std::filesystem::path& path) {
  auto file = OpenPrivatePath(path, READ_CONTROL);
  BY_HANDLE_FILE_INFORMATION info{};
  Require(GetFileInformationByHandle(file.get(), &info) &&
              !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT),
          "private path cannot be a reparse point");
  auto user = CurrentUser();
  auto sid = reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
  PSID owner = nullptr;
  PACL acl = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  Require(GetSecurityInfo(
              file.get(), SE_FILE_OBJECT,
              OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner,
              nullptr, &acl, nullptr, &descriptor) == ERROR_SUCCESS,
          "Cannot read private file permissions");
  std::unique_ptr<void, decltype(&LocalFree)> security(descriptor, LocalFree);
  bool ok = acl && acl->AceCount > 0;
  // Only the exact protected, full-access DACL written by older versions is
  // eligible for owner repair. Never adopt a shared or foreign-user profile.
  SECURITY_DESCRIPTOR_CONTROL control{};
  DWORD revision = 0;
  bool legacy = owner && IsWellKnownSid(owner, WinBuiltinAdministratorsSid) &&
                GetSecurityDescriptorControl(descriptor, &control, &revision) &&
                (control & SE_DACL_PROTECTED) && acl && acl->AceCount == 1;
  for (DWORD i = 0; ok && i < acl->AceCount; ++i) {
    void* raw = nullptr;
    if (!GetAce(acl, i, &raw)) {
      ok = false;
      break;
    }
    const auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
    ok = ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
         EqualSid(const_cast<DWORD*>(&ace->SidStart), sid);
    const BYTE flags = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                           ? OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE
                           : 0;
    legacy =
        legacy && ace->Mask == FILE_ALL_ACCESS && ace->Header.AceFlags == flags;
  }
  Require(ok && owner && (EqualSid(owner, sid) || legacy),
          "private files must be accessible only by the current user");
  if (legacy) {
    auto writable = OpenPrivatePath(path, WRITE_OWNER);
    BY_HANDLE_FILE_INFORMATION current{};
    Require(GetFileInformationByHandle(writable.get(), &current) &&
                current.dwVolumeSerialNumber == info.dwVolumeSerialNumber &&
                current.nFileIndexHigh == info.nFileIndexHigh &&
                current.nFileIndexLow == info.nFileIndexLow &&
                SetSecurityInfo(writable.get(), SE_FILE_OBJECT,
                                OWNER_SECURITY_INFORMATION, sid, nullptr,
                                nullptr, nullptr) == ERROR_SUCCESS,
            "Cannot repair private file owner");
  }
}
void CreatePrivateDirectory(const std::filesystem::path& path, bool protect_existing) {
  if (!std::filesystem::exists(path)) {
    auto descriptor = PrivateSecurityDescriptor(true);
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    bool ok = CreateDirectoryW(path.c_str(), &security);
    LocalFree(descriptor);
    Require(ok, "Cannot create private directory");
  }
  if (protect_existing) {
    // The cache may predate identity storage and inherit a normal profile ACL.
    // Elevated older builds may have used Administrators as the owner. The
    // private-path check below repairs that owner after applying the user ACL.
    auto file = OpenPrivatePath(path, READ_CONTROL | WRITE_DAC);
    BY_HANDLE_FILE_INFORMATION info{};
    Require(GetFileInformationByHandle(file.get(), &info) &&
                (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT),
            "Invalid cache directory");
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR original = nullptr;
    Require(GetSecurityInfo(file.get(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                &owner, nullptr, nullptr, nullptr, &original) == ERROR_SUCCESS,
            "Cannot read cache directory owner");
    std::unique_ptr<void, decltype(&LocalFree)> original_guard(original, LocalFree);
    auto user = CurrentUser();
    Require(owner && (EqualSid(owner, reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid) ||
                     IsWellKnownSid(owner, WinBuiltinAdministratorsSid)),
            "Cache directory belongs to another user");
    auto descriptor = PrivateSecurityDescriptor(true);
    std::unique_ptr<void, decltype(&LocalFree)> descriptor_guard(descriptor, LocalFree);
    BOOL present = FALSE, defaulted = FALSE;
    PACL acl = nullptr;
    Require(GetSecurityDescriptorDacl(descriptor, &present, &acl, &defaulted) && present &&
                SetSecurityInfo(file.get(), SE_FILE_OBJECT,
                    DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                    nullptr, nullptr, acl, nullptr) == ERROR_SUCCESS,
            "Cannot protect cache directory");
  }
  CheckPrivateWindowsPath(path);
}
#endif
}  // namespace

std::string Read(const std::filesystem::path& path) {
#ifdef _WIN32
  CheckPrivateWindowsPath(path);
#else
  struct stat status{};
  Require(lstat(path.c_str(), &status) == 0 && S_ISREG(status.st_mode) &&
              status.st_uid == getuid() && (status.st_mode & 0077) == 0,
          "private file must be owned by this user with mode 0600");
#endif
  Require(std::filesystem::file_size(path) <= kMaxPrivateFileSize,
          "private file too large");
  std::ifstream input(path, std::ios::binary);
  Require(input.good(), "Cannot read private file");
  return {std::istreambuf_iterator<char>(input), {}};
}

std::string ReadLegacyAndRestrict(const std::filesystem::path& path) {
#ifdef _WIN32
  const auto parent = path.parent_path().empty()
                          ? std::filesystem::path(L".")
                          : path.parent_path();
  CheckPrivateWindowsPath(parent);
  auto directory = OpenPrivatePath(parent, READ_CONTROL);
  BY_HANDLE_FILE_INFORMATION directory_info{};
  Require(GetFileInformationByHandle(directory.get(), &directory_info) &&
              (directory_info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
              !(directory_info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT),
          "legacy parent must be a private directory");

  auto file = OpenPrivatePath(path, GENERIC_READ | READ_CONTROL | WRITE_DAC);
  BY_HANDLE_FILE_INFORMATION info{};
  Require(GetFileType(file.get()) == FILE_TYPE_DISK &&
              GetFileInformationByHandle(file.get(), &info) &&
              info.nNumberOfLinks == 1 &&
              !(info.dwFileAttributes &
                (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)),
          "legacy path must be a single-link regular file");
  LARGE_INTEGER size{};
  Require(GetFileSizeEx(file.get(), &size) && size.QuadPart >= 0 &&
              size.QuadPart <= static_cast<LONGLONG>(kMaxPrivateFileSize),
          "legacy file too large");

  auto user = CurrentUser();
  PSID current_user = reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid;
  PSID owner = nullptr;
  PSECURITY_DESCRIPTOR security_descriptor = nullptr;
  Require(GetSecurityInfo(file.get(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                          &owner, nullptr, nullptr, nullptr,
                          &security_descriptor) == ERROR_SUCCESS,
          "Cannot read legacy file owner");
  std::unique_ptr<void, decltype(&LocalFree)> security_guard(
      security_descriptor, LocalFree);
  Require(owner != nullptr, "Legacy file has no owner");
  if (EqualSid(owner, current_user)) {
    auto descriptor = PrivateSecurityDescriptor(false);
    std::unique_ptr<void, decltype(&LocalFree)> descriptor_guard(descriptor,
                                                                 LocalFree);
    BOOL present = FALSE, defaulted = FALSE;
    PACL acl = nullptr;
    Require(GetSecurityDescriptorDacl(descriptor, &present, &acl, &defaulted) &&
                present && acl &&
                SetSecurityInfo(file.get(), SE_FILE_OBJECT,
                                DACL_SECURITY_INFORMATION |
                                    PROTECTED_DACL_SECURITY_INFORMATION,
                                nullptr, nullptr, acl, nullptr) == ERROR_SUCCESS,
            "Cannot restrict legacy file permissions");
  } else {
    // This accepts only the narrowly recognized elevated legacy ACL and repairs
    // its owner. The open handle denies delete sharing, pinning file identity.
    CheckPrivateWindowsPath(path);
  }

  LARGE_INTEGER beginning{};
  Require(SetFilePointerEx(file.get(), beginning, nullptr, FILE_BEGIN),
          "Cannot rewind legacy file");
  std::string contents;
  contents.reserve(static_cast<size_t>(size.QuadPart));
  std::array<char, 4096> buffer{};
  while (contents.size() < static_cast<size_t>(size.QuadPart)) {
    const DWORD requested = static_cast<DWORD>(std::min(
        buffer.size(), static_cast<size_t>(size.QuadPart) - contents.size()));
    DWORD read = 0;
    Require(ReadFile(file.get(), buffer.data(), requested, &read, nullptr) &&
                read > 0,
            "Cannot read legacy file");
    contents.append(buffer.data(), read);
  }
  char extra = 0;
  DWORD extra_read = 0;
  LARGE_INTEGER final_size{};
  Require(ReadFile(file.get(), &extra, 1, &extra_read, nullptr) &&
              extra_read == 0 && GetFileSizeEx(file.get(), &final_size) &&
              final_size.QuadPart == size.QuadPart,
          "Legacy file changed during read");
  return contents;
#else
  const auto parent = path.parent_path().empty()
                          ? std::filesystem::path(".")
                          : path.parent_path();
  const auto filename = path.filename();
  Require(!filename.empty() && filename != "." && filename != "..",
          "Invalid legacy file name");
  const int directory_fd = open(parent.c_str(),
                                O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  Require(directory_fd >= 0, "Cannot open legacy parent directory");
  FileDescriptor directory{directory_fd};
  struct stat directory_info {};
  Require(fstat(directory_fd, &directory_info) == 0 &&
              S_ISDIR(directory_info.st_mode) &&
              directory_info.st_uid == getuid() &&
              (directory_info.st_mode & 0077) == 0,
          "legacy parent must be a private directory");

  const int file_fd = openat(directory_fd, filename.c_str(),
                             O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
  Require(file_fd >= 0, "Cannot open legacy file");
  FileDescriptor file{file_fd};
  struct stat before {};
  Require(fstat(file_fd, &before) == 0 && S_ISREG(before.st_mode) &&
              before.st_nlink == 1 && before.st_uid == getuid() &&
              before.st_size >= 0 &&
              static_cast<uint64_t>(before.st_size) <= kMaxPrivateFileSize,
          "Legacy file has invalid owner, type, or size");
  Require(fchmod(file_fd, 0600) == 0,
          "Cannot restrict legacy file permissions");

  std::string contents;
  contents.reserve(static_cast<size_t>(before.st_size));
  std::array<char, 4096> buffer{};
  while (contents.size() <= kMaxPrivateFileSize) {
    const size_t requested = std::min(buffer.size(),
                                      kMaxPrivateFileSize + 1 - contents.size());
    const ssize_t read = ::read(file_fd, buffer.data(), requested);
    if (read < 0 && errno == EINTR) continue;
    Require(read >= 0, "Cannot read legacy file");
    if (read == 0) break;
    contents.append(buffer.data(), static_cast<size_t>(read));
    Require(contents.size() <= kMaxPrivateFileSize, "legacy file too large");
  }
  struct stat after {};
  Require(fstat(file_fd, &after) == 0 && after.st_dev == before.st_dev &&
              after.st_ino == before.st_ino && after.st_size == before.st_size &&
              contents.size() == static_cast<size_t>(before.st_size),
          "Legacy file changed during read");
  return contents;
#endif
}

void EnsureDirectory(const std::filesystem::path& directory, bool protect_existing) {
  const auto parent = directory.parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent);
  }
#ifdef _WIN32
  CreatePrivateDirectory(directory, protect_existing);
#else
  std::filesystem::create_directories(directory);
  struct stat status{};
  Require(lstat(directory.c_str(), &status) == 0 && S_ISDIR(status.st_mode) &&
              status.st_uid == getuid(), "Invalid private directory owner or type");
  Require(chmod(directory.c_str(), 0700) == 0, "Cannot protect private directory");
#endif
}
}  // namespace crossdesk::private_file

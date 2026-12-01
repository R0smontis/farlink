#include "gui/features/file_transfer/shell_drag_commit.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace crossdesk::shell_drag {
namespace {

namespace fs = std::filesystem;

uint64_t MixIdentity(uint64_t first, uint64_t second) {
  first ^= second + 0x9e3779b97f4a7c15ULL + (first << 6) + (first >> 2);
  return first ? first : 1;
}

fs::path NamePathUtf8(const std::string& text) {
#if defined(__cpp_char8_t)
  return fs::path(std::u8string(text.begin(), text.end()));
#else
  return fs::u8path(text);
#endif
}

int64_t NextSerial() {
  static std::atomic<int64_t> serial{0};
  return ++serial;
}

int64_t StampMilliseconds() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::system_clock::now().time_since_epoch()).count();
}

fs::path UniqueName(const fs::path& name, std::size_t attempt,
                    int64_t stamp) {
  if (attempt == 0) return name.filename();
  fs::path candidate = name.stem();
  candidate += "_" + std::to_string(stamp);
  if (attempt > 1) candidate += "_" + std::to_string(attempt);
  candidate += name.extension();
  return candidate;
}

bool IsRealDirectory(const fs::path& path) {
  std::error_code error;
  const auto status = fs::symlink_status(path, error);
  return !error && fs::is_directory(status);
}

fs::path DefaultTrashRoot() {
#if defined(_WIN32)
  if (const wchar_t* local = _wgetenv(L"LOCALAPPDATA"); local && *local) {
    return fs::path(local) / L"Farlink" / L"Trash";
  }
#else
  if (const char* home = std::getenv("HOME"); home && *home) {
#if defined(__APPLE__)
    return NamePathUtf8(home) / ".Trash";
#else
    return NamePathUtf8(home) / ".local" / "share" / "Trash" / "files";
#endif
  }
#endif
  return {};
}

// Creates a private staging directory on the source volume. The directory is
// only ever removed when empty; a claim is preserved if it cannot be restored
// after a fingerprint mismatch or a failed trash move.
bool CreateClaimDirectory(const fs::path& source, fs::path* directory) {
  fs::path parent = source.parent_path();
  if (parent.empty()) {
    std::error_code error;
    parent = fs::current_path(error);
    if (error) return false;
  }
  const auto token = std::to_string(StampMilliseconds()) + "-" +
                     std::to_string(NextSerial());
  for (std::size_t attempt = 0; attempt < 100; ++attempt) {
    auto candidate =
        parent / (".farlink-claim-" + token + "-" + std::to_string(attempt));
    std::error_code error;
    if (fs::create_directory(candidate, error) && !error) {
      *directory = std::move(candidate);
      return true;
    }
  }
  return false;
}

// Restores a claimed object to its original path without ever overwriting a
// file that appeared there. A hard link is atomic and exclusive; a copy is the
// fallback for filesystems without links.
bool RestoreClaim(const fs::path& claim, const fs::path& source) {
  std::error_code error;
  fs::create_hard_link(claim, source, error);
  if (!error) {
    fs::remove(claim, error);
    return true;
  }
  if (error == std::errc::file_exists) return false;
  error.clear();
  fs::copy_file(claim, source, fs::copy_options::none, error);
  if (!error) {
    fs::remove(claim, error);
    return true;
  }
  return false;
}

bool PublishClaimExclusive(const fs::path& claim, const fs::path& directory,
                           const fs::path& name,
                           std::vector<fs::path>* outputs,
                           std::string* error) {
  const auto stamp = StampMilliseconds();
  for (std::size_t attempt = 0; attempt < 1000; ++attempt) {
    const auto target = directory / UniqueName(name, attempt, stamp);
    std::error_code code;
    fs::create_hard_link(claim, target, code);
    if (!code) {
      fs::remove(claim, code);
      if (outputs) outputs->push_back(target);
      return true;
    }
    if (code == std::errc::file_exists) continue;
    code.clear();
    fs::copy_file(claim, target, fs::copy_options::none, code);
    if (!code) {
      fs::remove(claim, code);
      if (outputs) outputs->push_back(target);
      return true;
    }
    if (code == std::errc::file_exists) continue;
    if (error) *error = code.message();
    return false;
  }
  if (error) *error = "name_conflict";
  return false;
}

bool MoveClaimToTrash(const fs::path& claim, const fs::path& original,
                      const fs::path& trash_root) {
  fs::path root = trash_root;
  if (root.empty()) root = DefaultTrashRoot();
  bool fallback = false;
  if (root.empty()) {
    root = original.parent_path() / ".farlink-trash";
    fallback = true;
  }
  std::error_code error;
  fs::create_directories(root, error);
  if (error || !IsRealDirectory(root)) {
    if (!fallback) {
      root = original.parent_path() / ".farlink-trash";
      error.clear();
      fs::create_directories(root, error);
      if (error || !IsRealDirectory(root)) return false;
    } else {
      return false;
    }
  }
  std::string publish_error;
  if (!PublishClaimExclusive(claim, root, original.filename(), nullptr,
                             &publish_error)) {
    return false;
  }
  return true;
}

}  // namespace

bool CaptureFingerprint(const fs::path& path, FileFingerprint* fingerprint) {
  if (!fingerprint) return false;
  *fingerprint = FileFingerprint{};
  std::error_code error;
  const auto status = fs::symlink_status(path, error);
  if (error || !fs::is_regular_file(status)) return false;
  const auto size = fs::file_size(path, error);
  if (error) return false;
  const auto modified = fs::last_write_time(path, error);
  if (error) return false;

  uint64_t identity = 0;
#if defined(_WIN32)
  HANDLE handle = CreateFileW(
      path.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return false;
  BY_HANDLE_FILE_INFORMATION info{};
  const bool ok = GetFileInformationByHandle(handle, &info) != 0;
  CloseHandle(handle);
  if (!ok) return false;
  const uint64_t index =
      (static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
  identity = MixIdentity(info.dwVolumeSerialNumber, index);
#else
  struct stat info {};
  if (::lstat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode))
    return false;
  identity = MixIdentity(static_cast<uint64_t>(info.st_dev),
                         static_cast<uint64_t>(info.st_ino));
#endif

  fingerprint->size = size;
  fingerprint->modified_ticks =
      static_cast<int64_t>(modified.time_since_epoch().count());
  fingerprint->identity = identity;
  fingerprint->valid = true;
  return true;
}

bool FingerprintMatches(const fs::path& path,
                        const FileFingerprint& fingerprint) {
  if (!fingerprint.valid) return false;
  FileFingerprint current;
  return CaptureFingerprint(path, &current) && current == fingerprint;
}

SourceCommit CommitSource(const fs::path& path,
                          const FileFingerprint& fingerprint,
                          const fs::path& trash_root) {
  if (!fingerprint.valid) return SourceCommit::kRetainedUnsupported;
  // Re-read metadata at commit time. A replacement path, a truncated file or
  // any concurrent edit leaves the original untouched.
  if (!FingerprintMatches(path, fingerprint))
    return SourceCommit::kRetainedChanged;
  std::error_code error;
  const auto status = fs::symlink_status(path, error);
  if (error || !fs::is_regular_file(status))
    return SourceCommit::kRetainedUnsupported;

  fs::path claim_directory;
  if (!CreateClaimDirectory(path, &claim_directory))
    return SourceCommit::kRetainedTrashFailed;
  const auto claim = claim_directory / "claimed";
  // Move first, then verify the claimed object. The claim directory is private
  // and empty, so this rename cannot overwrite another claimed file.
  fs::rename(path, claim, error);
  if (error) {
    fs::remove(claim_directory, error);
    return SourceCommit::kRetainedChanged;
  }
  FileFingerprint claimed;
  const bool matches = CaptureFingerprint(claim, &claimed) &&
                       claimed == fingerprint;
  if (!matches) {
    // The path changed between the snapshot and the claim. Put that object
    // back only if the original path is still free; otherwise preserve the
    // claimed copy and leave the newer file in place.
    RestoreClaim(claim, path);
    fs::remove(claim_directory, error);
    return SourceCommit::kRetainedChanged;
  }
  // A final fingerprint check immediately before publishing closes the window
  // where an already-open writer modified the claimed inode.
  if (!FingerprintMatches(claim, fingerprint)) {
    RestoreClaim(claim, path);
    fs::remove(claim_directory, error);
    return SourceCommit::kRetainedChanged;
  }
  if (!MoveClaimToTrash(claim, path, trash_root)) {
    if (!RestoreClaim(claim, path))
      return SourceCommit::kRetainedTrashFailed;
    fs::remove(claim_directory, error);
    return SourceCommit::kRetainedTrashFailed;
  }
  fs::remove(claim_directory, error);
  return SourceCommit::kRelinquished;
}

PlacementReport PlaceStagedFiles(const std::vector<StagedFile>& files,
                                 const fs::path& destination) {
  PlacementReport report;
  if (files.empty()) {
    report.error = "empty_selection";
    return report;
  }
  if (!destination.is_absolute() || !IsRealDirectory(destination)) {
    report.error = "destination_unavailable";
    return report;
  }
  report.outputs.reserve(files.size());
  for (const auto& file : files) {
    std::error_code status_error;
    const auto status = fs::symlink_status(file.path, status_error);
    if (status_error || !fs::is_regular_file(status)) {
      report.error = "staged_file_unavailable";
      return report;
    }
    fs::path name_path = file.name.empty() ? file.path.filename()
                                           : NamePathUtf8(file.name);
    const auto base_name = name_path.filename();
    if (base_name.empty() || base_name == "." || base_name == ".." ||
        name_path.has_parent_path() || name_path.has_root_path()) {
      report.error = "invalid_file_name";
      return report;
    }
    std::string error;
    if (!PublishClaimExclusive(file.path, destination, base_name,
                               &report.outputs, &error)) {
      report.error = error.empty() ? "destination_failed" : error;
      return report;
    }
    ++report.placed;
  }
  report.ok = true;
  return report;
}

}  // namespace crossdesk::shell_drag

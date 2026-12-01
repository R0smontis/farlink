#ifndef CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_COMMIT_H_
#define CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_COMMIT_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace crossdesk::shell_drag {

// Identity + size + mtime of one regular source file. The identity component is
// the filesystem file id (device+inode or volume+file index), so replacing a
// file at the same path is detected even when size and mtime are forged.
struct FileFingerprint {
  uint64_t size = 0;
  int64_t modified_ticks = 0;
  uint64_t identity = 0;
  bool valid = false;

  bool operator==(const FileFingerprint& other) const {
    return size == other.size && modified_ticks == other.modified_ticks &&
           identity == other.identity;
  }
};

// Fails for directories, symlinks and special files: a move may only ever
// relinquish an actual regular file the user selected.
bool CaptureFingerprint(const std::filesystem::path& path,
                        FileFingerprint* fingerprint);

bool FingerprintMatches(const std::filesystem::path& path,
                        const FileFingerprint& fingerprint);

enum class SourceCommit {
  kNotRequested,
  kRelinquished,
  kRetainedChanged,
  kRetainedUnsupported,
  kRetainedTrashFailed,
};

// Re-checks the fingerprint immediately before deleting. Only a regular file
// is ever removed, never a directory tree and never a symlink. trash_root is
// for tests; production passes an empty path to use the platform trash.
SourceCommit CommitSource(const std::filesystem::path& path,
                          const FileFingerprint& fingerprint,
                          const std::filesystem::path& trash_root = {});

struct StagedFile {
  std::filesystem::path path;
  // Base name to publish. When empty, path.filename() is used.
  std::string name;
};

struct PlacementReport {
  bool ok = false;
  std::size_t placed = 0;
  std::string error;
  std::vector<std::filesystem::path> outputs;
};

// Moves staged regular files into an existing real directory. A target name is
// never overwritten: conflicts get a timestamp suffix. Hard links are used
// when possible; a cross-device destination falls back to an exclusive copy.
PlacementReport PlaceStagedFiles(const std::vector<StagedFile>& files,
                                 const std::filesystem::path& destination);

}  // namespace crossdesk::shell_drag

#endif  // CROSSDESK_GUI_FEATURES_FILE_TRANSFER_SHELL_DRAG_COMMIT_H_

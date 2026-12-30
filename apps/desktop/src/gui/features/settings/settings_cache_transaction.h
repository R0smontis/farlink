#ifndef CROSSDESK_SETTINGS_CACHE_TRANSACTION_H_
#define CROSSDESK_SETTINGS_CACHE_TRANSACTION_H_

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace crossdesk::settings_detail {

// A missing generation permits migration from an older one. A present but
// unreadable generation must never be confused with a first launch.
inline bool ReadCacheIfPresent(const std::filesystem::path& path, void* data, std::size_t size) {
  const auto status = std::filesystem::symlink_status(path);
  if (status.type() == std::filesystem::file_type::not_found) return false;
  if (!std::filesystem::is_regular_file(status))
    throw std::runtime_error("Invalid credential cache file type");
  std::ifstream input(path, std::ios::binary);
  if (!input.read(static_cast<char*>(data), static_cast<std::streamsize>(size)))
    throw std::runtime_error("Cannot read existing credential cache");
  return true;
}

enum class CacheCommitResult {
  kCommitted,
  kWriteFailed,
  kPublishFailed,
  kRollbackFailed,
};

template <typename WriteFile, typename RemoveFile, typename Publish>
CacheCommitResult PersistAndPublish(const void *contents, std::size_t size,
                                    const void *previous_contents,
                                    std::size_t previous_size,
                                    bool had_previous, WriteFile &&write_file,
                                    RemoveFile &&remove_file,
                                    Publish &&publish) {
  if (write_file(contents, size)) {
    if (publish()) return CacheCommitResult::kCommitted;
    const bool restored = had_previous
                              ? write_file(previous_contents, previous_size)
                              : remove_file();
    return restored ? CacheCommitResult::kPublishFailed
                    : CacheCommitResult::kRollbackFailed;
  }

  const bool restored = had_previous
                            ? write_file(previous_contents, previous_size)
                            : remove_file();
  return restored ? CacheCommitResult::kWriteFailed
                  : CacheCommitResult::kRollbackFailed;
}

}  // namespace crossdesk::settings_detail

#endif  // CROSSDESK_SETTINGS_CACHE_TRANSACTION_H_

#ifndef CROSSDESK_SETTINGS_CACHE_TRANSACTION_H_
#define CROSSDESK_SETTINGS_CACHE_TRANSACTION_H_

#include <cstddef>

namespace crossdesk::settings_detail {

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

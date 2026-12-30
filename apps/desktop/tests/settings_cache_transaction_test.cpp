#include "gui/features/settings/settings_cache_transaction.h"

#include <chrono>
#include <iostream>
#include <string>

namespace {
using crossdesk::settings_detail::CacheCommitResult;
using crossdesk::settings_detail::PersistAndPublish;

bool Check(bool ok, const char *message) {
  if (!ok) std::cerr << message << '\n';
  return ok;
}

bool VerifyReadBeforeMigration() {
  using crossdesk::settings_detail::ReadCacheIfPresent;
  namespace fs = std::filesystem;
  const auto temp = fs::temp_directory_path() /
      ("farlink-cache-read-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  if (!fs::create_directory(temp)) return false;
  struct Cleanup {
    fs::path path;
    ~Cleanup() {
      std::error_code ec;
      fs::remove_all(path, ec);
    }
  } cleanup{temp};
  const auto cache = temp / "cache";
  char data[4]{};
  if (!Check(!ReadCacheIfPresent(cache, data, sizeof(data)),
             "Only a missing cache should permit migration")) return false;
  const auto rejects = [&] {
    try {
      ReadCacheIfPresent(cache, data, sizeof(data));
      return false;
    } catch (const std::runtime_error&) {
      return true;
    }
  };
  fs::create_directory(cache);
  if (!Check(rejects(), "An invalid cache path must not look like a new profile")) return false;
  fs::remove(cache);
  std::ofstream(cache, std::ios::binary) << "ab";
  if (!Check(rejects() && fs::file_size(cache) == 2, "Keep unreadable or incomplete cache data"))
    return false;
  std::ofstream(cache, std::ios::binary | std::ios::app) << "cd";
  return Check(ReadCacheIfPresent(cache, data, sizeof(data)) && std::string(data, 4) == "abcd",
               "Load the original cache after the write completes");
}

struct CacheFile {
  bool exists = false;
  std::string contents;
  bool fail_first_write_after_replace = false;
  int writes = 0;
  int removes = 0;

  bool Write(const void *data, std::size_t size) {
    contents.assign(static_cast<const char *>(data), size);
    exists = true;
    ++writes;
    if (fail_first_write_after_replace && writes == 1) return false;
    return true;
  }

  bool Remove() {
    ++removes;
    exists = false;
    contents.clear();
    return true;
  }
};

bool VerifyPublishFailureRestoresExistingCache() {
  CacheFile file{true, "old-cache"};
  const std::string replacement = "new-cache";
  const std::string previous = file.contents;
  int publish_calls = 0;
  const auto result = PersistAndPublish(
      replacement.data(), replacement.size(), previous.data(), previous.size(),
      true, [&](const void *data, std::size_t size) { return file.Write(data, size); },
      [&] { return file.Remove(); }, [&] { ++publish_calls; return false; });
  return Check(result == CacheCommitResult::kPublishFailed && file.exists &&
                   file.contents == previous && file.writes == 2 &&
                   file.removes == 0 && publish_calls == 1,
               "A publication failure must restore the previous cache bytes");
}

bool VerifyFailedWriteRestoresExistingCache() {
  CacheFile file{true, "old-cache"};
  file.fail_first_write_after_replace = true;
  const std::string replacement = "new-cache";
  const std::string previous = file.contents;
  int publish_calls = 0;
  const auto result = PersistAndPublish(
      replacement.data(), replacement.size(), previous.data(), previous.size(),
      true, [&](const void *data, std::size_t size) { return file.Write(data, size); },
      [&] { return file.Remove(); }, [&] { ++publish_calls; return true; });
  return Check(result == CacheCommitResult::kWriteFailed && file.exists &&
                   file.contents == previous && file.writes == 2 &&
                   publish_calls == 0,
               "A failed replacement must restore the previous cache bytes");
}

bool VerifyFirstSavePublicationFailureRemovesCache() {
  CacheFile file;
  const std::string replacement = "new-cache";
  const auto result = PersistAndPublish(
      replacement.data(), replacement.size(), nullptr, 0, false,
      [&](const void *data, std::size_t size) { return file.Write(data, size); },
      [&] { return file.Remove(); }, [] { return false; });
  return Check(result == CacheCommitResult::kPublishFailed && !file.exists &&
                   file.contents.empty() && file.removes == 1,
               "A failed first publication must remove the uncommitted cache");
}
}  // namespace

int main() {
  const bool ok = VerifyReadBeforeMigration() &&
                  VerifyPublishFailureRestoresExistingCache() &&
                  VerifyFailedWriteRestoresExistingCache() &&
                  VerifyFirstSavePublicationFailureRemovesCache();
  if (ok) std::cout << "settings_cache_transaction_test: all checks passed\n";
  return ok ? 0 : 1;
}

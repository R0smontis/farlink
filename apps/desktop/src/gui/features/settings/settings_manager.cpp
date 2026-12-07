#include "features/settings/settings_manager.h"
#include "features/settings/settings_cache_transaction.h"

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <stdexcept>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif
#if defined(__linux__) && !defined(__OHOS__)
#include <sys/stat.h>
#endif

#include "localization.h"
#include "network/lan/lan_identity.h"
#include "rd_log.h"
#include "runtime/gui_runtime.h"

namespace crossdesk {
namespace {

#if defined(__linux__) && !defined(__OHOS__)
constexpr const char *kCredentialCacheNames[] = {
    credential_cache::kCacheName,
    "secure_cache_v3.enc", "secure_cache_v2.enc", "secure_cache.enc"};

bool RestrictCachePermissions(const std::filesystem::path &path,
                              bool directory = false) {
  const int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK |
                    (directory ? O_DIRECTORY : 0);
  const int fd = open(path.c_str(), flags);
  if (fd < 0 && errno == ENOENT) return true;
  int error = fd < 0 ? errno : 0;
  if (fd >= 0) {
    struct stat info {};
    if (fstat(fd, &info) != 0) {
      error = errno;
    } else if (info.st_uid != geteuid() ||
               (directory ? !S_ISDIR(info.st_mode) : !S_ISREG(info.st_mode))) {
      error = EPERM;
    } else {
      const mode_t mode = directory ? 0700 : 0600;
      if ((info.st_mode & 07777) != mode && fchmod(fd, mode) != 0)
        error = errno;
    }
    close(fd);
  }
  if (error) {
    LOG_WARN("Cannot restrict credential cache permissions: {}",
             std::error_code(error, std::generic_category()).message());
  }
  return error == 0;
}

[[noreturn]] void CacheReadError(const std::filesystem::path &path, int error) {
  const std::system_error failure(
      error, std::generic_category(),
      "Cannot read credential cache; existing data was kept: " + path.string());
  LOG_ERROR("{}", failure.what());
  throw failure;
}

bool ReadCredentialCache(const std::filesystem::path &path, void *data,
                         size_t size) {
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0) {
    if (errno == ENOENT) return false;
    CacheReadError(path, errno);
  }
  struct stat info {};
  if (fstat(fd, &info) != 0) {
    const int error = errno;
    close(fd);
    CacheReadError(path, error);
  }
  if (!S_ISREG(info.st_mode)) {
    close(fd);
    CacheReadError(path, EINVAL);
  }
  size_t received = 0;
  while (received < size) {
    const auto count =
        read(fd, static_cast<char *>(data) + received, size - received);
    if (count < 0) {
      if (errno == EINTR) continue;
      const int error = errno;
      close(fd);
      CacheReadError(path, error);
    }
    if (count == 0) break;
    received += static_cast<size_t>(count);
  }
  close(fd);
  return received == size;
}

bool HasExistingCredentialCache(const std::filesystem::path &directory) {
  for (const char *name : kCredentialCacheNames) {
    const auto path = directory / name;
    struct stat info {};
    if (lstat(path.c_str(), &info) == 0) return true;
    if (errno != ENOENT) CacheReadError(path, errno);
  }
  return false;
}
#endif

template <size_t Size>
void CopyString(char (&destination)[Size], const char *source) {
  static_assert(Size > 0);
  std::memset(destination, 0, Size);
  if (source) {
    std::strncpy(destination, source, Size - 1);
  }
}

std::filesystem::path TemporaryPathFor(
    const std::filesystem::path &target) {
  const auto timestamp = std::chrono::steady_clock::now()
                             .time_since_epoch()
                             .count();
  const auto thread_id =
      std::hash<std::thread::id>{}(std::this_thread::get_id());
  std::filesystem::path temporary = target;
  temporary += ".tmp-" + std::to_string(timestamp) + "-" +
               std::to_string(thread_id);
  return temporary;
}

bool FlushFileToDisk(FILE *file) {
  if (!file || std::fflush(file) != 0) {
    return false;
  }
#if defined(_WIN32)
  return _commit(_fileno(file)) == 0;
#else
  return fsync(fileno(file)) == 0;
#endif
}

bool ReplaceFileAtomically(const std::filesystem::path &temporary,
                           const std::filesystem::path &target) {
#if defined(_WIN32)
  return MoveFileExW(temporary.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
  if (::rename(temporary.c_str(), target.c_str()) != 0) {
    return false;
  }

  const std::filesystem::path parent = target.parent_path().empty()
                                           ? std::filesystem::path(".")
                                           : target.parent_path();
  int directory_flags = O_RDONLY;
#if defined(O_DIRECTORY)
  directory_flags |= O_DIRECTORY;
#endif
  const int directory = open(parent.c_str(), directory_flags);
  if (directory >= 0) {
    const bool synced = fsync(directory) == 0;
    close(directory);
    return synced;
  }
  return false;
#endif
}
bool RemoveFileDurably(const std::filesystem::path &target) {
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(target, ec);
  if (ec == std::errc::no_such_file_or_directory) return true;
  if (ec) return false;
  if (status.type() == std::filesystem::file_type::not_found) return true;
  if (!std::filesystem::is_regular_file(status) &&
      !std::filesystem::is_symlink(status)) {
    return false;
  }
  if (!std::filesystem::remove(target, ec) || ec) return !ec;
#if !defined(_WIN32)
  const std::filesystem::path parent = target.parent_path().empty()
                                           ? std::filesystem::path(".")
                                           : target.parent_path();
  int directory_flags = O_RDONLY;
#if defined(O_DIRECTORY)
  directory_flags |= O_DIRECTORY;
#endif
  const int directory = open(parent.c_str(), directory_flags);
  if (directory < 0) return false;
  const bool synced = fsync(directory) == 0;
  close(directory);
  return synced;
#else
  return true;
#endif
}

bool WriteFileAtomically(const std::filesystem::path &target,
                         const void *data, size_t size) {
  std::error_code ec;
  const std::filesystem::path parent = target.parent_path();
  if (!parent.empty()) {
    std::filesystem::create_directories(parent, ec);
    if (ec) {
      return false;
    }
#if defined(__linux__) && !defined(__OHOS__)
    if (!RestrictCachePermissions(parent, true)) return false;
#endif
  }

#if defined(__linux__) && !defined(__OHOS__)
  // Never adopt another user's file or replace a link while saving credentials.
  struct stat previous {};
  if (lstat(target.c_str(), &previous) == 0) {
    if (!S_ISREG(previous.st_mode) || previous.st_uid != geteuid()) return false;
  } else if (errno != ENOENT) {
    return false;
  }
#endif

  const std::filesystem::path temporary = TemporaryPathFor(target);
#if defined(_WIN32)
  FILE *file = _wfopen(temporary.c_str(), L"wb");
#elif defined(__linux__) && !defined(__OHOS__)
  // Set permissions before writing any secret, including under umask(0000).
  // Exclusive creation also prevents following/reusing a pre-existing temp file.
  const int fd = open(temporary.c_str(),
                      O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) return false;
  if (fchmod(fd, 0600) != 0) {
    close(fd);
    std::filesystem::remove(temporary, ec);
    return false;
  }
  FILE *file = fdopen(fd, "wb");
  if (!file) {
    close(fd);
    std::filesystem::remove(temporary, ec);
    return false;
  }
#else
  FILE *file = std::fopen(temporary.c_str(), "wb");
#endif
  if (!file) {
    return false;
  }

  const bool written = std::fwrite(data, 1, size, file) == size;
  const bool flushed = written && FlushFileToDisk(file);
  const bool closed = std::fclose(file) == 0;
  if (!written || !flushed || !closed ||
      !ReplaceFileAtomically(temporary, target)) {
    std::filesystem::remove(temporary, ec);
    return false;
  }
  return true;
}

} // namespace

SettingsManager::SettingsManager(GuiRuntime &owner) : owner_(owner) {}

bool SettingsManager::ApplyHostIdentity(const std::string& identity, bool self_hosted) {
  if (!credential_cache::ValidIdentity(identity)) return false;
  std::lock_guard lock(cache_mutex_);
  const CacheV4 previous_cache = cache_;
  char previous_client_id[sizeof(owner_.client_id_)];
  char previous_client_id_with_password[
      sizeof(owner_.client_id_with_password_)];
  char previous_self_hosted_id[sizeof(owner_.self_hosted_id_)];
  std::memcpy(previous_client_id, owner_.client_id_, sizeof(previous_client_id));
  std::memcpy(previous_client_id_with_password,
              owner_.client_id_with_password_,
              sizeof(previous_client_id_with_password));
  std::memcpy(previous_self_hosted_id, owner_.self_hosted_id_,
              sizeof(previous_self_hosted_id));
  ActivateIdentity(identity.c_str(), self_hosted);
  if (SaveLocked() == 0) return true;
  cache_ = previous_cache;
  std::memcpy(owner_.client_id_, previous_client_id, sizeof(previous_client_id));
  std::memcpy(owner_.client_id_with_password_, previous_client_id_with_password,
              sizeof(previous_client_id_with_password));
  std::memcpy(owner_.self_hosted_id_, previous_self_hosted_id,
              sizeof(previous_self_hosted_id));
  return false;
}

int SettingsManager::Save() {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  return SaveLocked();
}

int SettingsManager::SaveLocked() {
  // Mutators stage cache_ before saving; snapshot the committed file first so
  // a failed shared-identity publish can restore the durable value.
  const CacheV4 pending_cache = cache_;
  CacheV4 previous_cache{};
  bool had_previous_cache = false;
  try {
    had_previous_cache = ReadV4Locked();
    if (had_previous_cache) {
      // ReadV4Locked normalizes terminators after checksum validation.
      previous_cache = cache_;
      credential_cache::Seal(previous_cache);
    }
  } catch (const std::exception &error) {
    cache_ = pending_cache;
    LOG_ERROR("Cannot snapshot the previous credential cache: {}", error.what());
    return -1;
  }

  cache_ = pending_cache;
  CopyString(cache_.client_id_with_password, owner_.client_id_with_password_);
  CopyString(cache_.self_hosted_id, owner_.self_hosted_id_);
  std::memcpy(cache_.key, owner_.aes128_key_, sizeof(cache_.key));
  std::memcpy(cache_.iv, owner_.aes128_iv_, sizeof(cache_.iv));
  credential_cache::Seal(cache_);

  const auto target = std::filesystem::path(owner_.cache_path_) /
                      credential_cache::kCacheName;
  const auto result = settings_detail::PersistAndPublish(
      &cache_, sizeof(cache_),
      had_previous_cache ? &previous_cache : nullptr,
      had_previous_cache ? sizeof(previous_cache) : 0,
      had_previous_cache,
      [&](const void *data, size_t size) {
        return WriteFileAtomically(target, data, size);
      },
      [&] { return RemoveFileDurably(target); },
      [&] { return owner_.PublishSharedIdentity(); });
  if (result == settings_detail::CacheCommitResult::kCommitted) return 0;
  if (result == settings_detail::CacheCommitResult::kRollbackFailed) {
    LOG_ERROR("Could not roll back credential cache after save failure");
  }
  return -1;
}

bool SettingsManager::ReadV4Locked() {
  const auto path = std::filesystem::path(owner_.cache_path_) / credential_cache::kCacheName;
  CacheV4 loaded{};
#if defined(__linux__) && !defined(__OHOS__)
  const bool read = ReadCredentialCache(path, &loaded, sizeof(loaded));
#else
  std::ifstream cache_file(path, std::ios::binary);
  if (!cache_file && !std::filesystem::exists(path)) return false;
  const bool read = static_cast<bool>(cache_file.read(reinterpret_cast<char*>(&loaded), sizeof(loaded)));
#endif
  if (!read) {
    if (!std::filesystem::exists(path)) return false;
    throw std::runtime_error("Cannot read the current credential cache");
  }
  // Do not fall back to an older password after a damaged current cache.
  if (!credential_cache::Valid(loaded))
    throw std::runtime_error("Invalid current credential cache");
  loaded.client_id_with_password[sizeof(loaded.client_id_with_password) - 1] = '\0';
  loaded.self_hosted_id[sizeof(loaded.self_hosted_id) - 1] = '\0';
  loaded.pending_identity[sizeof(loaded.pending_identity) - 1] = '\0';
  loaded.pending_server_host[sizeof(loaded.pending_server_host) - 1] = '\0';
  loaded.pending_request_id[sizeof(loaded.pending_request_id) - 1] = '\0';
  cache_ = loaded;
  return true;
}

bool SettingsManager::ReadV3Locked() {
  CacheV3 loaded{};
#if defined(__linux__) && !defined(__OHOS__)
  if (!ReadCredentialCache(owner_.cache_path_ + "/secure_cache_v3.enc",
                           &loaded, sizeof(loaded))) {
    return false;
  }
#else
  std::ifstream cache_file(owner_.cache_path_ + "/secure_cache_v3.enc",
                           std::ios::binary);
  if (!cache_file) {
    return false;
  }

  cache_file.read(reinterpret_cast<char *>(&loaded), sizeof(loaded));
  if (cache_file.gcount() != static_cast<std::streamsize>(sizeof(loaded))) {
    LOG_WARN("Ignore invalid v3 credential cache");
    return false;
  }
#endif
  if (!credential_cache::Valid(loaded)) {
    LOG_WARN("Ignore invalid v3 credential cache");
    return false;
  }

  cache_ = credential_cache::Upgrade(loaded);
  return true;
}

bool SettingsManager::ReadV2Locked() {
  CacheV2 loaded{};
#if defined(__linux__) && !defined(__OHOS__)
  if (!ReadCredentialCache(owner_.cache_path_ + "/secure_cache_v2.enc",
                           &loaded, sizeof(loaded))) {
    return false;
  }
#else
  std::ifstream cache_v2_file(owner_.cache_path_ + "/secure_cache_v2.enc",
                              std::ios::binary);
  if (!cache_v2_file) {
    return false;
  }
  cache_v2_file.read(reinterpret_cast<char*>(&loaded), sizeof(loaded));
  if (cache_v2_file.gcount() != static_cast<std::streamsize>(sizeof(loaded))) {
    return false;
  }
#endif
  cache_ = credential_cache::Upgrade(loaded);
  return true;
}

std::string SettingsManager::ActiveIdentity() const {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  return owner_.config_center_->IsSelfHosted()
             ? owner_.self_hosted_id_
             : owner_.client_id_with_password_;
}

std::optional<std::string> SettingsManager::ChangedActivePassword(std::string_view displayed) const {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  const auto password = credential_cache::PasswordPart(owner_.config_center_->IsSelfHosted()
      ? owner_.self_hosted_id_ : owner_.client_id_with_password_);
  if (password == displayed) return std::nullopt;
  return std::string(password);
}

int SettingsManager::Load() {
  std::unique_lock<std::mutex> lock(cache_mutex_);

#if defined(__linux__) && !defined(__OHOS__)
  // Migrate all generations in place, even when only v3 is used. A chmod
  // failure must not turn a readable identity into a missing/invalid cache.
  RestrictCachePermissions(owner_.cache_path_, true);
  for (const char *name : kCredentialCacheNames)
    RestrictCachePermissions(std::filesystem::path(owner_.cache_path_) / name);
#endif

  const bool loaded_v4 = ReadV4Locked();
  if (loaded_v4 || ReadV3Locked() || ReadV2Locked()) {
    CopyString(owner_.client_id_with_password_, cache_.client_id_with_password);
    CopyString(owner_.self_hosted_id_, cache_.self_hosted_id);
    std::memcpy(owner_.aes128_key_, cache_.key, sizeof(cache_.key));
    std::memcpy(owner_.aes128_iv_, cache_.iv, sizeof(cache_.iv));
    if (!loaded_v4 && SaveLocked() != 0)
      LOG_WARN("Could not migrate credential cache");
  } else {
    CacheV1 legacy{};
#if defined(__linux__) && !defined(__OHOS__)
    const bool loaded_v1 = ReadCredentialCache(
        owner_.cache_path_ + "/secure_cache.enc", &legacy, sizeof(legacy));
    if (!loaded_v1) {
      // Permission/I/O errors throw above. Invalid existing files also must
      // never trigger first-run identity generation or thumbnail deletion.
      if (HasExistingCredentialCache(owner_.cache_path_))
        CacheReadError(owner_.cache_path_, EINVAL);
#else
    std::ifstream cache_v1_file(owner_.cache_path_ + "/secure_cache.enc",
                                std::ios::binary);
    if (!cache_v1_file) {
#endif
      lock.unlock();

      std::memset(owner_.aes128_key_, 0, sizeof(owner_.aes128_key_));
      std::memset(owner_.aes128_iv_, 0, sizeof(owner_.aes128_iv_));
      std::memset(owner_.self_hosted_id_, 0, sizeof(owner_.self_hosted_id_));

      owner_.thumbnail_ =
          std::make_shared<Thumbnail>(owner_.cache_path_ + "/thumbnails/");
      owner_.thumbnail_->GetKeyAndIv(owner_.aes128_key_, owner_.aes128_iv_);
      owner_.thumbnail_->DeleteAllFilesInDirectory();

      Save();
      return -1;
    }

#if !defined(__linux__) || defined(__OHOS__)
    if (!cache_v1_file.read(reinterpret_cast<char*>(&legacy), sizeof(legacy)))
      throw std::runtime_error("Invalid legacy credential cache");
#endif
    legacy.client_id_with_password[sizeof(legacy.client_id_with_password) - 1] = '\0';
    CopyString(owner_.client_id_with_password_, legacy.client_id_with_password);
    std::memset(owner_.self_hosted_id_, 0, sizeof(owner_.self_hosted_id_));
    std::memcpy(owner_.aes128_key_, legacy.key, sizeof(legacy.key));
    std::memcpy(owner_.aes128_iv_, legacy.iv, sizeof(legacy.iv));
    if (SaveLocked() != 0) LOG_WARN("Could not migrate credential cache");
  }

  lock.unlock();

  ActivateCachedPublicIdentity();

  owner_.thumbnail_ =
      std::make_shared<Thumbnail>(owner_.cache_path_ + "/thumbnails/",
                                  owner_.aes128_key_, owner_.aes128_iv_);

  owner_.language_button_value_ = static_cast<int>(owner_.config_center_->GetLanguage());
  owner_.video_encode_format_button_value_ =
      static_cast<int>(owner_.config_center_->GetVideoEncodeFormat());
  owner_.enable_self_hosted_ = owner_.config_center_->IsSelfHosted();
  owner_.enable_autostart_ = owner_.config_center_->IsEnableAutostart();
  owner_.enable_daemon_ = owner_.config_center_->IsEnableDaemon();
#if _WIN32 && CROSSDESK_PORTABLE
  owner_.portable_service_prompt_suppressed_ =
      owner_.config_center_->IsPortableServicePromptSuppressed();
  owner_.portable_service_do_not_remind_ =
      owner_.portable_service_prompt_suppressed_;
#endif

  const std::string saved_path =
      owner_.config_center_->GetFileTransferSavePath();
  CopyString(owner_.file_transfer_save_path_buf_, saved_path.c_str());
  owner_.file_transfer_save_path_last_ = saved_path;

  owner_.language_button_value_last_ = owner_.language_button_value_;
  owner_.video_encode_format_button_value_last_ =
      owner_.video_encode_format_button_value_;
  owner_.enable_self_hosted_last_ = owner_.enable_self_hosted_;
  owner_.enable_autostart_last_ = owner_.enable_autostart_;

  LOG_INFO("Load settings from cache file");
  return 0;
}

bool SettingsManager::LoadCachedSelfHostedIdentity() {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  if (cache_.self_hosted_id[0] == '\0') {
    std::memset(owner_.self_hosted_id_, 0, sizeof(owner_.self_hosted_id_));
    std::memset(owner_.client_id_, 0, sizeof(owner_.client_id_));
    return false;
  }

  CopyString(owner_.self_hosted_id_, cache_.self_hosted_id);
  const char *at_pos = std::strchr(owner_.self_hosted_id_, '@');
  if (at_pos == nullptr) {
    CopyString(owner_.client_id_, owner_.self_hosted_id_);
  } else {
    const std::string id(owner_.self_hosted_id_,
                         at_pos - owner_.self_hosted_id_);
    CopyString(owner_.client_id_, id.c_str());
  }
  return true;
}

bool SettingsManager::ActivateCachedPublicIdentity() {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  if (owner_.client_id_with_password_[0] == '\0') {
    std::memset(owner_.client_id_, 0, sizeof(owner_.client_id_));
    return false;
  }

  const char *at_pos = std::strchr(owner_.client_id_with_password_, '@');
  if (at_pos == nullptr) {
    CopyString(owner_.client_id_, owner_.client_id_with_password_);
  } else {
    const std::string id(owner_.client_id_with_password_,
                         at_pos - owner_.client_id_with_password_);
    CopyString(owner_.client_id_, id.c_str());
  }
  return owner_.client_id_[0] != '\0';
}

void SettingsManager::ActivateIdentity(const char *identity,
                                       bool self_hosted) {
  if (!identity) {
    return;
  }

  if (self_hosted) {
    CopyString(owner_.self_hosted_id_, identity);
  } else {
    CopyString(owner_.client_id_with_password_, identity);
  }

  const char *at_pos = std::strchr(identity, '@');
  if (at_pos == nullptr) {
    CopyString(owner_.client_id_, identity);
    return;
  }

  const std::string id(identity, at_pos - identity);
  CopyString(owner_.client_id_, id.c_str());
}

bool SettingsManager::StagePendingPasswordChange(
    const std::string &identity, bool self_hosted,
    const std::string &server_host, int server_port,
    const std::string &request_id) {
  if (!credential_cache::ValidIdentity(identity) || server_host.empty() ||
      server_host.size() >= sizeof(cache_.pending_server_host) ||
      server_port <= 0 || request_id.empty() ||
      request_id.size() >= sizeof(cache_.pending_request_id)) {
    return false;
  }

  std::lock_guard<std::mutex> lock(cache_mutex_);
  if (cache_.pending_identity[0] != '\0' &&
      (cache_.pending_self_hosted != self_hosted ||
       cache_.pending_server_port != server_port ||
       server_host != cache_.pending_server_host ||
       request_id != cache_.pending_request_id)) {
    LOG_WARN("Refuse to overwrite an unresolved password change");
    return false;
  }
  const CacheV4 previous = cache_;
  CopyString(cache_.pending_identity, identity.c_str());
  CopyString(cache_.pending_server_host, server_host.c_str());
  cache_.pending_server_port = server_port;
  cache_.pending_self_hosted = self_hosted;
  CopyString(cache_.pending_request_id, request_id.c_str());
  if (SaveLocked() != 0) {
    cache_ = previous;
    return false;
  }
  return true;
}

std::string SettingsManager::PendingPasswordChangeIdentity(
    bool self_hosted, const std::string &server_host, int server_port,
    std::string* request_id) const {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  if (request_id) request_id->clear();
  if (cache_.pending_identity[0] == '\0' ||
      cache_.pending_self_hosted != self_hosted ||
      cache_.pending_server_port != server_port ||
      server_host != cache_.pending_server_host) {
    return {};
  }
  if (request_id) *request_id = cache_.pending_request_id;
  return cache_.pending_identity;
}

bool SettingsManager::PromotePendingPasswordChange() {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  if (cache_.pending_identity[0] == '\0') {
    return true;
  }

  const CacheV4 previous = cache_;
  char previous_client_id[sizeof(owner_.client_id_)];
  char previous_client_id_with_password[
      sizeof(owner_.client_id_with_password_)];
  char previous_self_hosted_id[sizeof(owner_.self_hosted_id_)];
  std::memcpy(previous_client_id, owner_.client_id_, sizeof(previous_client_id));
  std::memcpy(previous_client_id_with_password,
              owner_.client_id_with_password_,
              sizeof(previous_client_id_with_password));
  std::memcpy(previous_self_hosted_id, owner_.self_hosted_id_,
              sizeof(previous_self_hosted_id));
  const std::string identity = cache_.pending_identity;
  const bool self_hosted = cache_.pending_self_hosted;
  ActivateIdentity(identity.c_str(), self_hosted);
  std::memset(cache_.pending_identity, 0, sizeof(cache_.pending_identity));
  std::memset(cache_.pending_server_host, 0, sizeof(cache_.pending_server_host));
  cache_.pending_server_port = 0;
  cache_.pending_self_hosted = false;
  std::memset(cache_.pending_request_id, 0, sizeof(cache_.pending_request_id));
  if (SaveLocked() != 0) {
    // The already-durable pending credential remains the recovery source on
    // disk. Keep it in memory as well so a reconnect in this process retries
    // the credential that the server has accepted.
    cache_ = previous;
    std::memcpy(owner_.client_id_, previous_client_id, sizeof(previous_client_id));
    std::memcpy(owner_.client_id_with_password_, previous_client_id_with_password,
                sizeof(previous_client_id_with_password));
    std::memcpy(owner_.self_hosted_id_, previous_self_hosted_id,
                sizeof(previous_self_hosted_id));
    return false;
  }
  return true;
}

bool SettingsManager::ClearPendingPasswordChange() {
  std::lock_guard<std::mutex> lock(cache_mutex_);
  if (cache_.pending_identity[0] == '\0') {
    return true;
  }

  const CacheV4 previous = cache_;
  std::memset(cache_.pending_identity, 0, sizeof(cache_.pending_identity));
  std::memset(cache_.pending_server_host, 0, sizeof(cache_.pending_server_host));
  cache_.pending_server_port = 0;
  cache_.pending_self_hosted = false;
  std::memset(cache_.pending_request_id, 0, sizeof(cache_.pending_request_id));
  if (SaveLocked() != 0) {
    cache_ = previous;
    return false;
  }
  return true;
}


std::string SettingsManager::RecentConnectionDisplayName(
    const Thumbnail::RecentConnection &connection) const {
  auto alias = owner_.config_center_->GetRecentConnectionAlias(connection.remote_id);
  if (!alias.empty()) return alias;
  if (!connection.remote_host_name.empty() &&
      connection.remote_host_name != "unknown") {
    return connection.remote_host_name;
  }
  if (!connection.lan.device_id.empty())
    return lan::FormatEndpoint(connection.lan.address, connection.lan.port);
  return connection.remote_id;
}

} // namespace crossdesk

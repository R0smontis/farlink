#ifndef FARLINK_PREFERENCE_FILES_H_
#define FARLINK_PREFERENCE_FILES_H_

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <openssl/sha.h>
#include <string>
#include <string_view>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace crossdesk::portable_preferences {
inline constexpr std::string_view kDeviceSelectorPrefix = "pref-v1:";

inline bool ValidDeviceSelector(std::string_view key) {
  return key.size() == kDeviceSelectorPrefix.size() + SHA256_DIGEST_LENGTH * 2 &&
         key.substr(0, kDeviceSelectorPrefix.size()) == kDeviceSelectorPrefix &&
         std::all_of(key.begin() + kDeviceSelectorPrefix.size(), key.end(),
                     [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

inline std::string DeviceSelector(std::string_view key) {
  if (key.empty() || ValidDeviceSelector(key)) return std::string(key);
  // Selectors let profiles match the same device without transferring the raw
  // routing key. They are pseudonyms, not identity credentials or secrets.
  unsigned char digest[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const unsigned char*>(key.data()), key.size(), digest);
  std::string selector(kDeviceSelectorPrefix);
  selector.reserve(kDeviceSelectorPrefix.size() + sizeof(digest) * 2);
  constexpr char hex[] = "0123456789abcdef";
  for (const auto byte : digest) {
    selector += hex[byte >> 4];
    selector += hex[byte & 15];
  }
  return selector;
}

inline bool WritePreferencesAtomically(const std::filesystem::path& target,
                                       std::string_view contents) {
  static std::atomic<unsigned long> sequence{0};
  auto temporary = target;
  temporary += ".tmp-" +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
      "-" + std::to_string(sequence++);
#ifdef _WIN32
  const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                                  CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  DWORD written = 0;
  const bool saved = contents.size() <= MAXDWORD &&
      WriteFile(file, contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr) &&
      written == contents.size() && FlushFileBuffers(file);
  const bool closed = CloseHandle(file);
  if (saved && closed && MoveFileExW(temporary.c_str(), target.c_str(),
                                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    return true;
#else
  const int file = open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  if (file < 0) return false;
  while (!contents.empty()) {
    const auto written = write(file, contents.data(), contents.size());
    if (written < 0 && errno == EINTR) continue;
    if (written <= 0) break;
    contents.remove_prefix(static_cast<std::size_t>(written));
  }
  const bool saved = contents.empty() && fsync(file) == 0;
  const bool closed = close(file) == 0;
  if (saved && closed && rename(temporary.c_str(), target.c_str()) == 0) {
    const auto parent = target.has_parent_path() ? target.parent_path() : std::filesystem::path(".");
    const int directory = open(parent.c_str(), O_RDONLY | O_DIRECTORY);
    if (directory >= 0) {
      fsync(directory);
      close(directory);
    }
    return true;
  }
#endif
  std::error_code ignore;
  std::filesystem::remove(temporary, ignore);
  return false;
}

inline bool ReadPreferencesFile(const std::filesystem::path& path, std::size_t limit,
                                std::string& contents, std::string& error) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    error = "Cannot read settings file";
    return false;
  }
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  const auto size = input.tellg();
  if (size < 0) {
    error = "Cannot read settings file";
    return false;
  }
  if (static_cast<std::uintmax_t>(size) > limit) {
    error = "Settings file is too large";
    return false;
  }
  contents.resize(static_cast<std::size_t>(size));
  input.seekg(0);
  if (!input.read(contents.data(), static_cast<std::streamsize>(contents.size())) ||
      input.peek() != std::char_traits<char>::eof() || input.bad()) {
    error = "Cannot read settings file";
    return false;
  }
  return true;
}
}  // namespace crossdesk::portable_preferences

#endif

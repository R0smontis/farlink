/*
 * @Author: DI JUNKUN
 * @Date: 2024-11-07
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _THUMBNAIL_H_
#define _THUMBNAIL_H_

#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "common/remote_preview_mode.h"
#include "remote_action.h"

namespace crossdesk {

class Thumbnail {
 public:
  struct LanTarget {
    std::string address, device_id;
    unsigned port = 52888;
    std::string certificate_sha256;
  };
  static std::string LanRecordId(const std::string& device_id);
  // Distinct record id for a credential-free entry suggested by a paired
  // introducer. Keeping it separate from LanRecordId guarantees a suggestion
  // can never inherit a manual record's remembered password.
  static std::string PairedContactRecordId(const std::string& public_key);
  struct RecentConnection {
    std::filesystem::path image_path;
    std::string remote_id;
    std::string remote_host_name;
    std::string password;
    bool remember_password = false;
    LanTarget lan;
    HostPlatform platform = HostPlatform::Unknown;
    // Optional learned wake target, canonical AA:BB:CC:DD:EE:FF. Kept outside
    // the LAN endpoint because a sleeping device has no live listener.
    std::string wake_mac_address;
    // Introduced, credential-free entry. auto_paired records are never used to
    // prefill passwords and are removed when their store entry goes away.
    bool auto_paired = false;
    std::string public_key;
    std::string introduced_by;
  };

 public:
  Thumbnail(std::string save_path);
  explicit Thumbnail(std::string save_path, unsigned char* aes128_key,
                     unsigned char* aes128_iv);

  // Serialized with writes, including queued disconnects from older sessions.
  int SetPreviewMode(RemotePreviewMode mode);

  // Also records metadata without an image. Empty password means do not store
  // credentials (and clears any remembered password from a previous session).
  // A valid wake MAC updates the learned wake target; an empty value preserves
  // the existing record so older paths never erase it.
  int SaveToThumbnail(const char* nv12, int width, int height,
                      const std::string& remote_id,
                      const std::string& host_name, const std::string& password,
                      HostPlatform platform = HostPlatform::Unknown,
                      const LanTarget* lan = nullptr,
                      std::string_view wake_mac_address = {},
                      const std::string* wallpaper_jpeg = nullptr);
  // Forget only the saved credential while preserving device metadata and recency.
  int ForgetPassword(const std::string& remote_id);

  // Create or refresh a credential-free quick-connect entry for an introduced
  // identity. Returns 1 when written, 0 when an existing manual record for the
  // same LAN device was preserved, and -1 on invalid input/storage failure.
  // The entry never stores a password and is keyed by public_key, so it cannot
  // collide with (or overwrite) the manual LanRecordId device record.
  int SavePairedContact(const std::string& public_key,
                        const std::string& introduced_by,
                        const std::string& host_name, const LanTarget& lan);
  int DeletePairedContactRecord(const std::string& public_key);

  int LoadThumbnail(
      std::vector<std::pair<std::string, Thumbnail::RecentConnection>>&
          recent_connections);

  // Crop from the saved master and downsample for a physical-pixel viewport.
  // Low-resolution legacy images are never enlarged in the cache.
  bool DecodeImage(const std::filesystem::path& image_path,
                   int target_width, int target_height,
                   std::vector<unsigned char>* rgba, int* width,
                   int* height) const;

  int DeleteThumbnail(const std::string& filename_keyword);

  int DeleteAllFilesInDirectory();

  int GetKey(unsigned char* aes128_key) {
    std::memcpy(aes128_key, aes128_key_, sizeof(aes128_key_));
    return sizeof(aes128_key_);
  }

  int GetIv(unsigned char* aes128_iv) {
    std::memcpy(aes128_iv, aes128_iv_, sizeof(aes128_iv_));
    return sizeof(aes128_iv_);
  }

  int GetKeyAndIv(unsigned char* aes128_key, unsigned char* aes128_iv) {
    std::memcpy(aes128_key, aes128_key_, sizeof(aes128_key_));
    std::memcpy(aes128_iv, aes128_iv_, sizeof(aes128_iv_));
    return 0;
  }

 private:
  int LoadThumbnailLocked(
      std::vector<std::pair<std::string, RecentConnection>>& connections);
  bool WriteRecord(const RecentConnection& connection);
  int SaveEncodedPreview(const std::string& remote_id, const std::string& bytes,
                         bool jpeg);
  bool ReadRecord(const std::filesystem::path& path,
                  RecentConnection* connection) const;

  std::vector<std::filesystem::path> FindThumbnailPath(
      const std::filesystem::path& directory);


  static std::string AES_decrypt(const std::string& ciphertext,
                                 const unsigned char* key, const unsigned char* iv);

 private:
  mutable std::mutex mutex_;
  RemotePreviewMode preview_mode_ = RemotePreviewMode::Wallpaper;
  std::string save_path_ = "thumbnails/";

  unsigned char aes128_key_[16];
  unsigned char aes128_iv_[16];
};
}  // namespace crossdesk
#endif
